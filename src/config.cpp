#include "config.h"
#include <shlobj.h>

namespace {
AppConfig g_config;
constexpr const wchar_t* kRunRegKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunValueName = L"MacFinderKeys";
constexpr const wchar_t* kIniSection = L"Settings";
}

AppConfig& GetConfig() {
    return g_config;
}

std::wstring GetConfigFilePath() {
    wchar_t appData[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, appData))) {
        std::wstring dir = std::wstring(appData) + L"\\MacFinderKeys";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\config.ini";
    }
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring path(exePath);
    size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        path = path.substr(0, slash);
    }
    return path + L"\\MacFinderKeys.ini";
}

static bool ReadBool(const std::wstring& file, const wchar_t* key, bool defVal) {
    return GetPrivateProfileIntW(kIniSection, key, defVal ? 1 : 0, file.c_str()) != 0;
}

static void WriteBool(const std::wstring& file, const wchar_t* key, bool val) {
    WritePrivateProfileStringW(kIniSection, key, val ? L"1" : L"0", file.c_str());
}

void LoadConfig() {
    std::wstring file = GetConfigFilePath();
    g_config.enableAll = ReadBool(file, L"EnableAll", true);
    g_config.enableQuickLook = ReadBool(file, L"EnableQuickLook", true);
    g_config.enableEnterRename = ReadBool(file, L"EnableEnterRename", true);
    g_config.enableCtrlOpen = ReadBool(file, L"EnableCtrlOpen", true);
    g_config.enableCtrlUp = ReadBool(file, L"EnableCtrlUp", true);
    g_config.enableCtrlBackspaceDelete = ReadBool(file, L"EnableCtrlBackspaceDelete", true);
    g_config.enableCtrlInfo = ReadBool(file, L"EnableCtrlInfo", true);
    g_config.enableCtrlDuplicate = ReadBool(file, L"EnableCtrlDuplicate", true);
    g_config.enableCtrlNavBackForward = ReadBool(file, L"EnableCtrlNavBackForward", true);
    g_config.autoCheckUpdate = ReadBool(file, L"AutoCheckUpdate", true);
}

void SaveConfig() {
    std::wstring file = GetConfigFilePath();
    WriteBool(file, L"EnableAll", g_config.enableAll);
    WriteBool(file, L"EnableQuickLook", g_config.enableQuickLook);
    WriteBool(file, L"EnableEnterRename", g_config.enableEnterRename);
    WriteBool(file, L"EnableCtrlOpen", g_config.enableCtrlOpen);
    WriteBool(file, L"EnableCtrlUp", g_config.enableCtrlUp);
    WriteBool(file, L"EnableCtrlBackspaceDelete", g_config.enableCtrlBackspaceDelete);
    WriteBool(file, L"EnableCtrlInfo", g_config.enableCtrlInfo);
    WriteBool(file, L"EnableCtrlDuplicate", g_config.enableCtrlDuplicate);
    WriteBool(file, L"EnableCtrlNavBackForward", g_config.enableCtrlNavBackForward);
    WriteBool(file, L"AutoCheckUpdate", g_config.autoCheckUpdate);
}

bool IsAutoStartEnabled() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    bool exists = (RegQueryValueExW(hKey, kRunValueName, nullptr, &type, nullptr, &size) == ERROR_SUCCESS &&
                   type == REG_SZ && size > sizeof(wchar_t));
    RegCloseKey(hKey);
    return exists;
}

bool SetAutoStartEnabled(bool enable) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegKey, 0, KEY_WRITE, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    LSTATUS st = ERROR_SUCCESS;
    if (enable) {
        wchar_t exePath[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exePath) + L"\"";
        st = RegSetValueExW(hKey, kRunValueName, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(cmd.c_str()),
                            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        st = RegDeleteValueW(hKey, kRunValueName);
        if (st == ERROR_FILE_NOT_FOUND) st = ERROR_SUCCESS;
    }
    RegCloseKey(hKey);
    return st == ERROR_SUCCESS;
}
