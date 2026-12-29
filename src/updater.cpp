#include "updater.h"
#include "tray.h"
#include "version.h"

#include <winhttp.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <cctype>
#include <cstdio>
#include <string>
#include <vector>

namespace {

struct UpdateCheckParam {
    HWND mainHwnd = nullptr;
    bool silentMode = false;
};

volatile LONG g_updateBusy = 0;

bool ComputeFileSha256Hex(const std::wstring& filePath, std::string& outLowerHex) {
    outLowerHex.clear();

    HANDLE hFile = CreateFileW(filePath.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    DWORD objLen = 0, cbData = 0, hashLen = 0;
    std::vector<BYTE> hashObj;
    std::vector<BYTE> hashVal;
    bool ok = false;

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        CloseHandle(hFile);
        return false;
    }

    if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &cbData, 0) == 0 &&
        BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(hashLen), &cbData, 0) == 0 &&
        objLen > 0 && hashLen == 32) {
        hashObj.resize(objLen);
        hashVal.resize(hashLen);
        if (BCryptCreateHash(hAlg, &hHash, hashObj.data(), objLen, nullptr, 0, 0) == 0) {
            std::vector<BYTE> buf(65536);
            bool readOk = true;
            for (;;) {
                DWORD read = 0;
                if (!ReadFile(hFile, buf.data(), static_cast<DWORD>(buf.size()), &read, nullptr)) {
                    readOk = false;
                    break;
                }
                if (read == 0) break;
                if (BCryptHashData(hHash, buf.data(), read, 0) != 0) {
                    readOk = false;
                    break;
                }
            }
            if (readOk && BCryptFinishHash(hHash, hashVal.data(), hashLen, 0) == 0) {
                static const char kHex[] = "0123456789abcdef";
                outLowerHex.reserve(64);
                for (BYTE b : hashVal) {
                    outLowerHex.push_back(kHex[(b >> 4) & 0x0F]);
                    outLowerHex.push_back(kHex[b & 0x0F]);
                }
                ok = true;
            }
        }
    }

    if (hHash) BCryptDestroyHash(hHash);
    if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    CloseHandle(hFile);
    return ok;
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0], n);
    return out;
}

HINTERNET OpenHttpSession() {
    std::wstring ua = L"MacFinderKeys/" APP_VERSION_WSTR;
    HINTERNET hSession = WinHttpOpen(
        ua.c_str(),
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!hSession) {
        hSession = WinHttpOpen(
            ua.c_str(),
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
    }
    if (hSession) {
        WinHttpSetTimeouts(hSession, 8000, 8000, 12000, 20000);
        // Prefer TLS 1.2 + TLS 1.3 (0x2000), fall back to TLS 1.2 on older Win10 builds
        DWORD protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | 0x00002000;
        if (!WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos))) {
            protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
            WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos));
        }
    }
    return hSession;
}

bool HttpGetString(const std::wstring& host, const std::wstring& path, std::string& outBody, DWORD& outStatus) {
    outBody.clear();
    outStatus = 0;

    HINTERNET hSession = OpenHttpSession();
    if (!hSession) return false;

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return false;
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, L"GET", path.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return false;
    }

    const wchar_t* headers = L"Accept: application/vnd.github+json\r\n";
    BOOL ok = WinHttpSendRequest(hRequest, headers, static_cast<DWORD>(-1),
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (ok) {
        ok = WinHttpReceiveResponse(hRequest, nullptr);
    }

    if (ok) {
        DWORD statusSize = sizeof(outStatus);
        WinHttpQueryHeaders(hRequest,
                            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX,
                            &outStatus, &statusSize, WINHTTP_NO_HEADER_INDEX);

        constexpr size_t kMaxResp = 2 * 1024 * 1024;
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &avail) || avail == 0) break;
            if (outBody.size() + avail > kMaxResp) break;
            size_t oldSize = outBody.size();
            outBody.resize(oldSize + avail);
            DWORD read = 0;
            if (!WinHttpReadData(hRequest, &outBody[oldSize], avail, &read)) {
                ok = FALSE;
                break;
            }
            outBody.resize(oldSize + read);
            if (read == 0) break;
        }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return ok && outStatus == 200;
}

