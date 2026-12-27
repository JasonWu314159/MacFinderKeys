#include "preview.h"
#include "hook.h"
#include "resource.h"

#include <algorithm>
#include <cwctype>
#include <dwmapi.h>
#include <gdiplus.h>
#include <memory>
#include <mmsystem.h>
#include <propsys.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <sstream>
#include <iomanip>
#include <vector>
#include <wincodec.h>

namespace {

constexpr const wchar_t* kPreviewWndClass = L"MacFinderKeys_QuickLookWnd";
constexpr const wchar_t* kHostWndClass = L"MacFinderKeys_PreviewHost";
constexpr COLORREF kBgColor = RGB(24, 24, 27);
constexpr COLORREF kBarColor = RGB(32, 32, 36);
constexpr COLORREF kBorderColor = RGB(56, 56, 62);
constexpr COLORREF kTextColor = RGB(236, 236, 240);
constexpr COLORREF kMutedTextColor = RGB(162, 162, 172);
constexpr COLORREF kAccentColor = RGB(10, 132, 255);
constexpr COLORREF kBtnDarkColor = RGB(58, 58, 64);

enum class PreviewMode {
    None,
    Image,
    Text,
    Folder,
    ShellHandler,
    InfoCard
};

struct PreviewState {
    HWND hwnd = nullptr;
    HWND hostHwnd = nullptr;
    HWND editHwnd = nullptr;
    HWND openBtn = nullptr;
    HWND audioBtn = nullptr;
    HWND lastExplorerHwnd = nullptr;

    HBRUSH darkBgBrush = nullptr;
    HFONT uiFont = nullptr;
    HFONT boldFont = nullptr;
    HFONT monoFont = nullptr;

    PreviewMode mode = PreviewMode::None;
    std::wstring currentPath;
    std::wstring fileName;
    std::wstring typeName;
    std::wstring metaLine;
    std::wstring modifiedStr;
    std::wstring createdStr;
    std::wstring sizeStr;

    // Image / Thumbnail buffer (32-bit PARGB)
    std::vector<BYTE> imgPixels;
    std::unique_ptr<Gdiplus::Bitmap> imgBitmap;
    UINT imgWidth = 0;
    UINT imgHeight = 0;
    bool imgIsThumb = false;

    // Shell Preview Handler
    IPreviewHandler* shellHandler = nullptr;
    IStream* shellStream = nullptr;

    // Audio playback via MCI
    bool isAudioFile = false;
    bool isAudioPlaying = false;
};

PreviewState g_ql;
ULONG_PTR g_gdiplusToken = 0;

int ScaleDpi(int px, HWND hwnd) {
    UINT dpi = 96;
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    static auto fn = reinterpret_cast<GetDpiForWindowFn>(
        reinterpret_cast<void*>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow")));
    if (fn && hwnd) {
        UINT d = fn(hwnd);
        if (d >= 96) dpi = d;
    }
    return MulDiv(px, static_cast<int>(dpi), 96);
}

std::wstring ToLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(towlower(c));
    });
    return s;
}

std::wstring GetFileExtension(const std::wstring& path) {
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    return (ext && *ext) ? ToLower(ext) : L"";
}

std::wstring GetBaseName(const std::wstring& path) {
    const wchar_t* name = PathFindFileNameW(path.c_str());
    return name ? std::wstring(name) : path;
}

std::wstring FormatBytes(ULONGLONG bytes) {
    const wchar_t* units[] = { L"B", L"KB", L"MB", L"GB", L"TB" };
    double val = static_cast<double>(bytes);
    int idx = 0;
    while (val >= 1024.0 && idx < 4) {
        val /= 1024.0;
        ++idx;
    }
    std::wostringstream oss;
    if (idx == 0) {
        oss << bytes << L" B";
    } else {
        oss << std::fixed << std::setprecision(val >= 100.0 ? 0 : (val >= 10.0 ? 1 : 2))
            << val << L" " << units[idx];
    }
    return oss.str();
}

