#pragma once

#include <windows.h>

enum class HookAction : WPARAM {
    None = 0,
    QuickLookToggle = 1,
    QuickLookClose = 2,
    EnterRename = 3,
    CtrlOpen = 4,
    CtrlUp = 5,
    CtrlDelete = 6,
    CtrlGetInfo = 7,
    CtrlDuplicate = 8,
    CtrlBack = 9,
    CtrlForward = 10,
};

bool InstallKeyboardHook(HWND targetMainHwnd);
void UninstallKeyboardHook();

// Called on the main message-loop thread to execute a posted HookAction safely.
void ExecuteHookAction(HookAction action);

// Inform the hook about the Quick Look preview window handle so Space/Esc closes it
// even when an out-of-process shell preview handler (e.g. PDF) holds focus inside it.
void SetPreviewWindowForHook(HWND previewHwnd);
