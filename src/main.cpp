#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include <string>

#include "config.h"
#include "explorer.h"
#include "hook.h"
#include "preview.h"
#include "resource.h"
#include "tray.h"
#include "updater.h"

namespace {

constexpr const wchar_t* kMainWndClass = L"MacFinderKeys_HiddenMainWnd";
constexpr const wchar_t* kSingleInstanceMutex = L"Local\\MacFinderKeys_SingleInstance_Mutex";
constexpr UINT_PTR kTimerExplorerNav = 100;
constexpr UINT_PTR kTimerAutoUpdate  = 101;

UINT g_msgTaskbarCreated = 0;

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

void RunSelfOrInstallerUninstall(HWND hwnd) {
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring selfPath(exePath);
    std::wstring dir = selfPath;
    size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        dir = dir.substr(0, slash);
    }

    // If installed via MacFinderKeys-Setup.exe, delegate to Uninstall.exe
    std::wstring uninstPath = dir + L"\\Uninstall.exe";
    if (GetFileAttributesW(uninstPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        ShellExecuteW(nullptr, L"open", uninstPath.c_str(), L"--uninstall", dir.c_str(), SW_SHOWNORMAL);
        return;
    }

    // Standalone / portable mode: clean everything and self-delete
    int ans = MessageBoxW(
        hwnd,
        L"確定要徹底刪除 MacFinderKeys 嗎？\n\n"
        L"這將會：\n"
        L"  • 停止並刪除目前的 MacFinderKeys.exe\n"
        L"  • 移除開機自動啟動與系統登錄項目\n"
        L"  • 刪除所有設定檔（%APPDATA%\\MacFinderKeys）",
        L"徹底解除安裝 MacFinderKeys",
        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
    if (ans != IDYES) {
        return;
    }

    SetAutoStartEnabled(false);
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\MacFinderKeys");

    wchar_t appData[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, appData))) {
        std::wstring cfgDir = std::wstring(appData) + L"\\MacFinderKeys";
        DeleteFileW((cfgDir + L"\\config.ini").c_str());
        RemoveDirectoryW(cfgDir.c_str());
    }

    DestroyWindow(hwnd);

