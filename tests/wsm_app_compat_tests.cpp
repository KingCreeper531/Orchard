// Can a Mac app run in WSM's Intel macOS? (#62) Mach-O and Info.plist parsing, the decision,
// the library's record of it and the pre-install check of an .app folder on Windows.
#include "wsm/app_compat.hpp"
#include "wsm/app_installer.hpp"
#include "wsm/app_registry.hpp"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#define WSM_CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace wsm::runtime;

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
    WSM_CHECK(arch_of(thin(X64)) == BinaryArch::X86_64);
    WSM_CHECK(arch_of(thin(ARM)) == BinaryArch::Arm64);
    WSM_CHECK(arch_of(thin(I386)) == BinaryArch::Unknown);
    WSM_CHECK(arch_of(fat({X64, ARM})) == BinaryArch::Universal);
    WSM_CHECK(arch_of(fat({ARM, ARM})) == BinaryArch::Arm64);         // arm64 + arm64e slices
    WSM_CHECK(arch_of(fat({X64})) == BinaryArch::X86_64);
    WSM_CHECK(arch_of(fat({X64, ARM}, true)) == BinaryArch::Universal);  // FAT_MAGIC_64
    WSM_CHECK(arch_of(fat({ARM}, true)) == BinaryArch::Arm64);
    {
        auto b = fat({ARM, X64});
        b.resize(8 + 20 + 2);                                           // second entry cut off
        WSM_CHECK(arch_of(b) == BinaryArch::Arm64);
    }
    {
        std::vector<unsigned char> java;                                // Java class: CAFEBABE, version 52
        put_be(java, 0xCAFEBABEu); put_be(java, 52);
        WSM_CHECK(arch_of(java) == BinaryArch::Unknown);
    }
    WSM_CHECK(arch_of(fat({})) == BinaryArch::Unknown);
    WSM_CHECK(macho_arch_from_bytes(nullptr, 0) == BinaryArch::Unknown);
    {
        const auto b = thin(ARM);
        WSM_CHECK(macho_arch_from_bytes(b.data(), 7) == BinaryArch::Unknown);
    }
    const fs::path root = fs::temp_directory_path() / ("wsm-app-compat-test-" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(root);
    write(root / "fat.bin", fat({X64, ARM}));
    WSM_CHECK(macho_arch_of_file(root / "fat.bin") == BinaryArch::Universal);
    WSM_CHECK(macho_arch_of_file(root / "missing.bin") == BinaryArch::Unknown);

    std::cout << "[test] architecture names from lipo / file\n";
    WSM_CHECK(arch_from_names("x86_64 arm64") == BinaryArch::Universal);
    WSM_CHECK(arch_from_names("arm64") == BinaryArch::Arm64);
    WSM_CHECK(arch_from_names("arm64e arm64") == BinaryArch::Arm64);
    WSM_CHECK(arch_from_names("x86_64h") == BinaryArch::X86_64);
    WSM_CHECK(arch_from_names("i386") == BinaryArch::Unknown);
    WSM_CHECK(arch_from_names("") == BinaryArch::Unknown);
    WSM_CHECK(arch_from_names("[x86_64:Mach-O 64-bit executable x86_64] [arm64]") == BinaryArch::Universal);
    WSM_CHECK(arch_from_names("arm64x") == BinaryArch::Unknown);       // whole words only

    std::cout << "[test] Info.plist (XML)\n";
    const std::string xml = info_plist("Foo", "13.0") +
                            "<key>NSHumanReadableCopyright</key><string>A &amp; B &lt;C&gt;</string>"
                            "<key>LSUIElement</key><true/><key>Other</key><string>wrong</string>";
    WSM_CHECK(plist_string(xml, "CFBundleExecutable") == "Foo");
    WSM_CHECK(plist_string(xml, "LSMinimumSystemVersion") == "13.0");
    WSM_CHECK(plist_string(xml, "NSHumanReadableCopyright") == "A & B <C>");
    WSM_CHECK(plist_string(xml, "LSUIElement").empty());                 // not a string value
    WSM_CHECK(plist_string(xml, "Missing").empty());
    WSM_CHECK(plist_string("", "CFBundleExecutable").empty());

    std::cout << "[test] Info.plist (binary)\n";
    const std::string bin = bplist({
        {"CFBundleExecutable", {false, "Foo", {}}},
        {"LSMinimumSystemVersion", {false, "27.0", {}}},                 // key longer than 14 bytes
        {"CFBundleName", {true, {}, u"Café 中"}},                // UTF-16 value
    });
    WSM_CHECK(plist_string(bin, "CFBundleExecutable") == "Foo");
    WSM_CHECK(plist_string(bin, "LSMinimumSystemVersion") == "27.0");
    WSM_CHECK(plist_string(bin, "CFBundleName") == "Caf\xC3\xA9 \xE4\xB8\xAD");
    WSM_CHECK(plist_string(bin, "Missing").empty());
    for (size_t cut = 0; cut < bin.size(); ++cut)                        // truncated: empty, never a crash
        WSM_CHECK(plist_string(bin.substr(0, cut), "CFBundleExecutable").empty());
    {
        std::string bad = bin;
        bad[bad.size() - 32 + 6] = 9;                                    // impossible offset size
        WSM_CHECK(plist_string(bad, "CFBundleExecutable").empty());
        bad = bin;
        bad[bad.size() - 1] = static_cast<char>(0xFF);                   // offset table past the end
        WSM_CHECK(plist_string(bad, "CFBundleExecutable").empty());
    }

    std::cout << "[test] macOS versions\n";
    WSM_CHECK(!macos_older_than("26", "26.1"));       // only the major is known for the runtime
    WSM_CHECK(macos_older_than("26", "27.0"));
    WSM_CHECK(macos_older_than("26.0", "26.1"));
    WSM_CHECK(!macos_older_than("26.1", "26.1.0"));
    WSM_CHECK(!macos_older_than("26.1.0", "26.1"));
    WSM_CHECK(!macos_older_than("26.0.1", "10.13"));
    WSM_CHECK(!macos_older_than("26", "10.15.7"));
    WSM_CHECK(macos_older_than("26.2", "26.10"));     // numeric, not text
    WSM_CHECK(!macos_older_than("26", ""));
    WSM_CHECK(!macos_older_than("26", "abc"));
    WSM_CHECK(!macos_older_than("", "27"));
    WSM_CHECK(!macos_older_than("26", "27."));
    WSM_CHECK(macos_older_than("26", " 27.0 "));

    std::cout << "[test] verdicts\n";
    WSM_CHECK(app_verdict(BinaryArch::Arm64, "") == AppVerdict::NeedsAppleSilicon);
    WSM_CHECK(app_verdict(BinaryArch::Arm64, "27.0") == AppVerdict::NeedsAppleSilicon);
    WSM_CHECK(app_verdict(BinaryArch::Universal, "27.0") == AppVerdict::NeedsNewerMacos);
    WSM_CHECK(app_verdict(BinaryArch::X86_64, "26.4") == AppVerdict::Ok);
    WSM_CHECK(app_verdict(BinaryArch::X86_64, "26.4", "26.1") == AppVerdict::NeedsNewerMacos);
    WSM_CHECK(app_verdict(BinaryArch::Unknown, "") == AppVerdict::Ok);   // can't tell: don't warn
    WSM_CHECK(app_verdict(BinaryArch::Universal, "") == AppVerdict::Ok);
    WSM_CHECK(std::string(verdict_code(AppVerdict::NeedsAppleSilicon)) == "arm64");
    WSM_CHECK(std::string(verdict_code(AppVerdict::NeedsNewerMacos)) == "needs-macos");
    WSM_CHECK(std::string(verdict_code(AppVerdict::Ok)).empty());
    WSM_CHECK(verdict_message(AppVerdict::NeedsAppleSilicon, "", "") ==
              "This app needs a Mac with Apple silicon and can't run in WSM's Intel macOS.");
    WSM_CHECK(verdict_message(AppVerdict::NeedsNewerMacos, "Foo", "27.0") ==
              "Foo needs macOS 27.0 or later and can't run in WSM's macOS 26.");
    WSM_CHECK(verdict_message(AppVerdict::Ok, "Foo", "").empty());
    WSM_CHECK(verdict_message(AppVerdict::Ok, "Foo", "").find('"') == std::string::npos);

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
        WSM_CHECK(reg.save());
        const std::string json = reg.to_json();
        WSM_CHECK(json.find("\"unsupported\": \"arm64\"") != std::string::npos);
        WSM_CHECK(json.find("\"unsupported\": \"needs-macos\"") != std::string::npos);
        WSM_CHECK(json.find("\"unsupported\": \"\"") != std::string::npos);
        WSM_CHECK(json.find("Silicon \\\"Only\\\" needs a Mac with Apple silicon") != std::string::npos);

        AppRegistry back(store);
        WSM_CHECK(back.load());
        WSM_CHECK(back.list().size() == 3);
        AppBundleInfo got;
        WSM_CHECK(back.find("com.example.silicon", got));
        WSM_CHECK(got.arch == BinaryArch::Arm64 && got.requires_arm64_translation);
        WSM_CHECK(got.name == "Silicon \"Only\"");
        WSM_CHECK(back.find("com.example.future", got));
        WSM_CHECK(got.min_macos == "27.0" && got.arch == BinaryArch::X86_64);
        WSM_CHECK(back.find("com.example.fine", got));
        WSM_CHECK(got.arch == BinaryArch::Universal && !got.requires_arm64_translation);
        WSM_CHECK(back.to_json() == json);                               // stable across a reload
    }

    std::cout << "[test] .app folders are checked before installing\n";
    {
        const fs::path arm_app = root / "Silicon.app";
        write(arm_app / "Contents" / "Info.plist", info_plist("Silicon", ""));
        write(arm_app / "Contents" / "MacOS" / "Silicon", fat({ARM, ARM}));
        AppPreflight p = preflight_app(utf8_of(arm_app));
        WSM_CHECK(p.inspected && p.arch == BinaryArch::Arm64 && p.verdict == AppVerdict::NeedsAppleSilicon);
        WSM_CHECK(p.name == "Silicon");
        WSM_CHECK(p.message == "Silicon needs a Mac with Apple silicon and can't run in WSM's Intel macOS.");
        WSM_CHECK(preflight_json(p).find("\"verdict\":\"arm64\"") != std::string::npos);

        // Pasted with quotes, as Explorer's "Copy as path" gives it.
        p = preflight_app("\"" + utf8_of(arm_app) + "\"");
        WSM_CHECK(p.verdict == AppVerdict::NeedsAppleSilicon);

        // A folder holding the app, with a non-ASCII name (#123), binary plist, newer macOS.
        const fs::path holder = root / L"Папка";
        const fs::path future = holder / L"Café.app";
        write(future / "Contents" / "Info.plist", bplist({{"CFBundleExecutable", {false, "Cafe", {}}},
                                                          {"LSMinimumSystemVersion", {false, "27.0", {}}}}));
        write(future / "Contents" / "MacOS" / "Cafe", thin(X64));
        p = preflight_app(utf8_of(holder));
        WSM_CHECK(p.inspected && p.arch == BinaryArch::X86_64 && p.verdict == AppVerdict::NeedsNewerMacos);
        WSM_CHECK(p.name == "Caf\xC3\xA9");                               // from the folder name
        WSM_CHECK(p.min_macos == "27.0");

        // Runs fine.
        const fs::path ok_app = root / "Fine.app";
        write(ok_app / "Contents" / "Info.plist", info_plist("Fine", "11.0"));
        write(ok_app / "Contents" / "MacOS" / "Fine", fat({X64, ARM}));
        p = preflight_app(utf8_of(ok_app));
        WSM_CHECK(p.inspected && p.verdict == AppVerdict::Ok && p.message.empty());
        WSM_CHECK(preflight_json(p).find("\"verdict\":\"\"") != std::string::npos);

        // Disk images and packages can't be read on Windows: no verdict, no warning.
        write(root / "Thing.dmg", std::string("koly"));
        p = preflight_app(utf8_of(root / "Thing.dmg"));
        WSM_CHECK(!p.inspected && p.verdict == AppVerdict::Ok);
        p = preflight_app(utf8_of(root / "Gone.app"));
        WSM_CHECK(!p.inspected && p.verdict == AppVerdict::Ok);
        p = preflight_app("");
        WSM_CHECK(!p.inspected);
    }

    std::error_code ec;
    fs::remove_all(root, ec);
    std::cout << "[test] all app compatibility checks passed\n";
    return 0;
}
