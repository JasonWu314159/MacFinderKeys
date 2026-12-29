#include "hook.h"
#include "config.h"
#include "explorer.h"
#include "preview.h"
#include "resource.h"

#include <atomic>
#include <vector>

namespace {

constexpr ULONG_PTR kInjectedTag = 0x4D41434B; // "MACK"
constexpr ULONGLONG kTypingCooldownMs = 450;

HHOOK g_keyboardHook = nullptr;
HWND g_mainHwnd = nullptr;
std::atomic<HWND> g_previewHwnd{nullptr};

// Track true physical modifier states (ignoring our own synthetic inputs)
std::atomic<bool> g_lctrlDown{false};
std::atomic<bool> g_rctrlDown{false};
std::atomic<bool> g_lshiftDown{false};
std::atomic<bool> g_rshiftDown{false};
std::atomic<bool> g_laltDown{false};
std::atomic<bool> g_raltDown{false};
std::atomic<bool> g_lwinDown{false};
std::atomic<bool> g_rwinDown{false};

bool g_swallowedKey[256] = {};
ULONGLONG g_lastTypingTick = 0;

INPUT MakeKeyInput(WORD vk, bool keyUp, bool extended = false) {
    INPUT in = {};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    in.ki.dwFlags = (keyUp ? KEYEVENTF_KEYUP : 0) | (extended ? KEYEVENTF_EXTENDEDKEY : 0);
    in.ki.dwExtraInfo = kInjectedTag;
    return in;
}

bool IsExtendedKey(WORD vk) {
    switch (vk) {
        case VK_UP:
        case VK_DOWN:
        case VK_LEFT:
        case VK_RIGHT:
        case VK_INSERT:
        case VK_DELETE:
        case VK_HOME:
        case VK_END:
        case VK_PRIOR:
        case VK_NEXT:
        case VK_RCONTROL:
        case VK_RMENU:
            return true;
        default:
            return false;
    }
}

void SendSingleKey(WORD vk) {
    bool ext = IsExtendedKey(vk);
    INPUT inputs[2] = {
        MakeKeyInput(vk, false, ext),
        MakeKeyInput(vk, true, ext)
    };
    SendInput(2, inputs, sizeof(INPUT));
}

// Sends either a single key or an Alt+<key> combo while temporarily releasing physical Ctrl
// so Explorer sees the clean target shortcut instead of Ctrl+target.
void SendShortcutReleasingCtrl(WORD modVk, WORD targetVk) {
    std::vector<INPUT> seq;
    seq.reserve(10);

    bool hadLCtrl = (GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0;
    bool hadRCtrl = (GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0;

    if (hadLCtrl) seq.push_back(MakeKeyInput(VK_LCONTROL, true, false));
    if (hadRCtrl) seq.push_back(MakeKeyInput(VK_RCONTROL, true, true));

    if (modVk != 0) {
        seq.push_back(MakeKeyInput(modVk, false, IsExtendedKey(modVk)));
    }
    seq.push_back(MakeKeyInput(targetVk, false, IsExtendedKey(targetVk)));
    seq.push_back(MakeKeyInput(targetVk, true, IsExtendedKey(targetVk)));
    if (modVk != 0) {
        seq.push_back(MakeKeyInput(modVk, true, IsExtendedKey(modVk)));
    }

    // Send Ctrl release + target shortcut first so Explorer observes Ctrl cleanly up
    SendInput(static_cast<UINT>(seq.size()), seq.data(), sizeof(INPUT));

    if (hadLCtrl || hadRCtrl) {
        Sleep(12);
        std::vector<INPUT> restore;
        restore.reserve(2);
        if (hadLCtrl && g_lctrlDown.load()) restore.push_back(MakeKeyInput(VK_LCONTROL, false, false));
        if (hadRCtrl && g_rctrlDown.load()) restore.push_back(MakeKeyInput(VK_RCONTROL, false, true));
        if (!restore.empty()) {
            SendInput(static_cast<UINT>(restore.size()), restore.data(), sizeof(INPUT));
        }
    }
}

void UpdateModifierState(DWORD vk, bool isDown) {
    switch (vk) {
        case VK_LCONTROL: g_lctrlDown.store(isDown); break;
        case VK_RCONTROL: g_rctrlDown.store(isDown); break;
        case VK_LSHIFT:   g_lshiftDown.store(isDown); break;
        case VK_RSHIFT:   g_rshiftDown.store(isDown); break;
        case VK_LMENU:    g_laltDown.store(isDown); break;
        case VK_RMENU:    g_raltDown.store(isDown); break;
        case VK_LWIN:     g_lwinDown.store(isDown); break;
        case VK_RWIN:     g_rwinDown.store(isDown); break;
        default: break;
    }
}

bool IsModifierDown(bool trackedL, bool trackedR, int vkL, int vkR) {
    // Combine tracked state with GetAsyncKeyState fallback in case a modifier was held before hook install
    return trackedL || trackedR ||
           ((GetAsyncKeyState(vkL) & 0x8000) != 0) ||
           ((GetAsyncKeyState(vkR) & 0x8000) != 0);
}

LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode != HC_ACTION || !lParam) {
        return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
    }

    const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);

