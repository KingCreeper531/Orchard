#pragma once
#include <windows.h>
#include <shlobj.h>
#include <filesystem>
#include <fstream>
#include <string>

namespace orchard::core {

// Portable, machine-agnostic Orchard path resolver.
// Priority:
//   1. %ORCHARD_ROOT% environment variable (if set; %WSM_ROOT%, its name before the rename, too)
//   2. %LOCALAPPDATA%\Orchard\root.txt (user-selected storage folder in Orchard Manager;
//      %LOCALAPPDATA%\WSM\root.txt, written before the rename, too)
//   3. Directory containing the executable if it contains a `runtime` or `ui` sibling
//   4. %LOCALAPPDATA%\Orchard (universal default on any Windows 10/11 PC; %LOCALAPPDATA%\WSM
//      when only that one exists)
inline std::string resolve_orchard_root() {
    namespace fs = std::filesystem;

    // 1. Environment variable override
    char env_buf[MAX_PATH] = {};
    for (const char* name : {"ORCHARD_ROOT", "WSM_ROOT"}) {
        DWORD n = GetEnvironmentVariableA(name, env_buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH) return std::string(env_buf, n);
    }

    // 2. Persistent user-chosen storage path (%LOCALAPPDATA%\Orchard\root.txt)
    char local_app[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathA(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, local_app))) {
        for (const char* dir : {"Orchard", "WSM"}) {
            fs::path cfg = fs::path(local_app) / dir / "root.txt";
            std::error_code ec;
            if (!fs::exists(cfg, ec)) continue;
            std::ifstream f(cfg);
            std::string line;
            if (std::getline(f, line) && !line.empty()) {
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
                if (!line.empty()) return line;
            }
        }
    }

    // 3. Portable layout relative to exe (e.g. <root>\bin\orchardd.exe or <root>\build\native\bin\orchardd.exe)
    char exe_buf[MAX_PATH] = {};
    if (GetModuleFileNameA(nullptr, exe_buf, MAX_PATH) > 0) {
        fs::path p = fs::path(exe_buf).parent_path();
        for (int up = 0; up < 4; ++up) {
            if (fs::exists(p / "src" / "orchard-manager") || fs::exists(p / "ui")) {
                return p.string();
            }
            if (!p.has_parent_path() || p == p.parent_path()) break;
            p = p.parent_path();
        }
    }

    // 4. Universal fallback: %LOCALAPPDATA%\Orchard
    if (local_app[0] != '\0') {
        std::error_code ec;
        const fs::path now = fs::path(local_app) / "Orchard", before = fs::path(local_app) / "WSM";
        return (!fs::exists(now, ec) && fs::is_directory(before / "runtime", ec) ? before : now).string();
    }
    return "C:\\Orchard";
}

inline bool save_orchard_root(const std::string& new_root) {
    namespace fs = std::filesystem;
    char local_app[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathA(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, local_app))) return false;
    fs::path dir = fs::path(local_app) / "Orchard";
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::ofstream f(dir / "root.txt", std::ios::trunc);
    if (!f) return false;
    f << new_root << "\n";
    return true;
}

// Auto-tunes guest vCPUs & RAM dynamically for ANY host PC (8 GB / 16 GB / 32 GB / 64 GB+)
inline void compute_recommended_guest_resources(uint32_t& out_vcpus, uint32_t& out_ram_mb) {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    uint32_t threads = si.dwNumberOfProcessors;
    out_vcpus = (threads >= 12) ? 6 : (threads >= 8 ? 4 : (threads >= 4 ? 2 : 2));

    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    uint64_t total_mb = 8192;
    if (GlobalMemoryStatusEx(&ms)) {
        total_mb = ms.ullTotalPhys / (1024ULL * 1024ULL);
    }
    // Use ~33% of host RAM, clamped to [4096 MB, 12288 MB] so Windows never swap-thrashes
    uint64_t target = (total_mb / 3ULL / 1024ULL) * 1024ULL;
    if (target < 4096) target = 4096;
    if (target > 12288) target = 12288;
    out_ram_mb = static_cast<uint32_t>(target);
}

} // namespace orchard::core