bool DownloadHttpsToFile(const std::wstring& url, const std::wstring& destPath) {
    URL_COMPONENTSW uc = {};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[256] = {};
    wchar_t pathBuf[2048] = {};
    wchar_t extraBuf[1024] = {};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = ARRAYSIZE(hostBuf);
    uc.lpszUrlPath = pathBuf;
    uc.dwUrlPathLength = ARRAYSIZE(pathBuf);
    uc.lpszExtraInfo = extraBuf;
    uc.dwExtraInfoLength = ARRAYSIZE(extraBuf);

    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
        return false;
    }

    std::wstring fullPath = std::wstring(uc.lpszUrlPath) + std::wstring(uc.lpszExtraInfo);

    HINTERNET hSession = OpenHttpSession();
    if (!hSession) return false;
    WinHttpSetTimeouts(hSession, 10000, 10000, 15000, 60000);

    HINTERNET hConnect = WinHttpConnect(hSession, uc.lpszHostName, uc.nPort, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return false;
    }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, L"GET", fullPath.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return false;
    }

    DWORD redirPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirPolicy, sizeof(redirPolicy));

    BOOL ok = WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (ok) ok = WinHttpReceiveResponse(hRequest, nullptr);

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (ok) {
        WinHttpQueryHeaders(hRequest,
                            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
    }

    bool success = false;
    if (ok && status == 200) {
        HANDLE hFile = CreateFileW(destPath.c_str(), GENERIC_WRITE, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile != INVALID_HANDLE_VALUE) {
            std::vector<BYTE> buf(65536);
            ULONGLONG totalBytes = 0;
            bool writeOk = true;
            for (;;) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(hRequest, &avail) || avail == 0) break;
                DWORD toRead = avail < buf.size() ? avail : static_cast<DWORD>(buf.size());
                DWORD read = 0;
                if (!WinHttpReadData(hRequest, buf.data(), toRead, &read) || read == 0) {
                    writeOk = false;
                    break;
                }
                DWORD written = 0;
                if (!WriteFile(hFile, buf.data(), read, &written, nullptr) || written != read) {
                    writeOk = false;
                    break;
                }
                totalBytes += written;
            }
            CloseHandle(hFile);
            if (writeOk && totalBytes > 100 * 1024) {
                success = true;
            } else {
                DeleteFileW(destPath.c_str());
            }
        }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return success;
}

// Extracts the JSON string value for a given key starting from `startPos`.
bool ExtractJsonString(const std::string& json, const std::string& key, size_t startPos,
                       std::string& outVal, size_t& nextPos) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle, startPos);
    if (pos == std::string::npos) return false;
    pos += needle.size();

    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != ':') return false;
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != '"') return false;
    ++pos;

    outVal.clear();
    while (pos < json.size()) {
        char c = json[pos++];
        if (c == '\\' && pos < json.size()) {
            char esc = json[pos++];
            if (esc == '"' || esc == '\\' || esc == '/') outVal.push_back(esc);
            else if (esc == 'n') outVal.push_back('\n');
            else if (esc == 'r') outVal.push_back('\r');
            else if (esc == 't') outVal.push_back('\t');
            else outVal.push_back(esc);
        } else if (c == '"') {
            nextPos = pos;
            return true;
        } else {
            outVal.push_back(c);
        }
    }
    return false;
}

bool ParseSemVer(const std::string& tag, int& maj, int& min, int& pat) {
    size_t i = 0;
    while (i < tag.size() && (tag[i] == 'v' || tag[i] == 'V' || tag[i] == ' ')) ++i;
    maj = min = pat = 0;
    return sscanf(tag.c_str() + i, "%d.%d.%d", &maj, &min, &pat) >= 2;
}

bool IsNewerVersion(const std::string& remoteTag) {
    int rMaj = 0, rMin = 0, rPat = 0;
    if (!ParseSemVer(remoteTag, rMaj, rMin, rPat)) return false;
    if (rMaj != APP_VERSION_MAJOR) return rMaj > APP_VERSION_MAJOR;
    if (rMin != APP_VERSION_MINOR) return rMin > APP_VERSION_MINOR;
    return rPat > APP_VERSION_PATCH;
}

