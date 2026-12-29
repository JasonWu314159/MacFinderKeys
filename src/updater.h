#pragma once

#include <windows.h>

// Starts an asynchronous GitHub Releases update check on a background thread
// so the WH_KEYBOARD_LL message loop is never blocked.
// When silentMode is true, errors and "already up to date" produce no popups.
void CheckForUpdatesAsync(HWND mainHwnd, bool silentMode = false);