std::wstring FormatFileTime(const FILETIME& ft) {
    FILETIME localFt = {};
    SYSTEMTIME st = {};
    if (!FileTimeToLocalFileTime(&ft, &localFt) || !FileTimeToSystemTime(&localFt, &st)) {
        return L"-";
    }
    wchar_t buf[64] = {};
    swprintf(buf, 64, L"%04u/%02u/%02u %02u:%02u",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
}

bool IsImageExtension(const std::wstring& ext) {
    static const wchar_t* kExts[] = {
        L".png", L".jpg", L".jpeg", L".bmp", L".gif",
        L".tif", L".tiff", L".ico", L".webp", L".heic",
        L".avif", L".jxr", L".wdp"
    };
    for (const auto* e : kExts) {
        if (ext == e) return true;
    }
    return false;
}

bool IsAudioExtension(const std::wstring& ext) {
    static const wchar_t* kExts[] = { L".mp3", L".wav", L".wma", L".mid", L".midi" };
    for (const auto* e : kExts) {
        if (ext == e) return true;
    }
    return false;
}

bool IsTextExtension(const std::wstring& ext, const std::wstring& baseName) {
    static const wchar_t* kExts[] = {
        L".txt", L".md", L".markdown", L".json", L".jsonc", L".xml", L".yaml", L".yml",
        L".toml", L".ini", L".cfg", L".conf", L".log", L".csv", L".tsv",
        L".c", L".h", L".cc", L".cpp", L".cxx", L".hpp", L".hh",
        L".cs", L".java", L".kt", L".kts", L".swift", L".m", L".mm",
        L".py", L".pyw", L".rb", L".php", L".go", L".rs", L".lua", L".pl",
        L".js", L".mjs", L".cjs", L".ts", L".tsx", L".jsx", L".vue", L".svelte",
        L".html", L".htm", L".css", L".scss", L".sass", L".less",
        L".sql", L".sh", L".bash", L".zsh", L".bat", L".cmd", L".ps1", L".ahk",
        L".gitignore", L".gitattributes", L".editorconfig", L".env", L".properties",
        L".gradle", L".cmake", L".rc", L".manifest", L".reg"
    };
    for (const auto* e : kExts) {
        if (ext == e) return true;
    }
    std::wstring lowName = ToLower(baseName);
    if (lowName == L"makefile" || lowName == L"dockerfile" ||
        lowName == L"readme" || lowName == L"license" ||
        lowName == L"cmakelists.txt") {
        return true;
    }
    return false;
}

void StopAudio() {
    if (g_ql.isAudioPlaying || g_ql.isAudioFile) {
        mciSendStringW(L"stop ql_audio", nullptr, 0, nullptr);
        mciSendStringW(L"close ql_audio", nullptr, 0, nullptr);
        g_ql.isAudioPlaying = false;
    }
}

void ClearPreviewContent() {
    StopAudio();
    g_ql.isAudioFile = false;

    if (g_ql.shellHandler) {
        g_ql.shellHandler->Unload();
        g_ql.shellHandler->Release();
        g_ql.shellHandler = nullptr;
    }
    if (g_ql.shellStream) {
        g_ql.shellStream->Release();
        g_ql.shellStream = nullptr;
    }
    g_ql.imgBitmap.reset();
    g_ql.imgPixels.clear();
    g_ql.imgWidth = 0;
    g_ql.imgHeight = 0;
    g_ql.imgIsThumb = false;

    if (g_ql.editHwnd) {
        ShowWindow(g_ql.editHwnd, SW_HIDE);
        SetWindowTextW(g_ql.editHwnd, L"");
    }
    if (g_ql.hostHwnd) {
        ShowWindow(g_ql.hostHwnd, SW_HIDE);
    }
    if (g_ql.audioBtn) {
        ShowWindow(g_ql.audioBtn, SW_HIDE);
    }
    g_ql.mode = PreviewMode::None;
}

void ApplyDarkWindowFrame(HWND hwnd) {
    BOOL dark = TRUE;
    // DWMWA_USE_IMMERSIVE_DARK_MODE = 20 (Win10 2004+ / Win11), fallback 19 for older Win10
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
    }
    // DWMWA_WINDOW_CORNER_PREFERENCE = 33, DWMWCP_ROUND = 2 (Win11)
    DWORD roundPref = 2;
    DwmSetWindowAttribute(hwnd, 33, &roundPref, sizeof(roundPref));
}

void EnsureFonts(HWND hwnd) {
    if (g_ql.uiFont) DeleteObject(g_ql.uiFont);
    if (g_ql.boldFont) DeleteObject(g_ql.boldFont);
    if (g_ql.monoFont) DeleteObject(g_ql.monoFont);

    int uiH = -ScaleDpi(13, hwnd);
    int boldH = -ScaleDpi(16, hwnd);
    int monoH = -ScaleDpi(14, hwnd);

    g_ql.uiFont = CreateFontW(uiH, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_ql.boldFont = CreateFontW(boldH, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_ql.monoFont = CreateFontW(monoH, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
}

bool LoadImageViaWIC(const std::wstring& path) {
    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IWICImagingFactory, reinterpret_cast<void**>(&factory));
    if (FAILED(hr) || !factory) return false;

    IWICBitmapDecoder* decoder = nullptr;
    hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr) || !decoder) {
        factory->Release();
        return false;
    }

    IWICBitmapFrameDecode* frame = nullptr;
    hr = decoder->GetFrame(0, &frame);
    if (FAILED(hr) || !frame) {
        decoder->Release();
        factory->Release();
        return false;
    }

    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (w == 0 || h == 0 || w > 16384 || h > 16384) {
        frame->Release();
        decoder->Release();
        factory->Release();
        return false;
    }

    IWICFormatConverter* converter = nullptr;
    hr = factory->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr) && converter) {
        hr = converter->Initialize(frame, GUID_WICPixelFormat32bppPBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
    }

    bool ok = false;
    if (SUCCEEDED(hr) && converter) {
        UINT stride = w * 4;
        g_ql.imgPixels.resize(static_cast<size_t>(stride) * h);
        hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(g_ql.imgPixels.size()), g_ql.imgPixels.data());
        if (SUCCEEDED(hr)) {
            g_ql.imgBitmap = std::make_unique<Gdiplus::Bitmap>(
                static_cast<INT>(w), static_cast<INT>(h), static_cast<INT>(stride),
                PixelFormat32bppPARGB, g_ql.imgPixels.data());
            if (g_ql.imgBitmap && g_ql.imgBitmap->GetLastStatus() == Gdiplus::Ok) {
                g_ql.imgWidth = w;
                g_ql.imgHeight = h;
                g_ql.imgIsThumb = false;
                ok = true;
            }
        }
    }

    if (converter) converter->Release();
    frame->Release();
    decoder->Release();
    factory->Release();
    return ok;
}

