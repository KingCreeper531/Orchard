#pragma once
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace orchard::runtime {
inline bool write_diagnostic_report(const std::vector<std::filesystem::path>& directories,
                                    const std::string& filename, const std::string& text,
                                    std::string& output_path) {
    for (const auto& dir : directories) {
        if (dir.empty()) continue;
        const auto file = dir / filename;
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        if (!out) continue;
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out) continue;
        const auto utf8 = file.u8string();
        output_path.assign(reinterpret_cast<const char*>(utf8.data()), utf8.size());
        return true;
    }
    return false;
}
}
