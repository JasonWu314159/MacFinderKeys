#pragma once

#include <windows.h>

bool AddTrayIcon(HWND hwnd);
void UpdateTrayTooltip(HWND hwnd);
void RemoveTrayIcon(HWND hwnd);
void ShowTrayBalloon(HWND hwnd, const wchar_t* title, const wchar_t* body);
void ShowTrayContextMenu(HWND hwnd);
void ShowHelpDialog(HWND parentHwnd);
