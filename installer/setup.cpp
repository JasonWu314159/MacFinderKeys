#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <string>
#include <vector>

#include "setup_resource.h"
#include "../src/version.h"

namespace {

constexpr const wchar_t* kSetupWndClass   = L"MacFinderKeys_SetupWnd";
constexpr const wchar_t* kAppMainWndClass = L"MacFinderKeys_HiddenMainWnd";
constexpr const wchar_t* kAppName         = L"MacFinderKeys";
constexpr const wchar_t* kAppVersion      = APP_VERSION_WSTR;
constexpr const wchar_t* kRunRegKey       = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kUninstallRegKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\MacFinderKeys";

HFONT g_titleFont = nullptr;
HFONT g_bodyFont = nullptr;
HFONT g_smallFont = nullptr;
HWND g_chkAutoStart = nullptr;
HWND g_chkDesktop = nullptr;
HWND g_chkLaunch = nullptr;
HWND g_btnInstall = nullptr;
HWND g_btnUninstall = nullptr;
HWND g_btnCancel = nullptr;
HWND g_lblStatus = nullptr;
bool g_isAlreadyInstalled = false;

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

void EnablePerMonitorDpiAwareness() {
    using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    auto fn = reinterpret_cast<SetDpiCtxFn>(
        reinterpret_cast<void*>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext")));
    if (fn) {
        fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    } else {
        SetProcessDPIAware();
    }
}

std::wstring GetFolder(int csidl) {
    wchar_t buf[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, csidl, nullptr, SHGFP_TYPE_CURRENT, buf))) {
        return buf;
    }
    return L"";
}

std::wstring GetInstallDir() {
    std::wstring localApp = GetFolder(CSIDL_LOCAL_APPDATA);
    if (localApp.empty()) return L"";
    return localApp + L"\\Programs\\MacFinderKeys";
}

std::wstring GetStartMenuFolder() {
    std::wstring programs = GetFolder(CSIDL_PROGRAMS);
    if (programs.empty()) return L"";
    return programs + L"\\MacFinderKeys";
}

std::wstring GetDesktopShortcutPath() {
    std::wstring desktop = GetFolder(CSIDL_DESKTOPDIRECTORY);
    if (desktop.empty()) return L"";
    return desktop + L"\\MacFinderKeys.lnk";
}

void EnsureDirectoryTree(const std::wstring& path) {
    SHCreateDirectoryExW(nullptr, path.c_str(), nullptr);
}

void StopRunningApp() {
    HWND hRunning = FindWindowW(kAppMainWndClass, nullptr);
    if (!hRunning) return;

    DWORD pid = 0;
    GetWindowThreadProcessId(hRunning, &pid);

    // Ask the running instance to shut down cleanly via its Exit command (compatible with v1.0.0+)
    PostMessageW(hRunning, WM_COMMAND, 1012 /* IDM_EXIT */, 0);

    if (pid != 0) {
        HANDLE hProc = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
        if (hProc) {
            if (WaitForSingleObject(hProc, 3000) == WAIT_TIMEOUT) {
                TerminateProcess(hProc, 0);
                WaitForSingleObject(hProc, 1500);
            }
            CloseHandle(hProc);
        }
    } else {
        Sleep(400);
    }
}

