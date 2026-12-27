#include "host/profile.h"
#include <windows.h>

namespace host {
Path profile_path(const wchar_t *directory) { return directory; }

bool replace_file(const Path &path, const void *data, size_t size) {
    const auto tmp = path.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD actual = 0;
    bool ok = WriteFile(file, data, static_cast<DWORD>(size), &actual, nullptr)
              && actual == size && FlushFileBuffers(file);
    CloseHandle(file);
    if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

std::wstring setting(const Path &file, const std::wstring &section, const std::wstring &key) {
    wchar_t value[128];
    GetPrivateProfileStringW(section.c_str(), key.c_str(), L"", value, 128, file.c_str());
    return value;
}

bool write_setting(const Path &file, const std::wstring &section, const std::wstring &key,
                   const std::wstring &value) {
    return WritePrivateProfileStringW(section.c_str(), key.c_str(), value.c_str(), file.c_str()) != 0;
}
}