bool LoadShellThumbnail(const std::wstring& path, int maxDim) {
    IShellItemImageFactory* factory = nullptr;
    HRESULT hr = SHCreateItemFromParsingName(path.c_str(), nullptr,
                                             IID_IShellItemImageFactory,
                                             reinterpret_cast<void**>(&factory));
    if (FAILED(hr) || !factory) return false;

    SIZE sz = { maxDim, maxDim };
    HBITMAP hbmp = nullptr;
    hr = factory->GetImage(sz, SIIGBF_BIGGERSIZEOK | SIIGBF_RESIZETOFIT, &hbmp);
    factory->Release();
    if (FAILED(hr) || !hbmp) return false;

    BITMAP bm = {};
    if (GetObjectW(hbmp, sizeof(bm), &bm) == 0 || bm.bmWidth <= 0 || bm.bmHeight <= 0) {
        DeleteObject(hbmp);
        return false;
    }

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = bm.bmWidth;
    bmi.bmiHeader.biHeight = -bm.bmHeight; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    UINT stride = static_cast<UINT>(bm.bmWidth) * 4;
    g_ql.imgPixels.resize(static_cast<size_t>(stride) * static_cast<size_t>(bm.bmHeight));

    HDC hdc = GetDC(nullptr);
    int lines = GetDIBits(hdc, hbmp, 0, static_cast<UINT>(bm.bmHeight), g_ql.imgPixels.data(), &bmi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, hdc);
    DeleteObject(hbmp);

    if (lines == 0) {
        g_ql.imgPixels.clear();
        return false;
    }

    // Check if alpha channel is completely zero (some shell thumbnails return 0 alpha in RGBX)
    bool anyAlpha = false;
    for (size_t i = 3; i < g_ql.imgPixels.size(); i += 4) {
        if (g_ql.imgPixels[i] != 0) {
            anyAlpha = true;
            break;
        }
    }
    if (!anyAlpha) {
        for (size_t i = 3; i < g_ql.imgPixels.size(); i += 4) {
            g_ql.imgPixels[i] = 255;
        }
    }

    g_ql.imgBitmap = std::make_unique<Gdiplus::Bitmap>(
        bm.bmWidth, bm.bmHeight, static_cast<INT>(stride),
        anyAlpha ? PixelFormat32bppARGB : PixelFormat32bppRGB, g_ql.imgPixels.data());
    if (g_ql.imgBitmap && g_ql.imgBitmap->GetLastStatus() == Gdiplus::Ok) {
        g_ql.imgWidth = static_cast<UINT>(bm.bmWidth);
        g_ql.imgHeight = static_cast<UINT>(bm.bmHeight);
        g_ql.imgIsThumb = true;
        return true;
    }
    g_ql.imgBitmap.reset();
    g_ql.imgPixels.clear();
    return false;
}

bool LoadTextFileContent(const std::wstring& path, std::wstring& outText, bool& outTruncated) {
    outTruncated = false;
    HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER liSize = {};
    GetFileSizeEx(hFile, &liSize);

    constexpr DWORD kMaxReadBytes = 512 * 1024;
    DWORD toRead = static_cast<DWORD>(std::min<LONGLONG>(liSize.QuadPart, kMaxReadBytes));
    if (liSize.QuadPart > kMaxReadBytes) {
        outTruncated = true;
    }

    std::vector<BYTE> raw(toRead);
    DWORD bytesRead = 0;
    if (toRead > 0) {
        if (!ReadFile(hFile, raw.data(), toRead, &bytesRead, nullptr)) {
            CloseHandle(hFile);
            return false;
        }
        raw.resize(bytesRead);
    }
    CloseHandle(hFile);

    if (raw.empty()) {
        outText = L"(空白檔案)";
        return true;
    }

    std::wstring decoded;
    if (raw.size() >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        // UTF-16 LE
        size_t chars = (raw.size() - 2) / 2;
        decoded.assign(reinterpret_cast<const wchar_t*>(raw.data() + 2), chars);
    } else if (raw.size() >= 2 && raw[0] == 0xFE && raw[1] == 0xFF) {
        // UTF-16 BE
        size_t chars = (raw.size() - 2) / 2;
        decoded.resize(chars);
        for (size_t i = 0; i < chars; ++i) {
            decoded[i] = static_cast<wchar_t>((raw[2 + i * 2] << 8) | raw[2 + i * 2 + 1]);
        }
    } else {
        size_t offset = 0;
        if (raw.size() >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
            offset = 3;
        }
        const char* dataPtr = reinterpret_cast<const char*>(raw.data() + offset);
        int dataLen = static_cast<int>(raw.size() - offset);

        int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, dataPtr, dataLen, nullptr, 0);
        if (wlen > 0) {
            decoded.resize(wlen);
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, dataPtr, dataLen, &decoded[0], wlen);
        } else {
            wlen = MultiByteToWideChar(CP_ACP, 0, dataPtr, dataLen, nullptr, 0);
            if (wlen > 0) {
                decoded.resize(wlen);
                MultiByteToWideChar(CP_ACP, 0, dataPtr, dataLen, &decoded[0], wlen);
            }
        }
    }

    // Normalize line endings to CRLF for Win32 EDIT control and strip stray NULs
    outText.clear();
    outText.reserve(decoded.size() + decoded.size() / 16);
    for (size_t i = 0; i < decoded.size(); ++i) {
        wchar_t c = decoded[i];
        if (c == L'\0') continue;
        if (c == L'\r') {
            outText += L"\r\n";
            if (i + 1 < decoded.size() && decoded[i + 1] == L'\n') ++i;
        } else if (c == L'\n') {
            outText += L"\r\n";
        } else {
            outText.push_back(c);
        }
    }

    if (outTruncated) {
        outText += L"\r\n\r\n--- (檔案過大，僅預覽前 512 KB) ---";
    }
    return true;
}