bool ExtractPayloadExe(const std::wstring& destPath, DWORD& outSizeBytes) {
    outSizeBytes = 0;
    HMODULE hMod = GetModuleHandleW(nullptr);
    HRSRC hRes = FindResourceW(hMod, MAKEINTRESOURCEW(IDR_PAYLOAD_EXE), RT_RCDATA);
    if (!hRes) return false;

    DWORD size = SizeofResource(hMod, hRes);
    HGLOBAL hMem = LoadResource(hMod, hRes);
    if (!hMem || size == 0) return false;

    const void* data = LockResource(hMem);
    if (!data) return false;

    HANDLE hFile = CreateFileW(destPath.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    DWORD written = 0;
    BOOL ok = WriteFile(hFile, data, size, &written, nullptr);
    CloseHandle(hFile);

    if (!ok || written != size) return false;
    outSizeBytes = size;
    return true;
}

bool CreateShortcut(const std::wstring& lnkPath,
                    const std::wstring& targetPath,
                    const std::wstring& args,
                    const std::wstring& workDir,
                    const std::wstring& desc,
                    const std::wstring& iconPath) {
    IShellLinkW* pLink = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IShellLinkW, reinterpret_cast<void**>(&pLink));
    if (FAILED(hr) || !pLink) return false;

    pLink->SetPath(targetPath.c_str());
    if (!args.empty()) pLink->SetArguments(args.c_str());
    if (!workDir.empty()) pLink->SetWorkingDirectory(workDir.c_str());
    if (!desc.empty()) pLink->SetDescription(desc.c_str());
    if (!iconPath.empty()) pLink->SetIconLocation(iconPath.c_str(), 0);

    IPersistFile* pFile = nullptr;
    hr = pLink->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&pFile));
    bool ok = false;
    if (SUCCEEDED(hr) && pFile) {
        ok = SUCCEEDED(pFile->Save(lnkPath.c_str(), TRUE));
        pFile->Release();
    }
    pLink->Release();
    return ok;
}

void WriteRegStr(HKEY hKey, const wchar_t* name, const std::wstring& val) {
    RegSetValueExW(hKey, name, 0, REG_SZ,
                   reinterpret_cast<const BYTE*>(val.c_str()),
                   static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
}

void WriteRegDword(HKEY hKey, const wchar_t* name, DWORD val) {
    RegSetValueExW(hKey, name, 0, REG_DWORD,
                   reinterpret_cast<const BYTE*>(&val), sizeof(DWORD));
}

void RegisterUninstallEntry(const std::wstring& installDir,
                            const std::wstring& appExePath,
                            const std::wstring& uninstExePath,
                            DWORD payloadBytes) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstallRegKey, 0, nullptr, 0,
                        KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return;
    }

    WriteRegStr(hKey, L"DisplayName", L"MacFinderKeys");
    WriteRegStr(hKey, L"DisplayVersion", kAppVersion);
    WriteRegStr(hKey, L"Publisher", L"JasonWu314159");
    WriteRegStr(hKey, L"DisplayIcon", appExePath + L",0");
    WriteRegStr(hKey, L"InstallLocation", installDir);
    WriteRegStr(hKey, L"UninstallString", L"\"" + uninstExePath + L"\" --uninstall");
    WriteRegStr(hKey, L"URLInfoAbout", L"https://github.com/JasonWu314159/MacFinderKeys");
    WriteRegDword(hKey, L"EstimatedSize", (payloadBytes / 1024) + 1600);
    WriteRegDword(hKey, L"NoModify", 1);
    WriteRegDword(hKey, L"NoRepair", 1);

    RegCloseKey(hKey);
}

void SetAutoStart(const std::wstring& appExePath, bool enable) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegKey, 0, KEY_WRITE, &hKey) != ERROR_SUCCESS) {
        return;
    }
    if (enable) {
        WriteRegStr(hKey, kAppName, L"\"" + appExePath + L"\"");
    } else {
        RegDeleteValueW(hKey, kAppName);
    }
    RegCloseKey(hKey);
}

