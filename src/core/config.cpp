#include "core/config.hpp"

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <shlobj.h>

#include <array>

namespace dw {

bool ConfigStore::initialize(const std::wstring& app_folder_name) {
    PWSTR appdata = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appdata)) || !appdata) {
        return false;
    }

    std::wstring dir = std::wstring(appdata) + L"\\" + app_folder_name;
    CoTaskMemFree(appdata);

    CreateDirectoryW(dir.c_str(), nullptr);
    path_ = dir + L"\\config.ini";
    return true;
}

int ConfigStore::get_int(const std::wstring& section, const std::wstring& key, int default_value) const {
    if (path_.empty()) return default_value;
    return static_cast<int>(GetPrivateProfileIntW(section.c_str(), key.c_str(), default_value, path_.c_str()));
}

void ConfigStore::set_int(const std::wstring& section, const std::wstring& key, int value) const {
    if (path_.empty()) return;
    const std::wstring text = std::to_wstring(value);
    WritePrivateProfileStringW(section.c_str(), key.c_str(), text.c_str(), path_.c_str());
}

bool ConfigStore::get_bool(const std::wstring& section, const std::wstring& key, bool default_value) const {
    return get_int(section, key, default_value ? 1 : 0) != 0;
}

void ConfigStore::set_bool(const std::wstring& section, const std::wstring& key, bool value) const {
    set_int(section, key, value ? 1 : 0);
}

std::wstring ConfigStore::get_string(
    const std::wstring& section,
    const std::wstring& key,
    const std::wstring& default_value) const {
    if (path_.empty()) return default_value;
    std::array<wchar_t, 512> buf{};
    GetPrivateProfileStringW(
        section.c_str(),
        key.c_str(),
        default_value.c_str(),
        buf.data(),
        static_cast<DWORD>(buf.size()),
        path_.c_str());
    return std::wstring(buf.data());
}

void ConfigStore::set_string(
    const std::wstring& section,
    const std::wstring& key,
    const std::wstring& value) const {
    if (path_.empty()) return;
    WritePrivateProfileStringW(section.c_str(), key.c_str(), value.c_str(), path_.c_str());
}

bool ConfigStore::has_key(const std::wstring& section, const std::wstring& key) const {
    if (path_.empty()) return false;
    const wchar_t* sentinel = L"__DW_MISSING__";
    std::array<wchar_t, 64> buf{};
    GetPrivateProfileStringW(
        section.c_str(),
        key.c_str(),
        sentinel,
        buf.data(),
        static_cast<DWORD>(buf.size()),
        path_.c_str());
    return std::wstring(buf.data()) != sentinel;
}

} // namespace dw