    // Always ignore our own synthesized input to avoid infinite loops
    if (kb->dwExtraInfo == kInjectedTag) {
        return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
    }

    const bool isDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
    const bool isUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
    const DWORD vk = kb->vkCode;

    if (isDown || isUp) {
        UpdateModifierState(vk, isDown);
    }

    if (vk < 256 && isUp && g_swallowedKey[vk]) {
        g_swallowedKey[vk] = false;
        return 1;
    }

    const AppConfig& cfg = GetConfig();
    if (!cfg.enableAll || !isDown) {
        return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
    }

    const bool ctrl  = IsModifierDown(g_lctrlDown.load(),  g_rctrlDown.load(),  VK_LCONTROL, VK_RCONTROL);
    const bool shift = IsModifierDown(g_lshiftDown.load(), g_rshiftDown.load(), VK_LSHIFT,   VK_RSHIFT);
    const bool alt   = IsModifierDown(g_laltDown.load(),   g_raltDown.load(),   VK_LMENU,    VK_RMENU);
    const bool win   = IsModifierDown(g_lwinDown.load(),   g_rwinDown.load(),   VK_LWIN,     VK_RWIN);

    // 1. If our Quick Look preview window is the foreground window (including out-of-proc PDF handlers):
    HWND previewHwnd = g_previewHwnd.load();
    if (previewHwnd && IsWindowVisible(previewHwnd)) {
        HWND fg = GetForegroundWindow();
        if (fg == previewHwnd || IsChild(previewHwnd, fg)) {
            if (!ctrl && !shift && !alt && !win && (vk == VK_SPACE || vk == VK_ESCAPE)) {
                if (vk < 256) {
                    if (g_swallowedKey[vk]) return 1; // ignore key-repeat
                    g_swallowedKey[vk] = true;
                }
                PostMessageW(g_mainHwnd, WM_APP_ACTION, static_cast<WPARAM>(HookAction::QuickLookClose), 0);
                return 1;
            }
            // Allow Ctrl+O inside preview window to open with default app
            if (ctrl && !shift && !alt && !win && vk == 'O') {
                if (g_swallowedKey[vk]) return 1;
                g_swallowedKey[vk] = true;
                PostMessageW(previewHwnd, WM_COMMAND, IDC_PREVIEW_OPEN_BTN, 0);
                return 1;
            }
            return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
        }
    }

    // 2. Check if we are in Windows File Explorer or Desktop file list (fast, non-blocking)
    ExplorerContext ctx;
    if (!DetectExplorerFileList(ctx)) {
        return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
    }