int RunUninstall(HWND parentHwnd) {
    int ans = MessageBoxW(
        parentHwnd,
        L"確定要從這台電腦解除安裝 MacFinderKeys 嗎？\n\n"
        L"將會移除：\n"
        L"  • 主程式與安裝資料夾（%LOCALAPPDATA%\\Programs\\MacFinderKeys）\n"
        L"  • 開始功能表與桌面捷徑\n"
        L"  • 開機自動啟動與 Windows 應用程式登錄項目",
        L"解除安裝 MacFinderKeys",
        MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
    if (ans != IDYES) {
        return 0;
    }

    int purgeAns = MessageBoxW(
        parentHwnd,
        L"是否要執行「完整清除資料」，一併刪除本程式的個人設定檔？\n\n"
        L"  • 選擇「是」：完整刪除 %APPDATA%\\MacFinderKeys\\config.ini 設定檔\n"
        L"  • 選擇「否」：一般卸載，保留設定檔以便日後重新安裝時沿用",
        L"是否一併清除個人設定？",
        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
    bool purgeConfig = (purgeAns == IDYES);

    StopRunningApp();

    // Remove auto-start and uninstall registry keys
    SetAutoStart(L"", false);
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallRegKey);

    // Remove Start Menu shortcuts and folder
    std::wstring startMenu = GetStartMenuFolder();
    if (!startMenu.empty()) {
        DeleteFileW((startMenu + L"\\MacFinderKeys.lnk").c_str());
        DeleteFileW((startMenu + L"\\解除安裝 MacFinderKeys.lnk").c_str());
        RemoveDirectoryW(startMenu.c_str());
    }

    // Remove Desktop shortcut
    std::wstring deskLnk = GetDesktopShortcutPath();
    if (!deskLnk.empty()) {
        DeleteFileW(deskLnk.c_str());
    }

    // Remove user config folder only when confirmed by user
    if (purgeConfig) {
        std::wstring appData = GetFolder(CSIDL_APPDATA);
        if (!appData.empty()) {
            std::wstring cfgDir = appData + L"\\MacFinderKeys";
            DeleteFileW((cfgDir + L"\\config.ini").c_str());
            RemoveDirectoryW(cfgDir.c_str());
        }
    }

    // Remove main exe
    std::wstring installDir = GetInstallDir();
    if (!installDir.empty()) {
        DeleteFileW((installDir + L"\\MacFinderKeys.exe").c_str());
    }

    MessageBoxW(
        parentHwnd,
        purgeConfig
            ? L"MacFinderKeys 及所有設定檔與系統登錄項目已完整清除！"
            : L"MacFinderKeys 已完成解除安裝（個人設定檔已保留）。",
        L"解除安裝完成",
        MB_OK | MB_ICONINFORMATION);

    // Schedule removal of Uninstall.exe and installDir after this process exits
    if (!installDir.empty()) {
        std::wstring cmd = L"/C ping 127.0.0.1 -n 2 > nul & rd /s /q \"" + installDir + L"\"";
        ShellExecuteW(nullptr, L"open", L"cmd.exe", cmd.c_str(), nullptr, SW_HIDE);
    }
    return 1;
}

bool IsExistingAutoStartEnabled() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    bool exists = (RegQueryValueExW(hKey, kAppName, nullptr, &type, nullptr, &size) == ERROR_SUCCESS &&
                   type == REG_SZ && size > sizeof(wchar_t));
    RegCloseKey(hKey);
    return exists;
}

