#pragma once
// What setup checks on this PC before it downloads anything (about 20 GB), shown together on the
// wizard's review page. Only "fail" blocks Install; the rest is advice.
#include <cstdint>
#include <string>
#include <vector>

namespace orchard::runtime {

struct SetupCheck { std::string id, level, title, detail; };   // level: "ok", "info", "warn", "fail"

// README: 6 GB minimum, 16 GB for the iOS Simulator. installed_bytes is the memory fitted in the
// PC (GetPhysicallyInstalledSystemMemory), not the slightly smaller total Windows reports, which
// would put a 6 GB PC below 6.
inline SetupCheck memory_check(uint64_t installed_bytes) {
    const uint64_t gb = (installed_bytes + (1ull << 29)) >> 30;
    const std::string size = std::to_string(gb) + " GB";
    if (installed_bytes == 0) return {"memory", "info", "Memory", "Orchard couldn't read how much memory this PC has. It needs at least 6 GB."};
    if (gb < 6)
        return {"memory", "warn", "Memory", "This PC has " + size + " of memory, below Orchard's minimum of 6 GB. macOS may not "
                "start, or run very slowly. Close other programs during setup."};
    if (gb < 16)
        return {"memory", "info", "Memory", size + ": enough for Mac apps. The iOS Simulator needs a PC with at least 16 GB."};
    return {"memory", "ok", "Memory", size};
}

// vendor: CPUID's vendor string. Orchard's AMD path is new and has been tested on few AMD PCs.
inline SetupCheck processor_check(const std::string& vendor, const std::string& name, bool emulated) {
    const std::string shown = name.empty() ? vendor : name;
    if (emulated) return {"processor", "ok", "Processor", shown + " (macOS runs emulated)"};
    if (vendor == "AuthenticAMD" || vendor == "HygonGenuine")
        return {"processor", "warn", "Processor", shown + ": Orchard's support for AMD processors is new and has been tested on "
                "few AMD PCs. If setup or macOS misbehaves, save a diagnostic report and include it when you report the problem."};
    if (vendor == "GenuineIntel") return {"processor", "ok", "Processor", shown};
    return {"processor", "info", "Processor", shown + ": Orchard hasn't been tested on this processor."};
}

// file_system: as GetVolumeInformation names it ("NTFS", "exFAT", "FAT32"...).
inline std::vector<SetupCheck> drive_checks(const std::string& drive, const std::string& file_system, bool removable) {
    std::vector<SetupCheck> out;
    const std::string where = drive.empty() ? std::string("This drive") : drive;
    if (file_system.rfind("FAT", 0) == 0)
        out.push_back({"file_system", "fail", "File system", where + " uses " + file_system + ", which can't hold files larger "
                       "than 4 GB; the macOS disk is far larger. Choose a storage location on an NTFS drive."});
    else if (file_system == "exFAT")
        out.push_back({"file_system", "warn", "File system", where + " uses exFAT, which keeps no journal: if the drive is "
                       "unplugged or the PC loses power while macOS runs, the macOS disk can be damaged. NTFS is safer."});
    else if (!file_system.empty())
        out.push_back({"file_system", "ok", "File system", file_system});
    if (removable)
        out.push_back({"removable", "warn", "Removable drive", where + " is a removable drive. macOS lives on it: keep it "
                       "connected whenever Orchard runs. If it's missing, Orchard asks you to reconnect it."});
    return out;
}

} // namespace orchard::runtime
