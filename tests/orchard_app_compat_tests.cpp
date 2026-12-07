// Can a Mac app run in Orchard's Intel macOS? (#62) Mach-O and Info.plist parsing, the decision,
// the library's record of it and the pre-install check of an .app folder on Windows.
#include "orchard/app_compat.hpp"
#include "orchard/app_installer.hpp"
#include "orchard/app_registry.hpp"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#define ORCHARD_CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace orchard::runtime;

namespace {

void put_le(std::vector<unsigned char>& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(static_cast<unsigned char>(v >> (8 * i))); }
void put_be(std::vector<unsigned char>& b, uint32_t v) { for (int i = 3; i >= 0; --i) b.push_back(static_cast<unsigned char>(v >> (8 * i))); }

std::vector<unsigned char> thin(uint32_t cpu) {
    std::vector<unsigned char> b;
    put_le(b, 0xFEEDFACFu); put_le(b, cpu); put_le(b, 0); put_le(b, 2);
    return b;
}

// Fat header with one entry per cpu type; entry = 20 (FAT_MAGIC) or 32 (FAT_MAGIC_64) bytes.
std::vector<unsigned char> fat(const std::vector<uint32_t>& cpus, bool wide = false) {
    std::vector<unsigned char> b;
    put_be(b, wide ? 0xCAFEBABFu : 0xCAFEBABEu);
    put_be(b, static_cast<uint32_t>(cpus.size()));
    for (uint32_t c : cpus) {
        put_be(b, c);
        for (size_t i = 4; i < (wide ? 32u : 20u); i += 4) put_be(b, 0);
    }
    return b;
}

BinaryArch arch_of(const std::vector<unsigned char>& b) { return macho_arch_from_bytes(b.data(), b.size()); }

// Minimal bplist00 writer: a top dict of string keys to ASCII or UTF-16 string values.
struct Obj { bool utf16; std::string ascii; std::u16string wide; };
void put_len(std::string& o, unsigned char kind, size_t n) {
    if (n < 15) { o += static_cast<char>(kind | n); return; }
    o += static_cast<char>(kind | 0x0F);
    o += static_cast<char>(0x10);            // 1-byte int follows
    o += static_cast<char>(n);
}
std::string bplist(const std::vector<std::pair<std::string, Obj>>& entries) {
    std::string o = "bplist00";
    std::vector<size_t> offsets;
    const size_t n = entries.size();
    // object 0: dict; 1..n: keys; n+1..2n: values
    offsets.push_back(o.size());
    put_len(o, 0xD0, n);
    for (size_t i = 0; i < n; ++i) o += static_cast<char>(1 + i);
    for (size_t i = 0; i < n; ++i) o += static_cast<char>(1 + n + i);
    for (const auto& [k, v] : entries) { offsets.push_back(o.size()); put_len(o, 0x50, k.size()); o += k; }
    for (const auto& [k, v] : entries) {
        offsets.push_back(o.size());
        if (!v.utf16) { put_len(o, 0x50, v.ascii.size()); o += v.ascii; continue; }
        put_len(o, 0x60, v.wide.size());
        for (char16_t c : v.wide) { o += static_cast<char>(c >> 8); o += static_cast<char>(c & 0xFF); }
    }
    const size_t table = o.size();
    for (size_t off : offsets) o += static_cast<char>(off);   // 1-byte offsets (small test file)
    std::string trailer(32, '\0');
    trailer[6] = 1; trailer[7] = 1;
    auto be64 = [&](size_t at, uint64_t v) { for (int i = 0; i < 8; ++i) trailer[at + i] = static_cast<char>(v >> (56 - 8 * i)); };
    be64(8, offsets.size()); be64(16, 0); be64(24, table);
    return o + trailer;
}

std::string utf8_of(const fs::path& p) {
    const std::wstring w = p.wstring();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

void write(const fs::path& p, const std::string& data) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc).write(data.data(), static_cast<std::streamsize>(data.size()));
}
void write(const fs::path& p, const std::vector<unsigned char>& data) {
    write(p, std::string(data.begin(), data.end()));
}

