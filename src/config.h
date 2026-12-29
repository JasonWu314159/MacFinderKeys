#pragma once

#include <windows.h>
#include <string>

struct AppConfig {
    bool enableAll = true;
    bool enableQuickLook = true;
    bool enableEnterRename = true;
    bool enableCtrlOpen = true;
    bool enableCtrlUp = true;
    bool enableCtrlBackspaceDelete = true;
    bool enableCtrlInfo = true;
    bool enableCtrlDuplicate = true;
    bool enableCtrlNavBackForward = true;
    bool autoCheckUpdate = true;
};

AppConfig& GetConfig();
std::wstring GetConfigFilePath();
void LoadConfig();
void SaveConfig();

bool IsAutoStartEnabled();
bool SetAutoStartEnabled(bool enable);