bool LoadFolderSummary(const std::wstring& path, std::wstring& outText, int& outDirCount, int& outFileCount, ULONGLONG& outDirectBytes) {
    outDirCount = 0;
    outFileCount = 0;
    outDirectBytes = 0;

    std::wstring search = path;
    if (!search.empty() && search.back() != L'\\' && search.back() != L'/') {
        search += L"\\";
    }
    search += L"*";

    WIN32_FIND_DATAW fd = {};
    HANDLE hFind = FindFirstFileW(search.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return false;
    }

    std::vector<std::wstring> dirs;
    std::vector<std::pair<std::wstring, ULONGLONG>> files;

    constexpr int kMaxEntries = 500;
    bool truncated = false;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            ++outDirCount;
            if (static_cast<int>(dirs.size() + files.size()) < kMaxEntries) {
                dirs.emplace_back(fd.cFileName);
            } else {
                truncated = true;
            }
        } else {
            ++outFileCount;
            ULONGLONG sz = (static_cast<ULONGLONG>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            outDirectBytes += sz;
            if (static_cast<int>(dirs.size() + files.size()) < kMaxEntries) {
                files.emplace_back(fd.cFileName, sz);
            } else {
                truncated = true;
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    std::wostringstream oss;
    oss << L"路徑：" << path << L"\r\n";
    oss << L"內容：" << outDirCount << L" 個資料夾、" << outFileCount << L" 個檔案";
    if (outFileCount > 0) {
        oss << L"（本層檔案合計 " << FormatBytes(outDirectBytes) << L"）";
    }
    oss << L"\r\n────────────────────────────────────────────────────\r\n";

    if (dirs.empty() && files.empty()) {
        oss << L"（此資料夾為空）\r\n";
    } else {
        for (const auto& d : dirs) {
            oss << L"[資料夾]  " << d << L"\r\n";
        }
        for (const auto& f : files) {
            oss << L"          " << f.first << L"   (" << FormatBytes(f.second) << L")\r\n";
        }
        if (truncated) {
            oss << L"\r\n... （僅顯示前 " << kMaxEntries << L" 個項目）\r\n";
        }
    }

    outText = oss.str();
    return true;
}

RECT GetContentRect(HWND hwnd) {
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    int barH = ScaleDpi(46, hwnd);
    rc.bottom = std::max<LONG>(rc.top, rc.bottom - barH);
    return rc;
}

bool TryLoadShellPreviewHandler(const std::wstring& path, const std::wstring& ext) {
    if (ext.empty() || !g_ql.hostHwnd) return false;

    wchar_t clsidStr[128] = {};
    DWORD cch = 128;
    HRESULT hr = AssocQueryStringW(ASSOCF_INIT_DEFAULTTOSTAR,
                                   ASSOCSTR_SHELLEXTENSION,
                                   ext.c_str(),
                                   L"{8895b1c6-b41f-4c1c-a562-0d564250836f}",
                                   clsidStr, &cch);
    if (FAILED(hr) || clsidStr[0] == L'\0') {
        return false;
    }

    CLSID clsid = {};
    if (FAILED(CLSIDFromString(clsidStr, &clsid))) {
        return false;
    }

    IPreviewHandler* handler = nullptr;
    hr = CoCreateInstance(clsid, nullptr, CLSCTX_LOCAL_SERVER | CLSCTX_INPROC_SERVER,
                          IID_IPreviewHandler, reinterpret_cast<void**>(&handler));
    if (FAILED(hr) || !handler) {
        return false;
    }

    bool initialized = false;

    // Prefer IInitializeWithStream (prevents locking the file)
    IInitializeWithStream* initStream = nullptr;
    if (SUCCEEDED(handler->QueryInterface(IID_IInitializeWithStream, reinterpret_cast<void**>(&initStream))) && initStream) {
        IStream* stream = nullptr;
        if (SUCCEEDED(SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_NONE,
                                             0, FALSE, nullptr, &stream)) && stream) {
            if (SUCCEEDED(initStream->Initialize(stream, STGM_READ))) {
                g_ql.shellStream = stream;
                initialized = true;
            } else {
                stream->Release();
            }
        }
        initStream->Release();
    }

    if (!initialized) {
        IInitializeWithFile* initFile = nullptr;
        if (SUCCEEDED(handler->QueryInterface(IID_IInitializeWithFile, reinterpret_cast<void**>(&initFile))) && initFile) {
            if (SUCCEEDED(initFile->Initialize(path.c_str(), STGM_READ))) {
                initialized = true;
            }
            initFile->Release();
        }
    }

    if (!initialized) {
        IInitializeWithItem* initItem = nullptr;
        if (SUCCEEDED(handler->QueryInterface(IID_IInitializeWithItem, reinterpret_cast<void**>(&initItem))) && initItem) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_IShellItem,
                                                      reinterpret_cast<void**>(&item))) && item) {
                if (SUCCEEDED(initItem->Initialize(item, STGM_READ))) {
                    initialized = true;
                }
                item->Release();
            }
            initItem->Release();
        }
    }

    if (!initialized) {
        handler->Release();
        return false;
    }

    RECT contentRc = GetContentRect(g_ql.hwnd);
    MoveWindow(g_ql.hostHwnd, contentRc.left, contentRc.top,
               contentRc.right - contentRc.left, contentRc.bottom - contentRc.top, TRUE);
    ShowWindow(g_ql.hostHwnd, SW_SHOW);

    RECT hostRc = { 0, 0, contentRc.right - contentRc.left, contentRc.bottom - contentRc.top };
    hr = handler->SetWindow(g_ql.hostHwnd, &hostRc);
    if (SUCCEEDED(hr)) {
        handler->SetRect(&hostRc);
        hr = handler->DoPreview();
    }

    if (FAILED(hr)) {
        handler->Unload();
        handler->Release();
        if (g_ql.shellStream) {
            g_ql.shellStream->Release();
            g_ql.shellStream = nullptr;
        }
        ShowWindow(g_ql.hostHwnd, SW_HIDE);
        return false;
    }

    g_ql.shellHandler = handler;
    return true;
}

void LayoutPreviewControls(HWND hwnd) {
    RECT client = {};
    GetClientRect(hwnd, &client);
    int w = client.right - client.left;
    int h = client.bottom - client.top;
    int barH = ScaleDpi(46, hwnd);
    int contentH = std::max(0, h - barH);

    int pad = ScaleDpi(12, hwnd);
    int btnH = ScaleDpi(28, hwnd);
    int btnY = contentH + (barH - btnH) / 2;

    int openW = ScaleDpi(122, hwnd);
    int openX = w - pad - openW;
    if (g_ql.openBtn) {
        MoveWindow(g_ql.openBtn, openX, btnY, openW, btnH, TRUE);
    }

    if (g_ql.audioBtn) {
        int audioW = ScaleDpi(96, hwnd);
        int audioX = openX - ScaleDpi(8, hwnd) - audioW;
        MoveWindow(g_ql.audioBtn, audioX, btnY, audioW, btnH, TRUE);
    }

    if (g_ql.editHwnd && (g_ql.mode == PreviewMode::Text || g_ql.mode == PreviewMode::Folder)) {
        int m = ScaleDpi(12, hwnd);
        MoveWindow(g_ql.editHwnd, m, m, std::max(0, w - m * 2), std::max(0, contentH - m * 2), TRUE);
    }

    if (g_ql.hostHwnd && g_ql.mode == PreviewMode::ShellHandler) {
        MoveWindow(g_ql.hostHwnd, 0, 0, w, contentH, TRUE);
        if (g_ql.shellHandler) {
            RECT hostRc = { 0, 0, w, contentH };
            g_ql.shellHandler->SetRect(&hostRc);
        }
    }
}