    // Track unmodified alphanumeric typing so typing a filename containing spaces
    // (Explorer's type-to-select) won't accidentally trigger Quick Look on Space.
    if (!ctrl && !alt && !win && ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))) {
        g_lastTypingTick = GetTickCount64();
        return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
    }

    // If Quick Look is currently open while the user navigates Explorer with arrow keys,
    // notify main thread to refresh the preview to match the newly selected item.
    if (previewHwnd && IsWindowVisible(previewHwnd) && !ctrl && !alt && !win &&
        (vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT || vk == VK_HOME || vk == VK_END)) {
        PostMessageW(g_mainHwnd, WM_APP_EXPLORER_NAV, 0, 0);
        return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
    }

    HookAction action = HookAction::None;
    bool allowRepeat = false;

    if (!ctrl && !shift && !alt && !win) {
        if (vk == VK_SPACE && cfg.enableQuickLook) {
            if (GetTickCount64() - g_lastTypingTick >= kTypingCooldownMs) {
                action = HookAction::QuickLookToggle;
            }
        } else if (vk == VK_RETURN && cfg.enableEnterRename) {
            action = HookAction::EnterRename;
        }
    } else if (ctrl && !shift && !alt && !win) {
        if ((vk == VK_DOWN || vk == 'O') && cfg.enableCtrlOpen) {
            action = HookAction::CtrlOpen;
        } else if (vk == VK_UP && cfg.enableCtrlUp) {
            action = HookAction::CtrlUp;
            allowRepeat = true;
        } else if (vk == VK_BACK && cfg.enableCtrlBackspaceDelete) {
            action = HookAction::CtrlDelete;
        } else if (vk == 'I' && cfg.enableCtrlInfo) {
            action = HookAction::CtrlGetInfo;
        } else if (vk == 'D' && cfg.enableCtrlDuplicate) {
            action = HookAction::CtrlDuplicate;
        } else if (vk == VK_OEM_4 && cfg.enableCtrlNavBackForward) { // '['
            action = HookAction::CtrlBack;
            allowRepeat = true;
        } else if (vk == VK_OEM_6 && cfg.enableCtrlNavBackForward) { // ']'
            action = HookAction::CtrlForward;
            allowRepeat = true;
        }
    }

    if (action != HookAction::None) {
        if (vk < 256) {
            if (g_swallowedKey[vk] && !allowRepeat) {
                return 1; // swallow key-repeat for single-shot actions
            }
            g_swallowedKey[vk] = true;
        }
        PostMessageW(g_mainHwnd, WM_APP_ACTION, static_cast<WPARAM>(action), 0);
        return 1;
    }

    return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
}

} // namespace

bool InstallKeyboardHook(HWND targetMainHwnd) {
    g_mainHwnd = targetMainHwnd;
    if (g_keyboardHook) return true;
    g_keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, GetModuleHandleW(nullptr), 0);
    return g_keyboardHook != nullptr;
}

void UninstallKeyboardHook() {
    if (g_keyboardHook) {
        UnhookWindowsHookEx(g_keyboardHook);
        g_keyboardHook = nullptr;
    }
}

void SetPreviewWindowForHook(HWND previewHwnd) {
    g_previewHwnd.store(previewHwnd);
}

void ExecuteHookAction(HookAction action) {
    switch (action) {
        case HookAction::QuickLookToggle: {
            ExplorerContext ctx;
            if (!DetectExplorerFileList(ctx)) return;
            auto paths = GetSelectedExplorerPaths(ctx);
            if (paths.empty()) return;
            ToggleQuickLookPreview(paths[0], ctx.fgHwnd);
            break;
        }
        case HookAction::QuickLookClose: {
            CloseQuickLookPreview();
            break;
        }
        case HookAction::EnterRename: {
            SendSingleKey(VK_F2);
            break;
        }
        case HookAction::CtrlOpen: {
            SendShortcutReleasingCtrl(0, VK_RETURN);
            break;
        }
        case HookAction::CtrlUp: {
            SendShortcutReleasingCtrl(VK_LMENU, VK_UP);
            break;
        }
        case HookAction::CtrlDelete: {
            ExplorerContext ctx;
            if (DetectExplorerFileList(ctx)) {
                auto paths = GetSelectedExplorerPaths(ctx);
                if (!paths.empty() && RecycleExplorerFiles(paths, ctx.fgHwnd)) {
                    break;
                }
            }
            // Fallback for virtual shell folders (e.g. inside ZIP/MTP) where filesystem paths aren't exposed
            SendShortcutReleasingCtrl(0, VK_DELETE);
            break;
        }
        case HookAction::CtrlGetInfo: {
            SendShortcutReleasingCtrl(VK_LMENU, VK_RETURN);
            break;
        }
        case HookAction::CtrlDuplicate: {
            ExplorerContext ctx;
            if (DetectExplorerFileList(ctx)) {
                auto paths = GetSelectedExplorerPaths(ctx);
                if (!paths.empty()) {
                    DuplicateExplorerFiles(paths, ctx.fgHwnd);
                }
            }
            break;
        }
        case HookAction::CtrlBack: {
            SendShortcutReleasingCtrl(VK_LMENU, VK_LEFT);
            break;
        }
        case HookAction::CtrlForward: {
            SendShortcutReleasingCtrl(VK_LMENU, VK_RIGHT);
            break;
        }
        case HookAction::None:
        default:
            break;
    }
}
