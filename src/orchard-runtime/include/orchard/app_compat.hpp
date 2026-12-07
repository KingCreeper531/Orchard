#pragma once
// Can a Mac app run in Orchard's runtime? (#62)
//
// The runtime is Intel (x86-64) macOS. Apps built only for Apple silicon can't run in it, and
// nothing in Orchard translates them (src/orchard-arm64 describes upstream projects that aren't wired
// in). Apps that ask for a newer macOS than the runtime's don't open either. These are the pure
// parsing and decision parts, unit-tested without a runtime.
#include <cstddef>
#include <filesystem>
#include <string>

namespace orchard::runtime {

enum class BinaryArch {
    Unknown,
    X86_64,
    Arm64,
    Universal,
};

// The runtime's macOS. Windows only knows the major version: "26" meets any 26.x requirement,
// so nothing is flagged that the runtime might run. Update together with the runtime's macOS.
inline constexpr const char* kRuntimeMacosVersion = "26";

// Mach-O thin (MH_MAGIC_64) and fat (FAT_MAGIC / FAT_MAGIC_64) headers, from the file's first
// bytes. Anything else (Java class files share 0xCAFEBABE, truncated files) is Unknown.
BinaryArch macho_arch_from_bytes(const unsigned char* data, size_t size);
BinaryArch macho_arch_of_file(const std::filesystem::path& file);

// Architecture names as `lipo -archs` or file(1) print them ("x86_64 arm64", "arm64e").
BinaryArch arch_from_names(const std::string& names);

// A top-level string value of an Info.plist, XML or binary (bplist00). Empty when missing.
std::string plist_string(const std::string& plist, const std::string& key);

// True when `have` is older than `need`, comparing only the components `have` names ("26" vs
// "26.1" is not older; "26.0" vs "26.1" is). Unparseable versions are never older.
bool macos_older_than(const std::string& have, const std::string& need);

enum class AppVerdict {
    Ok,                 // runs, or Orchard can't tell (unknown architecture, no version)
    NeedsAppleSilicon,  // arm64-only
    NeedsNewerMacos,    // LSMinimumSystemVersion is newer than the runtime's macOS
};

AppVerdict app_verdict(BinaryArch arch, const std::string& min_macos,
                       const std::string& runtime_macos = kRuntimeMacosVersion);
// "" / "arm64" / "needs-macos": the same words orchard-app-check.sh uses.
const char* verdict_code(AppVerdict v);
// One sentence for the user; empty for Ok.
std::string verdict_message(AppVerdict v, const std::string& app_name, const std::string& min_macos,
                            const std::string& runtime_macos = kRuntimeMacosVersion);

} // namespace orchard::runtime
