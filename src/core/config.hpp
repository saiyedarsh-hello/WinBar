#pragma once

#include <string>

namespace dw {

// Tiny zero-dependency INI configuration store backed by Win32 private profile APIs.
// Stored at %APPDATA%\DeskWidgets\config.ini.
class ConfigStore {
public:
    bool initialize(const std::wstring& app_folder_name = L"DeskWidgets");

    const std::wstring& path() const { return path_; }

    int get_int(const std::wstring& section, const std::wstring& key, int default_value) const;
    void set_int(const std::wstring& section, const std::wstring& key, int value) const;

    bool get_bool(const std::wstring& section, const std::wstring& key, bool default_value) const;
    void set_bool(const std::wstring& section, const std::wstring& key, bool value) const;

    std::wstring get_string(
        const std::wstring& section,
        const std::wstring& key,
        const std::wstring& default_value) const;
    void set_string(
        const std::wstring& section,
        const std::wstring& key,
        const std::wstring& value) const;

    bool has_key(const std::wstring& section, const std::wstring& key) const;

private:
    std::wstring path_;
};

} // namespace dw
