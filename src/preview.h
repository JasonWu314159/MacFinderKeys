#pragma once

#include <windows.h>
#include <string>

void InitQuickLook();
void ShutdownQuickLook();

void ToggleQuickLookPreview(const std::wstring& filePath, HWND ownerExplorerHwnd);
void RefreshQuickLookIfVisible(const std::wstring& filePath, HWND ownerExplorerHwnd);
void CloseQuickLookPreview();
bool IsQuickLookVisible();