bool PerformInstall(HWND hwnd, bool autoStart, bool desktopShortcut, bool launchAfter, std::wstring& errMsg) {
    std::wstring installDir = GetInstallDir();
    if (installDir.empty()) {
        errMsg = L"無法取得本機應用程式資料夾路徑（LOCALAPPDATA）。";
        return false;
    }

    if (g_lblStatus) SetWindowTextW(g_lblStatus, L"正在停止舊版本並準備安裝資料夾...");
    if (hwnd) UpdateWindow(hwnd);
    StopRunningApp();
    EnsureDirectoryTree(installDir);

    std::wstring appExePath = installDir + L"\\MacFinderKeys.exe";
    std::wstring uninstExePath = installDir + L"\\Uninstall.exe";

    if (g_lblStatus) SetWindowTextW(g_lblStatus, L"正在寫入 MacFinderKeys.exe...");
    if (hwnd) UpdateWindow(hwnd);
    DWORD payloadBytes = 0;
    if (!ExtractPayloadExe(appExePath, payloadBytes)) {
        errMsg = L"無法寫入程式檔案到：\n" + appExePath + L"\n\n請確認檔案未被其他程式鎖定或防毒軟體阻擋。";
        return false;
    }

    // Copy current installer binary as Uninstall.exe (skip if already running from same path)
    wchar_t selfPath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
    if (_wcsicmp(selfPath, uninstExePath.c_str()) != 0) {
        CopyFileW(selfPath, uninstExePath.c_str(), FALSE);
    }

    if (g_lblStatus) SetWindowTextW(g_lblStatus, L"正在建立捷徑與系統登錄項目...");
    if (hwnd) UpdateWindow(hwnd);

    // Start Menu shortcuts
    std::wstring startMenu = GetStartMenuFolder();
    if (!startMenu.empty()) {
        EnsureDirectoryTree(startMenu);
        CreateShortcut(startMenu + L"\\MacFinderKeys.lnk",
                       appExePath, L"", installDir,
                       L"Windows 仿 Mac 檔案操作快捷鍵與空白鍵預覽", appExePath);
        CreateShortcut(startMenu + L"\\解除安裝 MacFinderKeys.lnk",
                       uninstExePath, L"--uninstall", installDir,
                       L"解除安裝 MacFinderKeys", uninstExePath);
    }

    // Desktop shortcut
    std::wstring deskLnk = GetDesktopShortcutPath();
    if (desktopShortcut && !deskLnk.empty()) {
        CreateShortcut(deskLnk, appExePath, L"", installDir,
                       L"Windows 仿 Mac 檔案操作快捷鍵與空白鍵預覽", appExePath);
    }

    // Auto-start & Windows Installed Apps registration
    SetAutoStart(appExePath, autoStart);
    RegisterUninstallEntry(installDir, appExePath, uninstExePath, payloadBytes);

    if (g_lblStatus) SetWindowTextW(g_lblStatus, L"安裝完成！");
    if (hwnd) UpdateWindow(hwnd);

    if (launchAfter) {
        ShellExecuteW(nullptr, L"open", appExePath.c_str(), nullptr, installDir.c_str(), SW_SHOWNORMAL);
    }
    return true;
}

int RunSilentUpdate() {
    bool keepAutoStart = IsExistingAutoStartEnabled();
    std::wstring deskLnk = GetDesktopShortcutPath();
    bool keepDesktop = (!deskLnk.empty() && GetFileAttributesW(deskLnk.c_str()) != INVALID_FILE_ATTRIBUTES);

    std::wstring errMsg;
    if (!PerformInstall(nullptr, keepAutoStart, keepDesktop, true, errMsg)) {
        MessageBoxW(nullptr,
                    (L"自動更新失敗，既有版本與設定已保留：\n\n" + errMsg).c_str(),
                    L"MacFinderKeys 更新失敗",
                    MB_OK | MB_ICONERROR);
        std::wstring installDir = GetInstallDir();
        std::wstring appExePath = installDir + L"\\MacFinderKeys.exe";
        if (!installDir.empty() && GetFileAttributesW(appExePath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            ShellExecuteW(nullptr, L"open", appExePath.c_str(), nullptr, installDir.c_str(), SW_SHOWNORMAL);
        }
        return 1;
    }

    // Clean up temporary downloaded setup executable if located in %TEMP%
    wchar_t tempDir[MAX_PATH] = {};
    wchar_t selfPath[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tempDir) > 0 && GetModuleFileNameW(nullptr, selfPath, MAX_PATH) > 0) {
        size_t tempLen = wcslen(tempDir);
        if (tempLen > 0 && _wcsnicmp(selfPath, tempDir, tempLen) == 0) {
            std::wstring cmd = L"/C ping 127.0.0.1 -n 3 > nul & del /f /q \"" + std::wstring(selfPath) + L"\"";
            ShellExecuteW(nullptr, L"open", L"cmd.exe", cmd.c_str(), nullptr, SW_HIDE);
        }
    }
    return 0;
}

