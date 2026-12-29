#include "tray.h"
#include "config.h"
#include "resource.h"
#include "version.h"

#include <shellapi.h>
#include <string>

namespace {

constexpr UINT kTrayIconId = 1;
NOTIFYICONDATAW g_nid = {};
bool g_trayAdded = false;

void AppendCheckItem(HMENU menu, UINT id, const wchar_t* label, bool checked, bool enabled = true) {
    UINT flags = MF_STRING | (checked ? MF_CHECKED : MF_UNCHECKED) | (enabled ? MF_ENABLED : MF_GRAYED);
    AppendMenuW(menu, flags, id, label);
}

} // namespace

bool AddTrayIcon(HWND hwnd) {
    ZeroMemory(&g_nid, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = kTrayIconId;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_APP_TRAY;
    g_nid.hIcon = static_cast<HICON>(LoadImageW(
        GetModuleHandleW(nullptr),
        MAKEINTRESOURCEW(IDI_APP_ICON),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR));
    if (!g_nid.hIcon) {
        g_nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    }

    const AppConfig& cfg = GetConfig();
    wcsncpy(g_nid.szTip,
            cfg.enableAll ? L"MacFinderKeys v" APP_VERSION_WSTR L"（執行中）"
                          : L"MacFinderKeys v" APP_VERSION_WSTR L"（已暫停）",
            ARRAYSIZE(g_nid.szTip) - 1);

    g_trayAdded = (Shell_NotifyIconW(NIM_ADD, &g_nid) != FALSE);
    return g_trayAdded;
}

void UpdateTrayTooltip(HWND hwnd) {
    if (!g_trayAdded) return;
    g_nid.hWnd = hwnd;
    g_nid.uFlags = NIF_TIP;
    const AppConfig& cfg = GetConfig();
    wcsncpy(g_nid.szTip,
            cfg.enableAll ? L"MacFinderKeys v" APP_VERSION_WSTR L"（執行中）"
                          : L"MacFinderKeys v" APP_VERSION_WSTR L"（已暫停）",
            ARRAYSIZE(g_nid.szTip) - 1);
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

void RemoveTrayIcon(HWND hwnd) {
    if (!g_trayAdded) return;
    g_nid.hWnd = hwnd;
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    if (g_nid.hIcon) {
        DestroyIcon(g_nid.hIcon);
        g_nid.hIcon = nullptr;
    }
    g_trayAdded = false;
}

void ShowTrayBalloon(HWND hwnd, const wchar_t* title, const wchar_t* body) {
    if (!g_trayAdded) return;
    NOTIFYICONDATAW nid = g_nid;
    nid.hWnd = hwnd;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
    wcsncpy(nid.szInfoTitle, title, ARRAYSIZE(nid.szInfoTitle) - 1);
    wcsncpy(nid.szInfo, body, ARRAYSIZE(nid.szInfo) - 1);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void ShowTrayContextMenu(HWND hwnd) {
    const AppConfig& cfg = GetConfig();

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendCheckItem(menu, IDM_TOGGLE_ALL, L"啟用 MacFinderKeys", cfg.enableAll);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    AppendCheckItem(menu, IDM_TOGGLE_QUICKLOOK, L"空白鍵預覽檔案 (Space)", cfg.enableQuickLook, cfg.enableAll);

    HMENU sub = CreatePopupMenu();
    if (sub) {
        AppendCheckItem(sub, IDM_TOGGLE_ENTER_RENAME, L"Enter\t重新命名檔案", cfg.enableEnterRename, cfg.enableAll);
        AppendCheckItem(sub, IDM_TOGGLE_CTRL_OPEN,    L"Ctrl + ↓ / O\t開啟檔案或資料夾", cfg.enableCtrlOpen, cfg.enableAll);
        AppendCheckItem(sub, IDM_TOGGLE_CTRL_UP,      L"Ctrl + ↑\t回到上一層資料夾", cfg.enableCtrlUp, cfg.enableAll);
        AppendCheckItem(sub, IDM_TOGGLE_CTRL_DELETE,  L"Ctrl + Backspace\t移至資源回收筒", cfg.enableCtrlBackspaceDelete, cfg.enableAll);
        AppendCheckItem(sub, IDM_TOGGLE_CTRL_INFO,    L"Ctrl + I\t顯示檔案內容（簡介）", cfg.enableCtrlInfo, cfg.enableAll);
        AppendCheckItem(sub, IDM_TOGGLE_CTRL_DUP,     L"Ctrl + D\t製作副本（取代預設刪除）", cfg.enableCtrlDuplicate, cfg.enableAll);
        AppendCheckItem(sub, IDM_TOGGLE_CTRL_NAV,     L"Ctrl + [ / ]\t上一頁 / 下一頁", cfg.enableCtrlNavBackForward, cfg.enableAll);
        AppendMenuW(menu, MF_POPUP | (cfg.enableAll ? MF_ENABLED : MF_GRAYED),
                    reinterpret_cast<UINT_PTR>(sub), L"仿 Mac 快捷鍵設定");
    }

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendCheckItem(menu, IDM_TOGGLE_AUTOSTART, L"開機時自動啟動", IsAutoStartEnabled());
    AppendCheckItem(menu, IDM_TOGGLE_AUTO_UPDATE, L"啟動時自動檢查更新", cfg.autoCheckUpdate);
    AppendMenuW(menu, MF_STRING, IDM_SHOW_HELP, L"快捷鍵說明...");
    AppendMenuW(menu, MF_STRING, IDM_CHECK_UPDATE, L"檢查更新... (v" APP_VERSION_WSTR L")");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_UNINSTALL, L"徹底解除安裝 MacFinderKeys...");
    AppendMenuW(menu, MF_STRING, IDM_EXIT, L"結束 MacFinderKeys");

    POINT pt = {};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);

    DestroyMenu(menu);
}

void ShowHelpDialog(HWND parentHwnd) {
    const wchar_t* msg =
        L"MacFinderKeys v" APP_VERSION_WSTR L" — 在 Windows 檔案總管與桌面使用 macOS 風格操作\n\n"
        L"【檔案操作快捷鍵】（僅於檔案總管與桌面檔案清單生效，不影響文字輸入）\n"
        L"  • Space                  快速預覽檔案 / 資料夾（再按 Space 或 Esc 關閉）\n"
        L"  • Enter                  重新命名檔案（改名時按 Enter 正常確認）\n"
        L"  • Ctrl + ↓ 或 Ctrl + O   開啟選取的檔案或進入資料夾\n"
        L"  • Ctrl + ↑               回到上一層資料夾\n"
        L"  • Ctrl + Backspace       移至資源回收筒\n"
        L"  • Ctrl + I               顯示檔案內容（簡介）\n"
        L"  • Ctrl + D               製作副本（不再誤觸 Windows 刪除）\n"
        L"  • Ctrl + [  /  Ctrl + ]  上一頁 / 下一頁\n\n"
        L"【Quick Look 預覽支援】\n"
        L"  • 2D / 3D CAD（STL / STEP / STP / OBJ / DXF 支援互動旋轉、縮放、平移與線框切換）\n"
        L"  • Inventor 3D 實體（IPT / IAM 可透過本機 Inventor / Apprentice Server 互動旋轉，未安裝則顯示內嵌縮圖與 iProperties）\n"
        L"  • AutoCAD / SolidWorks（DWG / IDW / SLDPRT / SLDASM 內嵌縮圖與屬性）\n"
        L"  • 影片內嵌播放（MP4 / MOV / MKV / WMV / AVI / WebM 點擊畫面即可暫停或播放）\n"
        L"  • ZIP 壓縮檔內容清單（秒開檢視內部目錄結構、大小與壓縮率）\n"
        L"  • 圖片（PNG / JPG / GIF / BMP / WebP / ICO 等高畫質縮放）\n"
        L"  • 純文字與程式碼（自動偵測 UTF-8 / UTF-16 / ANSI）\n"
        L"  • PDF / Office 文件（透過 Windows 內建預覽處理程式）\n"
        L"  • 資料夾內容一覽、影音縮圖、音訊快速播放（MP3 / WAV）\n"
        L"  • 預覽視窗開啟時，切回檔案總管按方向鍵可即時切換預覽項目。\n\n"
        L"右鍵點擊右下角系統匣圖示可個別開關功能或設定開機自動啟動。";

    MessageBoxW(parentHwnd, msg, L"MacFinderKeys 快捷鍵說明", MB_OK | MB_ICONINFORMATION);
}
