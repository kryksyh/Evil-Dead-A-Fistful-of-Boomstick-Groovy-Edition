#include "host/profile.h"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <fstream>
#include <map>
#include <unistd.h>

namespace host {
Path profile_path(const wchar_t *directory) {
    // Avoid the process C locale when the home directory contains non-ASCII text.
    return Path(std::u32string(directory, directory + std::wcslen(directory)));
}

bool replace_file(const Path &path, const void *data, size_t size) {
    std::string tmp = path.string() + ".XXXXXX";
    int fd = mkstemp(tmp.data());
    if (fd < 0) return false;
    auto p = static_cast<const char *>(data);
    while (size) {
        ssize_t n = write(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        p += n;
        size -= n;
    }
    bool ok = !size && fsync(fd) == 0;
    if (close(fd) != 0) ok = false;
    if (ok) ok = rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) unlink(tmp.c_str());
    return ok;
}

namespace {
using Sections = std::map<std::wstring, std::map<std::wstring, std::wstring>>;
bool read_settings(const Path &path, Sections &out) {
    std::ifstream input(path);
    if (!input) return errno == ENOENT;
    std::wstring section;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            section.assign(line.begin()+1, line.end()-1);
            continue;
        }
        auto eq = line.find('=');
        if (section.empty() || eq == std::string::npos) return false;
        out[section][std::wstring(line.begin(), line.begin()+eq)] =
            std::wstring(line.begin()+eq+1, line.end());
    }
    return input.eof();
}
}

std::wstring setting(const Path &file, const std::wstring &section, const std::wstring &key) {
    Sections entries;
    if (!read_settings(file, entries)) return {};
    return entries[section][key];
}

bool write_setting(const Path &file, const std::wstring &section, const std::wstring &key,
                   const std::wstring &value) {
    Sections entries;
    if (!read_settings(file, entries)) return false;
    entries[section][key] = value;
    std::wstring text;
    for (auto &[name, contents] : entries) {
        text += L"[" + name + L"]\n";
        for (auto &[k, v] : contents) text += k + L"=" + v + L"\n";
    }
    std::string bytes(text.begin(), text.end());
    return replace_file(file, bytes.data(), bytes.size());
}
}