    std::wstring cmd = L"/C ping 127.0.0.1 -n 2 > nul & del /f /q \"" + selfPath + L"\"";
    ShellExecuteW(nullptr, L"open", L"cmd.exe", cmd.c_str(), nullptr, SW_HIDE);
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_msgTaskbarCreated != 0 && msg == g_msgTaskbarCreated) {
        AddTrayIcon(hwnd);
        return 0;
    }

    switch (msg) {
        case WM_APP_ACTION: {
            ExecuteHookAction(static_cast<HookAction>(wParam));
            return 0;
        }

        case WM_APP_EXPLORER_NAV: {
            // Debounce slightly so Explorer updates its selection before we query IShellWindows
            SetTimer(hwnd, kTimerExplorerNav, 85, nullptr);
            return 0;
        }

        case WM_TIMER: {
            if (wParam == kTimerExplorerNav) {
                KillTimer(hwnd, kTimerExplorerNav);
                if (IsQuickLookVisible()) {
                    ExplorerContext ctx;
                    if (DetectExplorerFileList(ctx)) {
                        auto paths = GetSelectedExplorerPaths(ctx);
                        if (!paths.empty()) {
                            RefreshQuickLookIfVisible(paths[0], ctx.fgHwnd);
                        }
                    }
                }
                return 0;
            }
            if (wParam == kTimerAutoUpdate) {
                KillTimer(hwnd, kTimerAutoUpdate);
                if (GetConfig().autoCheckUpdate) {
                    CheckForUpdatesAsync(hwnd, true);
                }
                return 0;
            }
            break;
        }

        case WM_APP_TRAY: {
            if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                ShowTrayContextMenu(hwnd);
            } else if (lParam == WM_LBUTTONDBLCLK) {
                ShowHelpDialog(hwnd);
            }
            return 0;
        }

        case WM_COMMAND: {
            AppConfig& cfg = GetConfig();
            switch (LOWORD(wParam)) {
                case IDM_TOGGLE_ALL:
                    cfg.enableAll = !cfg.enableAll;
                    if (!cfg.enableAll) CloseQuickLookPreview();
                    SaveConfig();
                    UpdateTrayTooltip(hwnd);
                    break;
                case IDM_TOGGLE_QUICKLOOK:
                    cfg.enableQuickLook = !cfg.enableQuickLook;
                    if (!cfg.enableQuickLook) CloseQuickLookPreview();
                    SaveConfig();
                    break;
                case IDM_TOGGLE_ENTER_RENAME:
                    cfg.enableEnterRename = !cfg.enableEnterRename;
                    SaveConfig();
                    break;
                case IDM_TOGGLE_CTRL_OPEN:
                    cfg.enableCtrlOpen = !cfg.enableCtrlOpen;
                    SaveConfig();
                    break;
                case IDM_TOGGLE_CTRL_UP:
                    cfg.enableCtrlUp = !cfg.enableCtrlUp;
                    SaveConfig();
                    break;
                case IDM_TOGGLE_CTRL_DELETE:
                    cfg.enableCtrlBackspaceDelete = !cfg.enableCtrlBackspaceDelete;
                    SaveConfig();
                    break;
                case IDM_TOGGLE_CTRL_INFO:
                    cfg.enableCtrlInfo = !cfg.enableCtrlInfo;
                    SaveConfig();
                    break;
                case IDM_TOGGLE_CTRL_DUP:
                    cfg.enableCtrlDuplicate = !cfg.enableCtrlDuplicate;
                    SaveConfig();
                    break;
                case IDM_TOGGLE_CTRL_NAV:
                    cfg.enableCtrlNavBackForward = !cfg.enableCtrlNavBackForward;
                    SaveConfig();
                    break;
                case IDM_TOGGLE_AUTOSTART:
                    SetAutoStartEnabled(!IsAutoStartEnabled());
                    break;
                case IDM_TOGGLE_AUTO_UPDATE:
                    cfg.autoCheckUpdate = !cfg.autoCheckUpdate;
                    SaveConfig();
                    break;
                case IDM_SHOW_HELP:
                    ShowHelpDialog(hwnd);
                    break;
                case IDM_CHECK_UPDATE:
                    CheckForUpdatesAsync(hwnd, false);
                    break;
                case IDM_UNINSTALL:
                    RunSelfOrInstallerUninstall(hwnd);
                    break;
                case IDM_EXIT:
                    DestroyWindow(hwnd);
                    break;
                default:
                    break;
            }
            return 0;
        }

        case WM_DESTROY:
            KillTimer(hwnd, kTimerExplorerNav);
            KillTimer(hwnd, kTimerAutoUpdate);
            UninstallKeyboardHook();
            ShutdownQuickLook();
            RemoveTrayIcon(hwnd);
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    EnablePerMonitorDpiAwareness();

    // Prevent multiple instances
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kSingleInstanceMutex);
    if (!hMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (hMutex) CloseHandle(hMutex);
        MessageBoxW(nullptr,
                    L"MacFinderKeys 已經在右下角系統匣執行中。\n右鍵點擊系統匣圖示可進行設定或結束程式。",
                    L"MacFinderKeys", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    LoadConfig();
    InitQuickLook();

    g_msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = kMainWndClass;
    RegisterClassExW(&wc);

    HWND mainHwnd = CreateWindowExW(
        0, kMainWndClass, L"MacFinderKeys",
        0, 0, 0, 0, 0,
        nullptr, nullptr, hInstance, nullptr);

    if (!mainHwnd) {
        ShutdownQuickLook();
        if (SUCCEEDED(hrCom)) CoUninitialize();
        CloseHandle(hMutex);
        return 1;
    }

    AddTrayIcon(mainHwnd);

    if (!InstallKeyboardHook(mainHwnd)) {
        MessageBoxW(mainHwnd,
                    L"無法安裝系統鍵盤掛鉤，請嘗試以一般或系統管理員權限重新執行。",
                    L"MacFinderKeys 錯誤", MB_OK | MB_ICONERROR);
        DestroyWindow(mainHwnd);
    } else {
        ShowTrayBalloon(
            mainHwnd,
            L"MacFinderKeys 已啟動",
            L"在檔案總管或桌面按 Space 預覽、Enter 改檔名、Ctrl+Backspace 刪除。\n右鍵點擊此圖示可調整設定。");
        if (GetConfig().autoCheckUpdate) {
            SetTimer(mainHwnd, kTimerAutoUpdate, 6000, nullptr);
        }
    }

    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (SUCCEEDED(hrCom)) CoUninitialize();
    CloseHandle(hMutex);
    return static_cast<int>(msg.wParam);
}
