#pragma once

#include <windows.h>

// Starts an asynchronous GitHub Releases update check on a background thread
// so the WH_KEYBOARD_LL message loop is never blocked.
void CheckForUpdatesAsync(HWND mainHwnd);