void CenterAndSizeWindow(HWND hwnd, HWND ownerExplorer, int desiredW, int desiredH) {
    HMONITOR hMon = MonitorFromWindow(ownerExplorer ? ownerExplorer : hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(hMon, &mi);

    int workW = mi.rcWork.right - mi.rcWork.left;
    int workH = mi.rcWork.bottom - mi.rcWork.top;

    int maxW = static_cast<int>(workW * 0.78);
    int maxH = static_cast<int>(workH * 0.80);
    int minW = ScaleDpi(520, hwnd);
    int minH = ScaleDpi(380, hwnd);

    int finalW = std::clamp(desiredW, minW, std::max(minW, maxW));
    int finalH = std::clamp(desiredH, minH, std::max(minH, maxH));

    int x = mi.rcWork.left + (workW - finalW) / 2;
    int y = mi.rcWork.top + (workH - finalH) / 2;

    SetWindowPos(hwnd, HWND_TOP, x, y, finalW, finalH, SWP_NOACTIVATE);
}

void DrawOwnerButton(const DRAWITEMSTRUCT* dis) {
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    bool isOpen = (dis->CtlID == IDC_PREVIEW_OPEN_BTN);
    bool pressed = (dis->itemState & ODS_SELECTED) != 0;

    COLORREF bg = isOpen ? kAccentColor : kBtnDarkColor;
    if (pressed) {
        bg = isOpen ? RGB(0, 102, 214) : RGB(78, 78, 86);
    }

    // Fill outer background with bar color
    HBRUSH barBr = CreateSolidBrush(kBarColor);
    FillRect(hdc, &rc, barBr);
    DeleteObject(barBr);

    // Draw rounded pill button via GDI+
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    Gdiplus::RectF r(static_cast<Gdiplus::REAL>(rc.left),
                     static_cast<Gdiplus::REAL>(rc.top),
                     static_cast<Gdiplus::REAL>(rc.right - rc.left - 1),
                     static_cast<Gdiplus::REAL>(rc.bottom - rc.top - 1));
    Gdiplus::REAL rad = 6.0f;
    Gdiplus::GraphicsPath path;
    path.AddArc(r.X, r.Y, rad * 2, rad * 2, 180, 90);
    path.AddArc(r.X + r.Width - rad * 2, r.Y, rad * 2, rad * 2, 270, 90);
    path.AddArc(r.X + r.Width - rad * 2, r.Y + r.Height - rad * 2, rad * 2, rad * 2, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - rad * 2, rad * 2, rad * 2, 90, 90);
    path.CloseFigure();

    Gdiplus::SolidBrush fill(Gdiplus::Color(255, GetRValue(bg), GetGValue(bg), GetBValue(bg)));
    g.FillPath(&fill, &path);

    wchar_t text[64] = {};
    GetWindowTextW(dis->hwndItem, text, 64);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(255, 255, 255));
    HFONT oldFont = static_cast<HFONT>(SelectObject(hdc, g_ql.uiFont));
    DrawTextW(hdc, text, -1, const_cast<RECT*>(&rc), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(hdc, oldFont);
}

void PaintPreviewWindow(HWND hwnd) {
    PAINTSTRUCT ps = {};
    HDC hdc = BeginPaint(hwnd, &ps);

    RECT client = {};
    GetClientRect(hwnd, &client);
    int w = client.right - client.left;
    int h = client.bottom - client.top;
    int barH = ScaleDpi(46, hwnd);
    int contentH = std::max(0, h - barH);

    // Double buffer
    HDC memDC = CreateCompatibleDC(hdc);
    HBITMAP memBmp = CreateCompatibleBitmap(hdc, std::max(1, w), std::max(1, h));
    HBITMAP oldBmp = static_cast<HBITMAP>(SelectObject(memDC, memBmp));

    // Content background
    RECT contentRc = { 0, 0, w, contentH };
    HBRUSH bgBr = CreateSolidBrush(kBgColor);
    FillRect(memDC, &contentRc, bgBr);
    DeleteObject(bgBr);

    if (g_ql.mode == PreviewMode::Image && g_ql.imgBitmap) {
        int pad = ScaleDpi(16, hwnd);
        int availW = std::max(1, w - pad * 2);
        int availH = std::max(1, contentH - pad * 2);

        double scaleX = static_cast<double>(availW) / static_cast<double>(g_ql.imgWidth);
        double scaleY = static_cast<double>(availH) / static_cast<double>(g_ql.imgHeight);
        double scale = std::min({ 1.0, scaleX, scaleY });
        if (scale <= 0.0) scale = 1.0;

        int drawW = std::max(1, static_cast<int>(g_ql.imgWidth * scale));
        int drawH = std::max(1, static_cast<int>(g_ql.imgHeight * scale));
        int drawX = (w - drawW) / 2;
        int drawY = (contentH - drawH) / 2;

        // Subtle dark checkerboard behind transparent images
        Gdiplus::Graphics g(memDC);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);

        const int cell = 12;
        Gdiplus::SolidBrush c1(Gdiplus::Color(255, 34, 34, 38));
        Gdiplus::SolidBrush c2(Gdiplus::Color(255, 44, 44, 50));
        g.FillRectangle(&c1, drawX, drawY, drawW, drawH);
        for (int cy = 0; cy < drawH; cy += cell) {
            for (int cx = 0; cx < drawW; cx += cell) {
                if (((cx / cell) + (cy / cell)) % 2 == 1) {
                    int cw = std::min(cell, drawW - cx);
                    int ch = std::min(cell, drawH - cy);
                    g.FillRectangle(&c2, drawX + cx, drawY + cy, cw, ch);
                }
            }
        }

        g.DrawImage(g_ql.imgBitmap.get(), drawX, drawY, drawW, drawH);
    } else if (g_ql.mode == PreviewMode::InfoCard) {
        int topPad = ScaleDpi(28, hwnd);
        int thumbAreaH = std::min(ScaleDpi(240, hwnd), contentH / 2);

        if (g_ql.imgBitmap) {
            int maxThumbW = std::max(64, w - ScaleDpi(80, hwnd));
            int maxThumbH = std::max(64, thumbAreaH);
            double sx = static_cast<double>(maxThumbW) / static_cast<double>(g_ql.imgWidth);
            double sy = static_cast<double>(maxThumbH) / static_cast<double>(g_ql.imgHeight);
            double sc = std::min({ 1.0, sx, sy });
            int dw = std::max(1, static_cast<int>(g_ql.imgWidth * sc));
            int dh = std::max(1, static_cast<int>(g_ql.imgHeight * sc));
            int dx = (w - dw) / 2;
            int dy = topPad + (maxThumbH - dh) / 2;

            Gdiplus::Graphics g(memDC);
            g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            g.DrawImage(g_ql.imgBitmap.get(), dx, dy, dw, dh);
        }

        int textY = topPad + thumbAreaH + ScaleDpi(20, hwnd);
        int marginX = ScaleDpi(36, hwnd);
        SetBkMode(memDC, TRANSPARENT);

        // Filename (bold, centered)
        HFONT oldF = static_cast<HFONT>(SelectObject(memDC, g_ql.boldFont));
        SetTextColor(memDC, kTextColor);
        RECT nameRc = { marginX, textY, w - marginX, textY + ScaleDpi(28, hwnd) };
        DrawTextW(memDC, g_ql.fileName.c_str(), -1, &nameRc, DT_CENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        // Metadata details
        SelectObject(memDC, g_ql.uiFont);
        SetTextColor(memDC, kMutedTextColor);
        std::wostringstream details;
        details << g_ql.typeName << L"   •   " << g_ql.sizeStr << L"\r\n"
                << L"修改日期：" << g_ql.modifiedStr << L"     建立日期：" << g_ql.createdStr << L"\r\n"
                << g_ql.currentPath;
        std::wstring dstr = details.str();
        RECT detRc = { marginX, textY + ScaleDpi(36, hwnd), w - marginX, contentH - ScaleDpi(12, hwnd) };
        DrawTextW(memDC, dstr.c_str(), -1, &detRc, DT_CENTER | DT_WORDBREAK | DT_EDITCONTROL);
        SelectObject(memDC, oldF);
    }

    // Bottom status bar
    RECT barRc = { 0, contentH, w, h };
    HBRUSH barBr = CreateSolidBrush(kBarColor);
    FillRect(memDC, &barRc, barBr);
    DeleteObject(barBr);

    // Top 1px separator line
    RECT sepRc = { 0, contentH, w, contentH + 1 };
    HBRUSH sepBr = CreateSolidBrush(kBorderColor);
    FillRect(memDC, &sepRc, sepBr);
    DeleteObject(sepBr);

    // Status metadata text on the left side of bottom bar
    int rightReserved = ScaleDpi(146, hwnd) + (g_ql.isAudioFile ? ScaleDpi(108, hwnd) : 0);
    RECT metaRc = { ScaleDpi(14, hwnd), contentH, std::max(ScaleDpi(14, hwnd), w - rightReserved), h };
    SetBkMode(memDC, TRANSPARENT);
    SetTextColor(memDC, kMutedTextColor);
    HFONT oldFont = static_cast<HFONT>(SelectObject(memDC, g_ql.uiFont));
    DrawTextW(memDC, g_ql.metaLine.c_str(), -1, &metaRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(memDC, oldFont);

    BitBlt(hdc, 0, 0, w, h, memDC, 0, 0, SRCCOPY);
    SelectObject(memDC, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDC);

    EndPaint(hwnd, &ps);
}

void ToggleAudioPlayback() {
    if (!g_ql.isAudioFile || g_ql.currentPath.empty()) return;

    wchar_t modeBuf[32] = {};
    bool actuallyPlaying = (mciSendStringW(L"status ql_audio mode", modeBuf, 32, nullptr) == 0 &&
                            _wcsicmp(modeBuf, L"playing") == 0);

    if (actuallyPlaying) {
        mciSendStringW(L"pause ql_audio", nullptr, 0, nullptr);
        g_ql.isAudioPlaying = false;
        SetWindowTextW(g_ql.audioBtn, L"▶ 播放");
    } else {
        mciSendStringW(L"close ql_audio", nullptr, 0, nullptr);
        std::wstring openCmd = L"open \"" + g_ql.currentPath + L"\" alias ql_audio";
        if (mciSendStringW(openCmd.c_str(), nullptr, 0, nullptr) == 0) {
            if (mciSendStringW(L"play ql_audio", nullptr, 0, nullptr) == 0) {
                g_ql.isAudioPlaying = true;
                SetWindowTextW(g_ql.audioBtn, L"⏸ 暫停");
            }
        }
    }
    InvalidateRect(g_ql.audioBtn, nullptr, FALSE);
}

LRESULT CALLBACK PreviewWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            ApplyDarkWindowFrame(hwnd);
            EnsureFonts(hwnd);

            g_ql.hostHwnd = CreateWindowExW(
                0, kHostWndClass, L"",
                WS_CHILD | WS_CLIPCHILDREN,
                0, 0, 100, 100, hwnd,
                reinterpret_cast<HMENU>(IDC_PREVIEW_HOST),
                GetModuleHandleW(nullptr), nullptr);

            g_ql.editHwnd = CreateWindowExW(
                0, L"EDIT", L"",
                WS_CHILD | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL,
                0, 0, 100, 100, hwnd,
                reinterpret_cast<HMENU>(IDC_PREVIEW_TEXT_EDIT),
                GetModuleHandleW(nullptr), nullptr);
            SendMessageW(g_ql.editHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(g_ql.monoFont), FALSE);
            SendMessageW(g_ql.editHwnd, EM_SETLIMITTEXT, 1024 * 1024, 0);

            g_ql.openBtn = CreateWindowExW(
                0, L"BUTTON", L"用預設程式開啟",
                WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                0, 0, 120, 28, hwnd,
                reinterpret_cast<HMENU>(IDC_PREVIEW_OPEN_BTN),
                GetModuleHandleW(nullptr), nullptr);

            g_ql.audioBtn = CreateWindowExW(
                0, L"BUTTON", L"▶ 播放",
                WS_CHILD | BS_OWNERDRAW,
                0, 0, 90, 28, hwnd,
                reinterpret_cast<HMENU>(IDC_PREVIEW_AUDIO_BTN),
                GetModuleHandleW(nullptr), nullptr);
            return 0;
        }

        case WM_SIZE:
            LayoutPreviewControls(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
            PaintPreviewWindow(hwnd);
            return 0;

        case WM_DRAWITEM: {
            const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (dis && (dis->CtlID == IDC_PREVIEW_OPEN_BTN || dis->CtlID == IDC_PREVIEW_AUDIO_BTN)) {
                DrawOwnerButton(dis);
                return TRUE;
            }
            break;
        }

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, kTextColor);
            SetBkColor(hdc, kBgColor);
            return reinterpret_cast<LRESULT>(g_ql.darkBgBrush);
        }

        case WM_COMMAND: {
            WORD id = LOWORD(wParam);
            if (id == IDC_PREVIEW_OPEN_BTN) {
                std::wstring pathToOpen = g_ql.currentPath;
                CloseQuickLookPreview();
                if (!pathToOpen.empty()) {
                    ShellExecuteW(nullptr, L"open", pathToOpen.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                }
                return 0;
            }
            if (id == IDC_PREVIEW_AUDIO_BTN) {
                ToggleAudioPlayback();
                return 0;
            }
            break;
        }

        case WM_KEYDOWN: {
            if (wParam == VK_SPACE || wParam == VK_ESCAPE) {
                CloseQuickLookPreview();
                return 0;
            }
            break;
        }

        case WM_CLOSE:
            CloseQuickLookPreview();
            return 0;

        case WM_DPICHANGED: {
            EnsureFonts(hwnd);
            if (g_ql.editHwnd) {
                SendMessageW(g_ql.editHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(g_ql.monoFont), TRUE);
            }
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested) {
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                             suggested->right - suggested->left, suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            LayoutPreviewControls(hwnd);
            InvalidateRect(hwnd, nullptr, TRUE);
            return 0;
        }

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            mmi->ptMinTrackSize.x = ScaleDpi(420, hwnd);
            mmi->ptMinTrackSize.y = ScaleDpi(300, hwnd);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void EnsurePreviewWindowCreated() {
    if (g_ql.hwnd) return;

    g_ql.hwnd = CreateWindowExW(
        WS_EX_APPWINDOW,
        kPreviewWndClass,
        L"Quick Look",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 760, 560,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);

    if (g_ql.hwnd) {
        HICON hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP_ICON));
        if (hIcon) {
            SendMessageW(g_ql.hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(hIcon));
            SendMessageW(g_ql.hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hIcon));
        }
        SetPreviewWindowForHook(g_ql.hwnd);
    }
}