std::string info_plist(const std::string& exe, const std::string& min_macos) {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\">\n<dict>\n"
           "\t<key>CFBundleExecutable</key>\n\t<string>" + exe + "</string>\n"
           "\t<key>CFBundleName</key>\n\t<string>" + exe + "</string>\n" +
           (min_macos.empty() ? std::string() : "\t<key>LSMinimumSystemVersion</key>\n\t<string>" + min_macos + "</string>\n") +
           "</dict>\n</plist>\n";
}

} // namespace

int main() {
    std::cout << std::unitbuf;
    constexpr uint32_t X64 = 0x01000007u, ARM = 0x0100000Cu, I386 = 0x00000007u;

    std::cout << "[test] Mach-O headers\n";
    ORCHARD_CHECK(arch_of(thin(X64)) == BinaryArch::X86_64);
    ORCHARD_CHECK(arch_of(thin(ARM)) == BinaryArch::Arm64);
    ORCHARD_CHECK(arch_of(thin(I386)) == BinaryArch::Unknown);
    ORCHARD_CHECK(arch_of(fat({X64, ARM})) == BinaryArch::Universal);
    ORCHARD_CHECK(arch_of(fat({ARM, ARM})) == BinaryArch::Arm64);         // arm64 + arm64e slices
    ORCHARD_CHECK(arch_of(fat({X64})) == BinaryArch::X86_64);
    ORCHARD_CHECK(arch_of(fat({X64, ARM}, true)) == BinaryArch::Universal);  // FAT_MAGIC_64
    ORCHARD_CHECK(arch_of(fat({ARM}, true)) == BinaryArch::Arm64);
    {
        auto b = fat({ARM, X64});
        b.resize(8 + 20 + 2);                                           // second entry cut off
        ORCHARD_CHECK(arch_of(b) == BinaryArch::Arm64);
    }
    {
        std::vector<unsigned char> java;                                // Java class: CAFEBABE, version 52
        put_be(java, 0xCAFEBABEu); put_be(java, 52);
        ORCHARD_CHECK(arch_of(java) == BinaryArch::Unknown);
    }
    ORCHARD_CHECK(arch_of(fat({})) == BinaryArch::Unknown);
    ORCHARD_CHECK(macho_arch_from_bytes(nullptr, 0) == BinaryArch::Unknown);
    {
        const auto b = thin(ARM);
        ORCHARD_CHECK(macho_arch_from_bytes(b.data(), 7) == BinaryArch::Unknown);
    }
    const fs::path root = fs::temp_directory_path() / ("orchard-app-compat-test-" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(root);
    write(root / "fat.bin", fat({X64, ARM}));
    ORCHARD_CHECK(macho_arch_of_file(root / "fat.bin") == BinaryArch::Universal);
    ORCHARD_CHECK(macho_arch_of_file(root / "missing.bin") == BinaryArch::Unknown);

    std::cout << "[test] architecture names from lipo / file\n";
    ORCHARD_CHECK(arch_from_names("x86_64 arm64") == BinaryArch::Universal);
    ORCHARD_CHECK(arch_from_names("arm64") == BinaryArch::Arm64);
    ORCHARD_CHECK(arch_from_names("arm64e arm64") == BinaryArch::Arm64);
    ORCHARD_CHECK(arch_from_names("x86_64h") == BinaryArch::X86_64);
    ORCHARD_CHECK(arch_from_names("i386") == BinaryArch::Unknown);
    ORCHARD_CHECK(arch_from_names("") == BinaryArch::Unknown);
    ORCHARD_CHECK(arch_from_names("[x86_64:Mach-O 64-bit executable x86_64] [arm64]") == BinaryArch::Universal);
    ORCHARD_CHECK(arch_from_names("arm64x") == BinaryArch::Unknown);       // whole words only

    std::cout << "[test] Info.plist (XML)\n";
    const std::string xml = info_plist("Foo", "13.0") +
                            "<key>NSHumanReadableCopyright</key><string>A &amp; B &lt;C&gt;</string>"
                            "<key>LSUIElement</key><true/><key>Other</key><string>wrong</string>";
    ORCHARD_CHECK(plist_string(xml, "CFBundleExecutable") == "Foo");
    ORCHARD_CHECK(plist_string(xml, "LSMinimumSystemVersion") == "13.0");
    ORCHARD_CHECK(plist_string(xml, "NSHumanReadableCopyright") == "A & B <C>");
    ORCHARD_CHECK(plist_string(xml, "LSUIElement").empty());                 // not a string value
    ORCHARD_CHECK(plist_string(xml, "Missing").empty());
    ORCHARD_CHECK(plist_string("", "CFBundleExecutable").empty());

    std::cout << "[test] Info.plist (binary)\n";
    const std::string bin = bplist({
        {"CFBundleExecutable", {false, "Foo", {}}},
        {"LSMinimumSystemVersion", {false, "27.0", {}}},                 // key longer than 14 bytes
        {"CFBundleName", {true, {}, u"Café 中"}},                // UTF-16 value
    });
    ORCHARD_CHECK(plist_string(bin, "CFBundleExecutable") == "Foo");
    ORCHARD_CHECK(plist_string(bin, "LSMinimumSystemVersion") == "27.0");
    ORCHARD_CHECK(plist_string(bin, "CFBundleName") == "Caf\xC3\xA9 \xE4\xB8\xAD");
    ORCHARD_CHECK(plist_string(bin, "Missing").empty());
    for (size_t cut = 0; cut < bin.size(); ++cut)                        // truncated: empty, never a crash
        ORCHARD_CHECK(plist_string(bin.substr(0, cut), "CFBundleExecutable").empty());
    {
        std::string bad = bin;
        bad[bad.size() - 32 + 6] = 9;                                    // impossible offset size
        ORCHARD_CHECK(plist_string(bad, "CFBundleExecutable").empty());
        bad = bin;
        bad[bad.size() - 1] = static_cast<char>(0xFF);                   // offset table past the end
        ORCHARD_CHECK(plist_string(bad, "CFBundleExecutable").empty());
    }

    std::cout << "[test] Info.plist (binary, written by Python's plistlib)\n";
    {
        // An independent encoder: 2-byte offsets, a 30-entry dict (0xDF + count), nested
        // dicts and arrays, bools, ints and a 300-byte string, like Xcode-built Info.plists.
        static const char raw[] =
        "\x62\x70\x6c\x69\x73\x74\x30\x30\xdf\x10\x1e\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c\x0d"
        "\x0e\x0f\x10\x11\x12\x13\x14\x15\x16\x17\x18\x19\x1a\x1b\x1c\x1d\x1e\x1f\x20\x27\x28\x29\x2a\x2b"
        "\x2c\x2d\x2e\x2f\x30\x31\x32\x33\x34\x35\x36\x37\x38\x39\x3a\x3b\x3c\x3d\x3e\x3f\x40\x41\x48\x5f"
        "\x10\x13\x43\x46\x42\x75\x6e\x64\x6c\x65\x44\x69\x73\x70\x6c\x61\x79\x4e\x61\x6d\x65\x5f\x10\x15"
        "\x43\x46\x42\x75\x6e\x64\x6c\x65\x44\x6f\x63\x75\x6d\x65\x6e\x74\x54\x79\x70\x65\x73\x5f\x10\x12"
        "\x43\x46\x42\x75\x6e\x64\x6c\x65\x45\x78\x65\x63\x75\x74\x61\x62\x6c\x65\x55\x4b\x65\x79\x30\x30"
        "\x55\x4b\x65\x79\x30\x31\x55\x4b\x65\x79\x30\x32\x55\x4b\x65\x79\x30\x33\x55\x4b\x65\x79\x30\x34"
        "\x55\x4b\x65\x79\x30\x35\x55\x4b\x65\x79\x30\x36\x55\x4b\x65\x79\x30\x37\x55\x4b\x65\x79\x30\x38"
        "\x55\x4b\x65\x79\x30\x39\x55\x4b\x65\x79\x31\x30\x55\x4b\x65\x79\x31\x31\x55\x4b\x65\x79\x31\x32"
        "\x55\x4b\x65\x79\x31\x33\x55\x4b\x65\x79\x31\x34\x55\x4b\x65\x79\x31\x35\x55\x4b\x65\x79\x31\x36"
        "\x55\x4b\x65\x79\x31\x37\x55\x4b\x65\x79\x31\x38\x55\x4b\x65\x79\x31\x39\x55\x4b\x65\x79\x32\x30"
        "\x55\x4b\x65\x79\x32\x31\x5f\x10\x16\x4c\x53\x4d\x69\x6e\x69\x6d\x75\x6d\x53\x79\x73\x74\x65\x6d"
        "\x56\x65\x72\x73\x69\x6f\x6e\x5f\x10\x19\x4c\x53\x52\x65\x71\x75\x69\x72\x65\x73\x4e\x61\x74\x69"
        "\x76\x65\x45\x78\x65\x63\x75\x74\x69\x6f\x6e\x58\x4c\x6f\x6e\x67\x54\x65\x78\x74\x5f\x10\x16\x4e"
        "\x53\x41\x70\x70\x54\x72\x61\x6e\x73\x70\x6f\x72\x74\x53\x65\x63\x75\x72\x69\x74\x79\x56\x4e\x75"
        "\x6d\x62\x65\x72\x67\x00\x43\x00\x61\x00\x66\x00\xe9\x00\x20\x4e\x2d\x65\x87\xa1\x21\xd2\x22\x23"
        "\x24\x25\x5f\x10\x10\x43\x46\x42\x75\x6e\x64\x6c\x65\x54\x79\x70\x65\x4e\x61\x6d\x65\x5f\x10\x12"
        "\x4c\x53\x49\x74\x65\x6d\x43\x6f\x6e\x74\x65\x6e\x74\x54\x79\x70\x65\x73\x53\x44\x6f\x63\xa1\x26"
        "\x5b\x70\x75\x62\x6c\x69\x63\x2e\x74\x65\x78\x74\x58\x52\x65\x61\x6c\x20\x41\x70\x70\x57\x76\x61"
        "\x6c\x75\x65\x20\x30\x57\x76\x61\x6c\x75\x65\x20\x31\x57\x76\x61\x6c\x75\x65\x20\x32\x57\x76\x61"
        "\x6c\x75\x65\x20\x33\x57\x76\x61\x6c\x75\x65\x20\x34\x57\x76\x61\x6c\x75\x65\x20\x35\x57\x76\x61"
        "\x6c\x75\x65\x20\x36\x57\x76\x61\x6c\x75\x65\x20\x37\x57\x76\x61\x6c\x75\x65\x20\x38\x57\x76\x61"
        "\x6c\x75\x65\x20\x39\x58\x76\x61\x6c\x75\x65\x20\x31\x30\x58\x76\x61\x6c\x75\x65\x20\x31\x31\x58"
        "\x76\x61\x6c\x75\x65\x20\x31\x32\x58\x76\x61\x6c\x75\x65\x20\x31\x33\x58\x76\x61\x6c\x75\x65\x20"
        "\x31\x34\x58\x76\x61\x6c\x75\x65\x20\x31\x35\x58\x76\x61\x6c\x75\x65\x20\x31\x36\x58\x76\x61\x6c"
        "\x75\x65\x20\x31\x37\x58\x76\x61\x6c\x75\x65\x20\x31\x38\x58\x76\x61\x6c\x75\x65\x20\x31\x39\x58"
        "\x76\x61\x6c\x75\x65\x20\x32\x30\x58\x76\x61\x6c\x75\x65\x20\x32\x31\x54\x32\x37\x2e\x30\x09\x5f"
        "\x11\x01\x2c\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78"
        "\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78"
        "\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78"
        "\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78"
        "\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78"
        "\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78"
        "\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78"
        "\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78"
        "\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78"
        "\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78"
        "\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78"
        "\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78"
        "\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\x78\xd2\x42\x43\x44\x45\x5f\x10\x16\x4e"
        "\x53\x41\x6c\x6c\x6f\x77\x73\x41\x72\x62\x69\x74\x72\x61\x72\x79\x4c\x6f\x61\x64\x73\x56\x4e\x65"
        "\x73\x74\x65\x64\x08\xd1\x46\x47\x54\x44\x65\x65\x70\x10\x03\x12\x00\xbc\x61\x4e\x00\x08\x00\x47"
        "\x00\x5d\x00\x75\x00\x8a\x00\x90\x00\x96\x00\x9c\x00\xa2\x00\xa8\x00\xae\x00\xb4\x00\xba\x00\xc0"
        "\x00\xc6\x00\xcc\x00\xd2\x00\xd8\x00\xde\x00\xe4\x00\xea\x00\xf0\x00\xf6\x00\xfc\x01\x02\x01\x08"
        "\x01\x0e\x01\x27\x01\x43\x01\x4c\x01\x65\x01\x6c\x01\x7b\x01\x7d\x01\x82\x01\x95\x01\xaa\x01\xae"
        "\x01\xb0\x01\xbc\x01\xc5\x01\xcd\x01\xd5\x01\xdd\x01\xe5\x01\xed\x01\xf5\x01\xfd\x02\x05\x02\x0d"
        "\x02\x15\x02\x1e\x02\x27\x02\x30\x02\x39\x02\x42\x02\x4b\x02\x54\x02\x5d\x02\x66\x02\x6f\x02\x78"
        "\x02\x81\x02\x86\x02\x87\x03\xb7\x03\xbc\x03\xd5\x03\xdc\x03\xdd\x03\xe0\x03\xe5\x03\xe7\x00\x00"
        "\x00\x00\x00\x00\x02\x01\x00\x00\x00\x00\x00\x00\x00\x49\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
        "\x00\x00\x00\x00\x03\xec";
        const std::string py(raw, sizeof(raw) - 1);
        ORCHARD_CHECK(plist_string(py, "CFBundleExecutable") == "Real App");
        ORCHARD_CHECK(plist_string(py, "LSMinimumSystemVersion") == "27.0");
        ORCHARD_CHECK(plist_string(py, "CFBundleDisplayName") == "Caf\xC3\xA9 \xE4\xB8\xAD\xE6\x96\x87");
        ORCHARD_CHECK(plist_string(py, "LongText") == std::string(300, 'x'));
        ORCHARD_CHECK(plist_string(py, "Key21") == "value 21");
        ORCHARD_CHECK(plist_string(py, "LSRequiresNativeExecution").empty());   // a bool, not a string
        ORCHARD_CHECK(plist_string(py, "NSAppTransportSecurity").empty());      // a dict
        ORCHARD_CHECK(plist_string(py, "Deep").empty());                        // nested, not top-level
    }

    std::cout << "[test] macOS versions\n";
    ORCHARD_CHECK(!macos_older_than("26", "26.1"));       // only the major is known for the runtime
    ORCHARD_CHECK(macos_older_than("26", "27.0"));
    ORCHARD_CHECK(macos_older_than("26.0", "26.1"));
    ORCHARD_CHECK(!macos_older_than("26.1", "26.1.0"));
    ORCHARD_CHECK(!macos_older_than("26.1.0", "26.1"));
    ORCHARD_CHECK(!macos_older_than("26.0.1", "10.13"));
    ORCHARD_CHECK(!macos_older_than("26", "10.15.7"));
    ORCHARD_CHECK(macos_older_than("26.2", "26.10"));     // numeric, not text
    ORCHARD_CHECK(!macos_older_than("26", ""));
    ORCHARD_CHECK(!macos_older_than("26", "abc"));
    ORCHARD_CHECK(!macos_older_than("", "27"));
    ORCHARD_CHECK(!macos_older_than("26", "27."));
    ORCHARD_CHECK(macos_older_than("26", " 27.0 "));

    std::cout << "[test] verdicts\n";
    ORCHARD_CHECK(app_verdict(BinaryArch::Arm64, "") == AppVerdict::NeedsAppleSilicon);
    ORCHARD_CHECK(app_verdict(BinaryArch::Arm64, "27.0") == AppVerdict::NeedsAppleSilicon);
    ORCHARD_CHECK(app_verdict(BinaryArch::Universal, "27.0") == AppVerdict::NeedsNewerMacos);
    ORCHARD_CHECK(app_verdict(BinaryArch::X86_64, "26.4") == AppVerdict::Ok);
    ORCHARD_CHECK(app_verdict(BinaryArch::X86_64, "26.4", "26.1") == AppVerdict::NeedsNewerMacos);
    ORCHARD_CHECK(app_verdict(BinaryArch::Unknown, "") == AppVerdict::Ok);   // can't tell: don't warn
    ORCHARD_CHECK(app_verdict(BinaryArch::Universal, "") == AppVerdict::Ok);
    ORCHARD_CHECK(std::string(verdict_code(AppVerdict::NeedsAppleSilicon)) == "arm64");
    ORCHARD_CHECK(std::string(verdict_code(AppVerdict::NeedsNewerMacos)) == "needs-macos");
    ORCHARD_CHECK(std::string(verdict_code(AppVerdict::Ok)).empty());
    ORCHARD_CHECK(verdict_message(AppVerdict::NeedsAppleSilicon, "", "") ==
              "This app needs a Mac with Apple silicon and can't run in Orchard's Intel macOS.");
    ORCHARD_CHECK(verdict_message(AppVerdict::NeedsNewerMacos, "Foo", "27.0") ==
              "Foo needs macOS 27.0 or later and can't run in Orchard's macOS 26.");
    ORCHARD_CHECK(verdict_message(AppVerdict::Ok, "Foo", "").empty());
    ORCHARD_CHECK(verdict_message(AppVerdict::Ok, "Foo", "").find('"') == std::string::npos);

    std::cout << "[test] the library records and reports it\n";
    {
        const std::string store = (root / "apps.json").string();
        AppRegistry reg(store);
        AppBundleInfo a;
        a.id = "com.example.silicon"; a.name = "Silicon \"Only\""; a.bundle_path = "/Applications/Silicon.app";
        a.arch = BinaryArch::Arm64; a.requires_arm64_translation = true;
        AppBundleInfo b;
        b.id = "com.example.future"; b.name = "Future"; b.min_macos = "27.0"; b.arch = BinaryArch::X86_64;
        AppBundleInfo c;
        c.id = "com.example.fine"; c.name = "Fine"; c.min_macos = "12.0"; c.arch = BinaryArch::Universal;
        reg.upsert(a); reg.upsert(b); reg.upsert(c);
        ORCHARD_CHECK(reg.save());
        const std::string json = reg.to_json();
        ORCHARD_CHECK(json.find("\"unsupported\": \"arm64\"") != std::string::npos);
        ORCHARD_CHECK(json.find("\"unsupported\": \"needs-macos\"") != std::string::npos);
        ORCHARD_CHECK(json.find("\"unsupported\": \"\"") != std::string::npos);
        ORCHARD_CHECK(json.find("Silicon \\\"Only\\\" needs a Mac with Apple silicon") != std::string::npos);

        AppRegistry back(store);
        ORCHARD_CHECK(back.load());
        ORCHARD_CHECK(back.list().size() == 3);
        AppBundleInfo got;
        ORCHARD_CHECK(back.find("com.example.silicon", got));
        ORCHARD_CHECK(got.arch == BinaryArch::Arm64 && got.requires_arm64_translation);
        ORCHARD_CHECK(got.name == "Silicon \"Only\"");
        ORCHARD_CHECK(back.find("com.example.future", got));
        ORCHARD_CHECK(got.min_macos == "27.0" && got.arch == BinaryArch::X86_64);
        ORCHARD_CHECK(back.find("com.example.fine", got));
        ORCHARD_CHECK(got.arch == BinaryArch::Universal && !got.requires_arm64_translation);
        ORCHARD_CHECK(back.to_json() == json);                               // stable across a reload
    }

    std::cout << "[test] .app folders are checked before installing\n";
    {
        const fs::path arm_app = root / "Silicon.app";
        write(arm_app / "Contents" / "Info.plist", info_plist("Silicon", ""));
        write(arm_app / "Contents" / "MacOS" / "Silicon", fat({ARM, ARM}));
        AppPreflight p = preflight_app(utf8_of(arm_app));
        ORCHARD_CHECK(p.inspected && p.arch == BinaryArch::Arm64 && p.verdict == AppVerdict::NeedsAppleSilicon);
        ORCHARD_CHECK(p.name == "Silicon");
        ORCHARD_CHECK(p.message == "Silicon needs a Mac with Apple silicon and can't run in Orchard's Intel macOS.");
        ORCHARD_CHECK(preflight_json(p).find("\"verdict\":\"arm64\"") != std::string::npos);

        // Pasted with quotes, as Explorer's "Copy as path" gives it.
        p = preflight_app("\"" + utf8_of(arm_app) + "\"");
        ORCHARD_CHECK(p.verdict == AppVerdict::NeedsAppleSilicon);

        // A folder holding the app, with a non-ASCII name (#123), binary plist, newer macOS.
        const fs::path holder = root / L"Папка";
        const fs::path future = holder / L"Café.app";
        write(future / "Contents" / "Info.plist", bplist({{"CFBundleExecutable", {false, "Cafe", {}}},
                                                          {"LSMinimumSystemVersion", {false, "27.0", {}}}}));
        write(future / "Contents" / "MacOS" / "Cafe", thin(X64));
        p = preflight_app(utf8_of(holder));
        ORCHARD_CHECK(p.inspected && p.arch == BinaryArch::X86_64 && p.verdict == AppVerdict::NeedsNewerMacos);
        ORCHARD_CHECK(p.name == "Caf\xC3\xA9");                               // from the folder name
        ORCHARD_CHECK(p.min_macos == "27.0");

        // Runs fine.
        const fs::path ok_app = root / "Fine.app";
        write(ok_app / "Contents" / "Info.plist", info_plist("Fine", "11.0"));
        write(ok_app / "Contents" / "MacOS" / "Fine", fat({X64, ARM}));
        p = preflight_app(utf8_of(ok_app));
        ORCHARD_CHECK(p.inspected && p.verdict == AppVerdict::Ok && p.message.empty());
        ORCHARD_CHECK(preflight_json(p).find("\"verdict\":\"\"") != std::string::npos);

        // Disk images and packages can't be read on Windows: no verdict, no warning.
        write(root / "Thing.dmg", std::string("koly"));
        p = preflight_app(utf8_of(root / "Thing.dmg"));
        ORCHARD_CHECK(!p.inspected && p.verdict == AppVerdict::Ok);
        p = preflight_app(utf8_of(root / "Gone.app"));
        ORCHARD_CHECK(!p.inspected && p.verdict == AppVerdict::Ok);
        p = preflight_app("");
        ORCHARD_CHECK(!p.inspected);
    }

    std::cout << "[test] the pre-install check stays local and never throws\n";
    {
        // UNC, device and relative paths are refused before touching the filesystem (an SMB
        // connection would stall orchardd's HTTP thread).
        ORCHARD_CHECK(!preflight_path_allowed("\\\\server\\share\\Some.app"));
        ORCHARD_CHECK(!preflight_path_allowed("//server/share/Some.app"));
        ORCHARD_CHECK(!preflight_path_allowed("\\\\?\\UNC\\server\\share\\Some.app"));
        ORCHARD_CHECK(!preflight_path_allowed("\\\\?\\C:\\Some.app"));
        ORCHARD_CHECK(!preflight_path_allowed("\\\\.\\pipe\\orchard"));
        ORCHARD_CHECK(!preflight_path_allowed("\\Users\\Some.app"));
        ORCHARD_CHECK(!preflight_path_allowed("Some.app"));
        ORCHARD_CHECK(!preflight_path_allowed("C:"));
        ORCHARD_CHECK(!preflight_path_allowed(""));
        ORCHARD_CHECK(preflight_path_allowed(utf8_of(root)));                 // %TEMP% is on a local drive
        const DWORD t0 = GetTickCount();
        AppPreflight p = preflight_app("\"\\\\orchard-test-no-such-host.invalid\\share\\Some.app\"");
        ORCHARD_CHECK(!p.inspected && p.verdict == AppVerdict::Ok);
        p = preflight_app("\\\\?\\UNC\\orchard-test-no-such-host.invalid\\share\\Some.app");
        ORCHARD_CHECK(!p.inspected);
        ORCHARD_CHECK(GetTickCount() - t0 < 1000);                             // no network lookup

        // Entries outside the ANSI code page next to the app: path::string() would throw here.
        const fs::path holder = root / "holder2";
        fs::create_directories(holder / L"a1.\u30c6\u30b9\u30c8");
        write(holder / L"a2.\u30c6\u30b9\u30c8", std::string("x"));
        write(holder / "Zed.app" / "Contents" / "Info.plist", info_plist("Zed", ""));
        write(holder / "Zed.app" / "Contents" / "MacOS" / "Zed", thin(ARM));
        p = preflight_app(utf8_of(holder));
        ORCHARD_CHECK(p.inspected && p.verdict == AppVerdict::NeedsAppleSilicon && p.name == "Zed");
        // ...and an app whose own folder name is outside the ANSI code page.
        const fs::path jp = root / L"\u30c6\u30b9\u30c8.app";
        write(jp / "Contents" / "Info.plist", bplist({{"CFBundleExecutable", {false, "T", {}}}}));
        write(jp / "Contents" / "MacOS" / "T", thin(X64));
        p = preflight_app(utf8_of(jp));
        ORCHARD_CHECK(p.inspected && p.arch == BinaryArch::X86_64 && p.name == "\xE3\x83\x86\xE3\x82\xB9\xE3\x83\x88");

        // CFBundleExecutable must be a bare name: an absolute one would replace the whole path.
        const fs::path sneaky = root / "Sneaky.app";
        write(sneaky / "Contents" / "Info.plist", info_plist("\\\\orchard-test-no-such-host.invalid\\share\\x", ""));
        p = preflight_app(utf8_of(sneaky));
        ORCHARD_CHECK(p.inspected && p.arch == BinaryArch::Unknown && p.verdict == AppVerdict::Ok);
    }

    std::cout << "[test] only the bundle's own executable decides its architecture\n";
    {
        // A script launcher next to an arm64-only helper: unknown, not "needs Apple silicon".
        const fs::path script = root / "Script.app";
        write(script / "Contents" / "Info.plist", info_plist("run.sh", ""));
        write(script / "Contents" / "MacOS" / "run.sh", std::string("#!/bin/sh\nexec ./helper\n"));
        write(script / "Contents" / "MacOS" / "helper", thin(ARM));
        AppBundleInfo info;
        std::string err;
        ORCHARD_CHECK(inspect_macos_app(script.string(), info, err));
        ORCHARD_CHECK(info.arch == BinaryArch::Unknown && !info.requires_arm64_translation);
        ORCHARD_CHECK(app_verdict(info.arch, info.min_macos) == AppVerdict::Ok);

        // The named executable missing: unknown too.
        const fs::path gone = root / "Gone2.app";
        write(gone / "Contents" / "Info.plist", info_plist("Gone2", ""));
        write(gone / "Contents" / "MacOS" / "other", thin(ARM));
        ORCHARD_CHECK(inspect_macos_app(gone.string(), info, err));
        ORCHARD_CHECK(info.arch == BinaryArch::Unknown);

        // No executable named at all: a Mach-O there becomes the path shown, not the arch.
        const fs::path unnamed = root / "Unnamed.app";
        write(unnamed / "Contents" / "Info.plist", std::string("<plist><dict></dict></plist>"));
        write(unnamed / "Contents" / "MacOS" / "helper", thin(ARM));
        write(unnamed / "Contents" / "Resources" / L"\u30c6\u30b9\u30c8.icns", std::string("icns"));
        ORCHARD_CHECK(inspect_macos_app(unnamed.string(), info, err));        // non-ANSI icon: no throw
        ORCHARD_CHECK(info.arch == BinaryArch::Unknown);
        ORCHARD_CHECK(info.executable_path.find("helper") != std::string::npos);

        // The named executable decides, whatever else is there.
        const fs::path real = root / "Real.app";
        write(real / "Contents" / "Info.plist", info_plist("Real", ""));
        write(real / "Contents" / "MacOS" / "Real", thin(ARM));
        write(real / "Contents" / "MacOS" / "x64helper", thin(X64));
        ORCHARD_CHECK(inspect_macos_app(real.string(), info, err));
        ORCHARD_CHECK(info.arch == BinaryArch::Arm64 && info.requires_arm64_translation);
        write(real / "Contents" / "MacOS" / "Real", fat({X64, ARM}));
        ORCHARD_CHECK(inspect_macos_app(real.string(), info, err));
        ORCHARD_CHECK(info.arch == BinaryArch::Universal);
    }

    std::error_code ec;
    fs::remove_all(root, ec);
    std::cout << "[test] all app compatibility checks passed\n";
    return 0;
}