bool IsInstalledViaSetup() {
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring dir(exePath);
    size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        dir = dir.substr(0, slash);
    }
    std::wstring uninst = dir + L"\\Uninstall.exe";
    return GetFileAttributesW(uninst.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring SanitizeTagForFilename(const std::wstring& tag) {
    std::wstring out;
    for (wchar_t c : tag) {
        if ((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') ||
            (c >= L'A' && c <= L'Z') || c == L'.' || c == L'-' || c == L'_') {
            out.push_back(c);
        }
    }
    return out.empty() ? L"latest" : out;
}

DWORD WINAPI UpdateThreadProc(LPVOID param) {
    UpdateCheckParam* p = reinterpret_cast<UpdateCheckParam*>(param);
    HWND mainHwnd = p ? p->mainHwnd : nullptr;
    bool silentMode = p ? p->silentMode : false;
    delete p;

    struct BusyGuard {
        ~BusyGuard() { InterlockedExchange(&g_updateBusy, 0); }
    } guard;

    std::wstring releasesUrl = L"https://github.com/" APP_GITHUB_REPO L"/releases/latest";
    std::wstring apiPath = L"/repos/" APP_GITHUB_REPO L"/releases/latest";

    std::string json;
    DWORD status = 0;
    if (!HttpGetString(L"api.github.com", apiPath, json, status)) {
        if (!silentMode) {
            int ans = MessageBoxW(
                nullptr,
                L"無法連線至 GitHub 檢查更新，請確認網路連線是否正常。\n\n"
                L"是否要在瀏覽器中手動開啟 Releases 頁面？",
                L"MacFinderKeys 檢查更新",
                MB_YESNO | MB_ICONWARNING);
            if (ans == IDYES) {
                ShellExecuteW(nullptr, L"open", releasesUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
        }
        return 0;
    }

    std::string tagName;
    std::string htmlUrl;
    size_t next = 0;
    if (!ExtractJsonString(json, "tag_name", 0, tagName, next) || tagName.empty()) {
        if (!silentMode) {
            MessageBoxW(nullptr, L"無法解析最新版本資訊。", L"MacFinderKeys 檢查更新", MB_OK | MB_ICONWARNING);
        }
        return 0;
    }

    size_t htmlNext = 0;
    ExtractJsonString(json, "html_url", 0, htmlUrl, htmlNext);
    std::wstring wTag = Utf8ToWide(tagName);
    std::wstring wHtmlUrl = htmlUrl.empty() ? releasesUrl : Utf8ToWide(htmlUrl);

    if (!IsNewerVersion(tagName)) {
        if (!silentMode) {
            std::wstring msg = L"目前已是最新版本（v" APP_VERSION_WSTR L"）！";
            MessageBoxW(nullptr, msg.c_str(), L"MacFinderKeys 檢查更新", MB_OK | MB_ICONINFORMATION);
        }
        return 0;
    }

    // Look for MacFinderKeys-Setup-x64.exe (preferred) or MacFinderKeys-Setup.exe asset
    // and extract its SHA-256 digest from the same JSON asset object.
    const std::string approvedPrefix = "https://github.com/JasonWu314159/MacFinderKeys/releases/download/";
    std::wstring setupDownloadUrl;
    std::string expectedSha256;
    bool matchedPreferred = false;

    size_t searchPos = 0;
    std::string assetUrl;
    while (ExtractJsonString(json, "browser_download_url", searchPos, assetUrl, searchPos)) {
        bool isPreferred = (assetUrl.find("MacFinderKeys-Setup-x64.exe") != std::string::npos);
        bool isFallback = (assetUrl.find("MacFinderKeys-Setup.exe") != std::string::npos);
        if ((!isPreferred && !isFallback) || assetUrl.compare(0, approvedPrefix.size(), approvedPrefix) != 0) {
            continue;
        }
        if (matchedPreferred && !isPreferred) {
            continue;
        }

        // Scope digest search to the true enclosing asset JSON object { ... }
        // (respecting nested objects like "uploader": { ... })
        std::string foundDigest;
        size_t objStart = std::string::npos;
        {
            int depth = 0;
            bool inStr = false;
            for (size_t i = searchPos; i > 0; --i) {
                char c = json[i - 1];
                if (c == '"' && (i < 2 || json[i - 2] != '\\')) {
                    inStr = !inStr;
                } else if (!inStr) {
                    if (c == '}') ++depth;
                    else if (c == '{') {
                        if (depth == 0) { objStart = i - 1; break; }
                        --depth;
                    }
                }
            }
        }
        size_t objEnd = std::string::npos;
        if (objStart != std::string::npos) {
            int depth = 0;
            bool inStr = false;
            for (size_t i = objStart; i < json.size(); ++i) {
                char c = json[i];
                if (c == '"' && (i == 0 || json[i - 1] != '\\')) {
                    inStr = !inStr;
                } else if (!inStr) {
                    if (c == '{') ++depth;
                    else if (c == '}') {
                        --depth;
                        if (depth == 0) { objEnd = i; break; }
                    }
                }
            }
        }
        if (objStart != std::string::npos && objEnd != std::string::npos && objEnd > objStart) {
            std::string assetObj = json.substr(objStart, objEnd - objStart + 1);
            std::string rawDigest;
            size_t dNext = 0;
            if (ExtractJsonString(assetObj, "digest", 0, rawDigest, dNext)) {
                std::string lowerDigest = ToLowerAscii(rawDigest);
                if (lowerDigest.compare(0, 7, "sha256:") == 0 && lowerDigest.size() == 7 + 64) {
                    foundDigest = lowerDigest.substr(7);
                }
            }
        }

        setupDownloadUrl = Utf8ToWide(assetUrl);
        expectedSha256 = foundDigest;
        if (isPreferred) {
            matchedPreferred = true;
            break;
        }
    }

    bool installedMode = IsInstalledViaSetup();
    if (installedMode && !setupDownloadUrl.empty()) {
        std::wstring prompt =
            L"發現新版本 " + wTag + L"（目前版本：v" APP_VERSION_WSTR L"）！\n\n"
            L"是否立即一鍵自動更新？\n"
            L"（將自動下載、驗證檔案完整性並靜默升級重啟，個人設定完整保留）";
        int ans = MessageBoxW(nullptr, prompt.c_str(), L"MacFinderKeys 發現更新",
                              MB_YESNO | MB_ICONINFORMATION);
        if (ans != IDYES) return 0;

        ShowTrayBalloon(mainHwnd, L"MacFinderKeys 正在更新",
                        (L"正在下載並驗證 " + wTag + L"，完成後將自動重啟...").c_str());

        wchar_t tempDir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tempDir);
        std::wstring setupPath = std::wstring(tempDir) + L"MacFinderKeys-Setup-x64-" +
                                 SanitizeTagForFilename(wTag) + L".exe";

        if (DownloadHttpsToFile(setupDownloadUrl, setupPath)) {
            if (!expectedSha256.empty()) {
                std::string actualSha256;
                if (!ComputeFileSha256Hex(setupPath, actualSha256) || actualSha256 != expectedSha256) {
                    DeleteFileW(setupPath.c_str());
                    MessageBoxW(
                        nullptr,
                        L"下載檔案的 SHA-256 校驗失敗，已中止更新並保留目前版本。",
                        L"MacFinderKeys 更新失敗",
                        MB_OK | MB_ICONWARNING);
                    return 0;
                }
            }
            ShellExecuteW(nullptr, L"open", setupPath.c_str(), L"--silent-update", nullptr, SW_SHOWNORMAL);
        } else {
            int fb = MessageBoxW(
                nullptr,
                L"自動下載新版安裝程式失敗，是否改用瀏覽器開啟下載頁面？",
                L"MacFinderKeys 下載失敗",
                MB_YESNO | MB_ICONWARNING);
            if (fb == IDYES) {
                ShellExecuteW(nullptr, L"open", wHtmlUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
        }
    } else {
        std::wstring prompt =
            L"發現新版本 " + wTag + L"（目前版本：v" APP_VERSION_WSTR L"）！\n\n"
            L"是否開啟 GitHub 下載頁面取得最新版本？";
        int ans = MessageBoxW(nullptr, prompt.c_str(), L"MacFinderKeys 發現更新",
                              MB_YESNO | MB_ICONINFORMATION);
        if (ans == IDYES) {
            ShellExecuteW(nullptr, L"open", wHtmlUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
    return 0;
}

} // namespace

void CheckForUpdatesAsync(HWND mainHwnd, bool silentMode) {
    if (InterlockedCompareExchange(&g_updateBusy, 1, 0) != 0) {
        if (!silentMode) {
            ShowTrayBalloon(mainHwnd, L"MacFinderKeys", L"正在檢查更新中，請稍候...");
        }
        return;
    }

    if (!silentMode) {
        ShowTrayBalloon(mainHwnd, L"MacFinderKeys", L"正在檢查 GitHub 最新版本...");
    }

    auto* param = new UpdateCheckParam{ mainHwnd, silentMode };
    HANDLE hThread = CreateThread(nullptr, 0, UpdateThreadProc, param, 0, nullptr);
    if (hThread) {
        CloseHandle(hThread);
    } else {
        delete param;
        InterlockedExchange(&g_updateBusy, 0);
    }
}