void ShowPreviewForPath(const std::wstring& path, HWND ownerExplorer, bool preserveGeometry, bool activateWindow) {
    EnsurePreviewWindowCreated();
    if (!g_ql.hwnd) return;

    DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return;

    ClearPreviewContent();

    g_ql.currentPath = path;
    g_ql.lastExplorerHwnd = ownerExplorer;
    g_ql.fileName = GetBaseName(path);

    // Query basic metadata
    bool isDir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    std::wstring ext = isDir ? L"" : GetFileExtension(path);

    SHFILEINFOW sfi = {};
    if (SHGetFileInfoW(path.c_str(), attrs, &sfi, sizeof(sfi), SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES)) {
        g_ql.typeName = sfi.szTypeName[0] ? sfi.szTypeName : (isDir ? L"資料夾" : L"檔案");
    } else {
        g_ql.typeName = isDir ? L"資料夾" : L"檔案";
    }

    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        ULONGLONG bytes = (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
        g_ql.sizeStr = isDir ? L"資料夾" : FormatBytes(bytes);
        g_ql.modifiedStr = FormatFileTime(fad.ftLastWriteTime);
        g_ql.createdStr = FormatFileTime(fad.ftCreationTime);
    } else {
        g_ql.sizeStr = L"-";
        g_ql.modifiedStr = L"-";
        g_ql.createdStr = L"-";
    }

    int desiredW = ScaleDpi(760, g_ql.hwnd);
    int desiredH = ScaleDpi(560, g_ql.hwnd);

    // 1. Folder
    if (isDir) {
        std::wstring summary;
        int dirs = 0, files = 0;
        ULONGLONG directBytes = 0;
        if (LoadFolderSummary(path, summary, dirs, files, directBytes)) {
            g_ql.mode = PreviewMode::Folder;
            SetWindowTextW(g_ql.editHwnd, summary.c_str());
            ShowWindow(g_ql.editHwnd, SW_SHOW);
            std::wostringstream meta;
            meta << L"資料夾  •  " << dirs << L" 個子資料夾，" << files << L" 個檔案  •  修改：" << g_ql.modifiedStr;
            g_ql.metaLine = meta.str();
            desiredW = ScaleDpi(720, g_ql.hwnd);
            desiredH = ScaleDpi(520, g_ql.hwnd);
        }
    }

    // 2. Image (via WIC)
    if (g_ql.mode == PreviewMode::None && IsImageExtension(ext)) {
        if (LoadImageViaWIC(path)) {
            g_ql.mode = PreviewMode::Image;
            std::wostringstream meta;
            meta << g_ql.typeName << L"  •  " << g_ql.imgWidth << L" × " << g_ql.imgHeight
                 << L"  •  " << g_ql.sizeStr << L"  •  " << g_ql.modifiedStr;
            g_ql.metaLine = meta.str();

            int barH = ScaleDpi(46, g_ql.hwnd);
            int chromeW = ScaleDpi(48, g_ql.hwnd);
            int chromeH = ScaleDpi(80, g_ql.hwnd) + barH;
            desiredW = static_cast<int>(g_ql.imgWidth) + chromeW;
            desiredH = static_cast<int>(g_ql.imgHeight) + chromeH;
        }
    }

    // 3. Text / Source Code
    if (g_ql.mode == PreviewMode::None && IsTextExtension(ext, g_ql.fileName)) {
        std::wstring text;
        bool truncated = false;
        if (LoadTextFileContent(path, text, truncated)) {
            g_ql.mode = PreviewMode::Text;
            SetWindowTextW(g_ql.editHwnd, text.c_str());
            ShowWindow(g_ql.editHwnd, SW_SHOW);
            g_ql.metaLine = g_ql.typeName + L"  •  " + g_ql.sizeStr + L"  •  修改：" + g_ql.modifiedStr;
            desiredW = ScaleDpi(820, g_ql.hwnd);
            desiredH = ScaleDpi(620, g_ql.hwnd);
        }
    }

    // 4. Windows Shell Preview Handler (PDF, Office, RTF, etc.)
    if (g_ql.mode == PreviewMode::None && !isDir && !IsAudioExtension(ext)) {
        if (!preserveGeometry) {
            CenterAndSizeWindow(g_ql.hwnd, ownerExplorer, ScaleDpi(860, g_ql.hwnd), ScaleDpi(680, g_ql.hwnd));
            preserveGeometry = true;
        }
        if (TryLoadShellPreviewHandler(path, ext)) {
            g_ql.mode = PreviewMode::ShellHandler;
            g_ql.metaLine = g_ql.typeName + L"  •  " + g_ql.sizeStr + L"  •  修改：" + g_ql.modifiedStr;
        }
    }

    // 5. Fallback: High-res Shell Thumbnail + Info Card (+ MCI audio play button if audio)
    if (g_ql.mode == PreviewMode::None) {
        g_ql.mode = PreviewMode::InfoCard;
        LoadShellThumbnail(path, 512);
        g_ql.metaLine = g_ql.typeName + L"  •  " + g_ql.sizeStr + L"  •  修改：" + g_ql.modifiedStr;
        desiredW = ScaleDpi(620, g_ql.hwnd);
        desiredH = ScaleDpi(470, g_ql.hwnd);

        if (IsAudioExtension(ext)) {
            g_ql.isAudioFile = true;
            SetWindowTextW(g_ql.audioBtn, L"▶ 播放");
            ShowWindow(g_ql.audioBtn, SW_SHOW);
        }
    }

    std::wstring title = g_ql.fileName + L" — Quick Look";
    SetWindowTextW(g_ql.hwnd, title.c_str());

    if (!preserveGeometry) {
        CenterAndSizeWindow(g_ql.hwnd, ownerExplorer, desiredW, desiredH);
    }

    LayoutPreviewControls(g_ql.hwnd);
    if (activateWindow) {
        ShowWindow(g_ql.hwnd, SW_SHOW);
        SetForegroundWindow(g_ql.hwnd);
    } else {
        ShowWindow(g_ql.hwnd, SW_SHOWNA);
    }
    InvalidateRect(g_ql.hwnd, nullptr, TRUE);
}

} // namespace

