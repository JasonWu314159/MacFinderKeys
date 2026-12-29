#pragma once

#include <windows.h>
#include <string>
#include <vector>

struct ExplorerContext {
    bool isExplorerFileList = false;
    bool isDesktop = false;
    HWND fgHwnd = nullptr;
    HWND focusHwnd = nullptr;
    HWND defViewHwnd = nullptr;
    HWND tabHwnd = nullptr;
};

// Lightweight, non-blocking check safe to run inside WH_KEYBOARD_LL.
bool DetectExplorerFileList(ExplorerContext& ctx);

// COM query (must run on STA thread, NEVER inside WH_KEYBOARD_LL) to get selected files/folders.
// Supports Windows 10, Windows 11 multi-tab File Explorer, and Windows Desktop.
std::vector<std::wstring> GetSelectedExplorerPaths(const ExplorerContext& ctx);

// Moves selected files/folders to the Recycle Bin using IFileOperation with
// FOFX_ADDUNDORECORD | FOFX_RECYCLEONDELETE so Explorer Ctrl+Z reliably undoes the delete.
bool RecycleExplorerFiles(const std::vector<std::wstring>& paths, HWND ownerHwnd);

// Duplicate selected files/folders in-place without clobbering the clipboard.
bool DuplicateExplorerFiles(const std::vector<std::wstring>& paths, HWND ownerHwnd);
