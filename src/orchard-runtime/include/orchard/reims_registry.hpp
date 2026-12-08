#pragma once
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace orchard::runtime {
// The registry (vms.toml) keeps each VM's folder as an absolute path. After the installation
// moved (Programs\WSM to Programs\Orchard) it names a folder that is gone: an entry whose folder
// is missing, for a VM that is under `root` now, is pointed there. Returns how many changed;
// the file is replaced whole, or not at all.
inline int heal_reims_registry(const std::filesystem::path& registry_dir, const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    const fs::path file = registry_dir / "vms.toml";
    std::string text;
    {
        std::ifstream in(file, std::ios::binary);
        if (!in) return 0;
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::vector<std::string> lines;   // each with its own line ending
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        end = end == std::string::npos ? text.size() : end + 1;
        lines.push_back(text.substr(at, end - at));
        at = end;
    }
    auto value_of = [](const std::string& line, const char* key, std::string& value) {
        size_t i = line.find_first_not_of(" \t");
        const std::string k(key);
        if (i == std::string::npos || line.compare(i, k.size(), k) != 0) return false;
        i = line.find_first_not_of(" \t", i + k.size());
        if (i == std::string::npos || line[i] != '=') return false;
        i = line.find_first_not_of(" \t", i + 1);
        if (i == std::string::npos || (line[i] != '\'' && line[i] != '"')) return false;
        const char q = line[i];
        const size_t close = line.find(q, i + 1);
        if (close == std::string::npos) return false;
        value = line.substr(i + 1, close - i - 1);
        if (q == '"') {   // a basic string: only \\ and \" matter in a path
            std::string raw;
            for (size_t j = 0; j < value.size(); ++j) raw += value[j] == '\\' && j + 1 < value.size() ? value[++j] : value[j];
            value = raw;
        }
        return true;
    };
    int changed = 0;
    std::string name;
    size_t dir_line = std::string::npos;
    std::string dir;
    auto finish_block = [&]() {
        if (!name.empty() && dir_line != std::string::npos && name.find_first_of("\\/:") == std::string::npos) {
            std::error_code ec;
            const fs::path now = root / "runtime" / "reims-ctl" / "vms" / name;
            if (!fs::exists(fs::u8path(dir), ec) && !ec && fs::exists(now / "vm.toml", ec) && !ec) {
                const std::wstring wide = now.lexically_normal().wstring();
                std::string path(WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr), '\0');
                WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), path.data(), static_cast<int>(path.size()), nullptr, nullptr);
                if (!path.empty() && path.find_first_of("'\r\n") == std::string::npos) {
                    const std::string& old = lines[dir_line];
                    const size_t indent = old.find_first_not_of(" \t");
                    const size_t eol = old.find_first_of("\r\n");
                    lines[dir_line] = old.substr(0, indent) + "dir = '" + path + "'" +
                                      (eol == std::string::npos ? std::string() : old.substr(eol));
                    ++changed;
                }
            }
        }
        name.clear(); dir.clear(); dir_line = std::string::npos;
    };
    for (size_t i = 0; i < lines.size(); ++i) {
        const size_t s = lines[i].find_first_not_of(" \t");
        if (s != std::string::npos && lines[i].compare(s, 1, "[") == 0) { finish_block(); continue; }
        std::string v;
        if (value_of(lines[i], "name", v)) name = v;
        else if (value_of(lines[i], "dir", v)) { dir = v; dir_line = i; }
    }
    finish_block();
    if (!changed) return 0;
    const fs::path temp = registry_dir / ("vms.toml." + std::to_string(GetCurrentProcessId()) + ".tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        for (const auto& l : lines) out << l;
        out.close();
        if (out.fail()) { std::error_code ec; fs::remove(temp, ec); return 0; }
    }
    if (!MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code ec; fs::remove(temp, ec); return 0;
    }
    return changed;
}

// Marks Orchard keeps in a VM's folder, under their names from before the rename.
inline void rename_wsm_vm_markers(const std::filesystem::path& vm_dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    for (const fs::path& dir : {vm_dir, vm_dir / "pre-update"})   // pre-update: the restore point's copies
        for (const char* mark : {"profile", "installing", "welcome-restart"}) {
            const fs::path from = dir / (std::string("wsm-") + mark), to = dir / (std::string("orchard-") + mark);
            if (fs::exists(from, ec) && !fs::exists(to, ec)) fs::rename(from, to, ec);
        }
}

// Legacy installations use reims-ctl's shared registry. New installations get a registry
// under their own root, persisted by the directory so it survives the VM being created.
inline bool should_isolate_reims_registry(const std::filesystem::path& root) {
    std::error_code ec;
    const auto registry = root / "runtime" / "config" / "reims-ctl";
    if (std::filesystem::is_directory(registry, ec)) return true;
    // A runtime behind a storage junction to a missing drive is unknown, not absent (#148):
    // isolating now would hide it from its legacy registry once the drive is back.
    const auto vms = root / "runtime" / "reims-ctl" / "vms";
    const auto link = std::filesystem::symlink_status(vms, ec);
    if (!ec && std::filesystem::exists(link) && !std::filesystem::is_directory(link) &&
        !std::filesystem::is_directory(vms, ec)) return false;
    ec.clear();
    return !std::filesystem::exists(root / "runtime" / "reims-ctl" / "vms" / "wsm-default" / "vm.toml", ec) && !ec;
}
}