void InitQuickLook() {
    Gdiplus::GdiplusStartupInput gdipInput;
    Gdiplus::GdiplusStartup(&g_gdiplusToken, &gdipInput, nullptr);

    g_ql.darkBgBrush = CreateSolidBrush(kBgColor);

    WNDCLASSEXW hostWc = {};
    hostWc.cbSize = sizeof(hostWc);
    hostWc.lpfnWndProc = DefWindowProcW;
    hostWc.hInstance = GetModuleHandleW(nullptr);
    hostWc.hbrBackground = g_ql.darkBgBrush;
    hostWc.lpszClassName = kHostWndClass;
    RegisterClassExW(&hostWc);

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = PreviewWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = g_ql.darkBgBrush;
    wc.lpszClassName = kPreviewWndClass;
    RegisterClassExW(&wc);
}

void ShutdownQuickLook() {
    CloseQuickLookPreview();
    if (g_ql.hwnd) {
        SetPreviewWindowForHook(nullptr);
        DestroyWindow(g_ql.hwnd);
        g_ql.hwnd = nullptr;
    }
    if (g_ql.uiFont) DeleteObject(g_ql.uiFont);
    if (g_ql.boldFont) DeleteObject(g_ql.boldFont);
    if (g_ql.monoFont) DeleteObject(g_ql.monoFont);
    if (g_ql.darkBgBrush) DeleteObject(g_ql.darkBgBrush);

    if (g_gdiplusToken) {
        Gdiplus::GdiplusShutdown(g_gdiplusToken);
        g_gdiplusToken = 0;
    }
}

