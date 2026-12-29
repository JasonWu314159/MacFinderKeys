#pragma once

#include <windows.h>
#include <cstdint>
#include <string>
#include "cad_parser.h"

struct InventorLoadResult {
    uint64_t requestId = 0;
    std::wstring filePath;
    bool ok = false;
    bool inventorAvailable = false;
    bool usedActiveInventor = false;
    size_t partCount = 0;
    CadModel model;
};

void InitInventorLoader();
void ShutdownInventorLoader();
uint64_t RequestInventor3DLoadAsync(const std::wstring& filePath, HWND notifyPreviewHwnd);
void CancelPendingInventorLoads();