LRESULT CALLBACK SetupWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            DWORD roundPref = 2;
            DwmSetWindowAttribute(hwnd, 33, &roundPref, sizeof(roundPref));

            g_titleFont = CreateFontW(-ScaleDpi(20, hwnd), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            g_bodyFont = CreateFontW(-ScaleDpi(13, hwnd), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                     CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            g_smallFont = CreateFontW(-ScaleDpi(12, hwnd), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

            int x = ScaleDpi(28, hwnd);
            int w = ScaleDpi(424, hwnd);
            int y = ScaleDpi(168, hwnd);

            g_chkAutoStart = CreateWindowExW(
                0, L"BUTTON", L"開機時自動啟動 MacFinderKeys（可稍後於系統匣切換）",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                x, y, w, ScaleDpi(24, hwnd), hwnd,
                reinterpret_cast<HMENU>(IDC_CHK_AUTOSTART), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(g_chkAutoStart, WM_SETFONT, reinterpret_cast<WPARAM>(g_bodyFont), FALSE);

            y += ScaleDpi(30, hwnd);
            g_chkDesktop = CreateWindowExW(
                0, L"BUTTON", L"建立桌面捷徑",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                x, y, w, ScaleDpi(24, hwnd), hwnd,
                reinterpret_cast<HMENU>(IDC_CHK_DESKTOP), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(g_chkDesktop, WM_SETFONT, reinterpret_cast<WPARAM>(g_bodyFont), FALSE);
            SendMessageW(g_chkDesktop, BM_SETCHECK, BST_CHECKED, 0);

            y += ScaleDpi(30, hwnd);
            g_chkLaunch = CreateWindowExW(
                0, L"BUTTON", L"安裝完成後立即啟動",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                x, y, w, ScaleDpi(24, hwnd), hwnd,
                reinterpret_cast<HMENU>(IDC_CHK_LAUNCH), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(g_chkLaunch, WM_SETFONT, reinterpret_cast<WPARAM>(g_bodyFont), FALSE);
            SendMessageW(g_chkLaunch, BM_SETCHECK, BST_CHECKED, 0);

            y += ScaleDpi(36, hwnd);
            std::wstring pathHint = L"安裝位置：" + GetInstallDir();
            g_lblStatus = CreateWindowExW(
                0, L"STATIC", pathHint.c_str(),
                WS_CHILD | WS_VISIBLE | SS_PATHELLIPSIS,
                x, y, w, ScaleDpi(22, hwnd), hwnd,
                reinterpret_cast<HMENU>(IDC_LBL_STATUS), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(g_lblStatus, WM_SETFONT, reinterpret_cast<WPARAM>(g_smallFont), FALSE);

            int btnW = ScaleDpi(96, hwnd);
            int btnH = ScaleDpi(34, hwnd);
            int btnY = ScaleDpi(316, hwnd);

            std::wstring existingExe = GetInstallDir() + L"\\MacFinderKeys.exe";
            g_isAlreadyInstalled = (GetFileAttributesW(existingExe.c_str()) != INVALID_FILE_ATTRIBUTES);

            if (g_isAlreadyInstalled) {
                g_btnUninstall = CreateWindowExW(
                    0, L"BUTTON", L"徹底移除",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                    x, btnY, ScaleDpi(108, hwnd), btnH, hwnd,
                    reinterpret_cast<HMENU>(IDC_BTN_UNINSTALL), GetModuleHandleW(nullptr), nullptr);
                SendMessageW(g_btnUninstall, WM_SETFONT, reinterpret_cast<WPARAM>(g_bodyFont), FALSE);
            }

            g_btnCancel = CreateWindowExW(
                0, L"BUTTON", L"取消",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                ScaleDpi(480 - 28 - 96, hwnd), btnY, btnW, btnH, hwnd,
                reinterpret_cast<HMENU>(IDC_BTN_CANCEL), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(g_btnCancel, WM_SETFONT, reinterpret_cast<WPARAM>(g_bodyFont), FALSE);

            g_btnInstall = CreateWindowExW(
                0, L"BUTTON", g_isAlreadyInstalled ? L"重新安裝 / 更新" : L"開始安裝",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                ScaleDpi(480 - 28 - 96 - 10 - 132, hwnd), btnY, ScaleDpi(132, hwnd), btnH, hwnd,
                reinterpret_cast<HMENU>(IDC_BTN_INSTALL), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(g_btnInstall, WM_SETFONT, reinterpret_cast<WPARAM>(g_bodyFont), FALSE);
            return 0;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps = {};
            HDC hdc = BeginPaint(hwnd, &ps);

            RECT client = {};
            GetClientRect(hwnd, &client);
            FillRect(hdc, &client, GetSysColorBrush(COLOR_WINDOW));

            // Top header banner
            int headerH = ScaleDpi(92, hwnd);
            RECT hdrRc = { 0, 0, client.right, headerH };
            HBRUSH hdrBr = CreateSolidBrush(RGB(24, 118, 224));
            FillRect(hdc, &hdrRc, hdrBr);
            DeleteObject(hdrBr);

            // Draw app icon in header
            int iconSize = ScaleDpi(48, hwnd);
            HICON hIcon = static_cast<HICON>(LoadImageW(
                GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_SETUP_ICON),
                IMAGE_ICON, iconSize, iconSize, LR_DEFAULTCOLOR));
            if (hIcon) {
                DrawIconEx(hdc, ScaleDpi(26, hwnd), (headerH - iconSize) / 2,
                           hIcon, iconSize, iconSize, 0, nullptr, DI_NORMAL);
                DestroyIcon(hIcon);
            }

            SetBkMode(hdc, TRANSPARENT);
            int textX = ScaleDpi(88, hwnd);

            HFONT oldF = static_cast<HFONT>(SelectObject(hdc, g_titleFont));
            SetTextColor(hdc, RGB(255, 255, 255));
            RECT titleRc = { textX, ScaleDpi(18, hwnd), client.right - ScaleDpi(20, hwnd), ScaleDpi(50, hwnd) };
            DrawTextW(hdc, L"MacFinderKeys v" APP_VERSION_WSTR, -1, &titleRc, DT_LEFT | DT_SINGLELINE);

            SelectObject(hdc, g_bodyFont);
            SetTextColor(hdc, RGB(224, 240, 255));
            RECT subRc = { textX, ScaleDpi(52, hwnd), client.right - ScaleDpi(20, hwnd), ScaleDpi(78, hwnd) };
            DrawTextW(hdc, L"Windows 仿 Mac 檔案操作快捷鍵與空白鍵快速預覽", -1, &subRc, DT_LEFT | DT_SINGLELINE);

            // Intro description below header
            SetTextColor(hdc, RGB(40, 40, 46));
            RECT descRc = { ScaleDpi(28, hwnd), headerH + ScaleDpi(16, hwnd),
                            client.right - ScaleDpi(28, hwnd), headerH + ScaleDpi(64, hwnd) };
            DrawTextW(hdc,
                      L"本精靈會將 MacFinderKeys 安裝至目前使用者的應用程式目錄（無需管理員權限），"
                      L"並建立開始功能表捷徑與標準移除程式。",
                      -1, &descRc, DT_LEFT | DT_WORDBREAK);

            // Bottom divider line
            RECT divRc = { 0, ScaleDpi(300, hwnd), client.right, ScaleDpi(301, hwnd) };
            HBRUSH divBr = CreateSolidBrush(RGB(228, 228, 232));
            FillRect(hdc, &divRc, divBr);
            DeleteObject(divBr);

            SelectObject(hdc, oldF);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetBkColor(hdc, GetSysColor(COLOR_WINDOW));
            if (reinterpret_cast<HWND>(lParam) == g_lblStatus) {
                SetTextColor(hdc, RGB(100, 100, 110));
            } else {
                SetTextColor(hdc, RGB(28, 28, 32));
            }
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        }

        case WM_COMMAND: {
            WORD id = LOWORD(wParam);
            if (id == IDC_BTN_CANCEL) {
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDC_BTN_UNINSTALL) {
                if (RunUninstall(hwnd) != 0) {
                    DestroyWindow(hwnd);
                }
                return 0;
            }
            if (id == IDC_BTN_INSTALL) {
                EnableWindow(g_btnInstall, FALSE);
                EnableWindow(g_btnCancel, FALSE);
                if (g_btnUninstall) EnableWindow(g_btnUninstall, FALSE);

                bool autoStart = (SendMessageW(g_chkAutoStart, BM_GETCHECK, 0, 0) == BST_CHECKED);
                bool desktop = (SendMessageW(g_chkDesktop, BM_GETCHECK, 0, 0) == BST_CHECKED);
                bool launch = (SendMessageW(g_chkLaunch, BM_GETCHECK, 0, 0) == BST_CHECKED);

                std::wstring errMsg;
                if (PerformInstall(hwnd, autoStart, desktop, launch, errMsg)) {
                    MessageBoxW(
                        hwnd,
                        L"MacFinderKeys 安裝完成！\n\n"
                        L"• 按 Space 預覽檔案、Enter 改檔名、Ctrl+Backspace 移至回收筒\n"
                        L"• 右鍵點擊右下角系統匣圖示可個別調整快捷鍵設定\n"
                        L"• 日後可從 Windows「設定 → 應用程式」隨時完整解除安裝",
                        L"安裝成功",
                        MB_OK | MB_ICONINFORMATION);
                    DestroyWindow(hwnd);
                } else {
                    MessageBoxW(hwnd, errMsg.c_str(), L"安裝失敗", MB_OK | MB_ICONERROR);
                    EnableWindow(g_btnInstall, TRUE);
                    EnableWindow(g_btnCancel, TRUE);
                    if (g_btnUninstall) EnableWindow(g_btnUninstall, TRUE);
                }
                return 0;
            }
            break;
        }

        case WM_DESTROY:
            if (g_titleFont) DeleteObject(g_titleFont);
            if (g_bodyFont) DeleteObject(g_bodyFont);
            if (g_smallFont) DeleteObject(g_smallFont);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int) {
    EnablePerMonitorDpiAwareness();
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // Check for --uninstall mode
    if (lpCmdLine && wcsstr(lpCmdLine, L"--uninstall") != nullptr) {
        int rc = RunUninstall(nullptr);
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return rc;
    }

    // Check for --silent-update mode (used by one-click auto-updater)
    if (lpCmdLine && wcsstr(lpCmdLine, L"--silent-update") != nullptr) {
        int rc = RunSilentUpdate();
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return rc;
    }

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = SetupWndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_SETUP_ICON));
    wc.lpszClassName = kSetupWndClass;
    RegisterClassExW(&wc);

    // Compute DPI-scaled outer window size centered on primary monitor
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    HWND desktop = GetDesktopWindow();
    RECT rc = { 0, 0, ScaleDpi(480, desktop), ScaleDpi(372, desktop) };
    AdjustWindowRect(&rc, style, FALSE);
    int winW = rc.right - rc.left;
    int winH = rc.bottom - rc.top;

    int scrW = GetSystemMetrics(SM_CXSCREEN);
    int scrH = GetSystemMetrics(SM_CYSCREEN);

    HWND hwnd = CreateWindowExW(
        0, kSetupWndClass, L"安裝 MacFinderKeys",
        style,
        (scrW - winW) / 2, (scrH - winH) / 2, winW, winH,
        nullptr, nullptr, hInstance, nullptr);

    if (!hwnd) {
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return 1;
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (SUCCEEDED(hrCom)) CoUninitialize();
    return static_cast<int>(msg.wParam);
}
