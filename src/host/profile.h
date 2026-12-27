#pragma once
#include <filesystem>
#include <string>

namespace host {
using Path = std::filesystem::path;
Path profile_path(const wchar_t *directory);
bool replace_file(const Path &path, const void *data, size_t size);

// Achievement flags and survival scores use ASCII sections, keys and values.
std::wstring setting(const Path &file, const std::wstring &section, const std::wstring &key);
bool write_setting(const Path &file, const std::wstring &section, const std::wstring &key,
                   const std::wstring &value);
}