void ToggleQuickLookPreview(const std::wstring& filePath, HWND ownerExplorerHwnd) {
    if (IsQuickLookVisible() && _wcsicmp(g_ql.currentPath.c_str(), filePath.c_str()) == 0) {
        CloseQuickLookPreview();
        return;
    }
    bool wasVisible = IsQuickLookVisible();
    ShowPreviewForPath(filePath, ownerExplorerHwnd, wasVisible, true);
}

void RefreshQuickLookIfVisible(const std::wstring& filePath, HWND ownerExplorerHwnd) {
    if (!IsQuickLookVisible() || filePath.empty()) return;
    if (_wcsicmp(g_ql.currentPath.c_str(), filePath.c_str()) == 0) return;

    // Update preview without stealing focus away from Explorer so user can keep pressing arrow keys
    ShowPreviewForPath(filePath, ownerExplorerHwnd, true, false);
}

void CloseQuickLookPreview() {
    ClearPreviewContent();
    g_ql.currentPath.clear();
    if (g_ql.hwnd && IsWindowVisible(g_ql.hwnd)) {
        ShowWindow(g_ql.hwnd, SW_HIDE);
        if (g_ql.lastExplorerHwnd && IsWindow(g_ql.lastExplorerHwnd)) {
            SetForegroundWindow(g_ql.lastExplorerHwnd);
        }
    }
}

bool IsQuickLookVisible() {
    return g_ql.hwnd && IsWindowVisible(g_ql.hwnd);
}
