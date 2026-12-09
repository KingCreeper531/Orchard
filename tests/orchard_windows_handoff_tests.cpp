// "Open on Windows": request lines from macOS validated, the worker with fake hooks (declined,
// accepted, a short copy, repeats), the internet mark, the reporter extension's shape.
#include "orchard/windows_handoff.hpp"
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace orchard::runtime;

#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; return __LINE__; } } while (0)

namespace {
std::string b64(const std::string& in) {
    const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out; int val = 0, bits = -6;
    for (unsigned char c : in) {
        val = (val << 8) + c; bits += 8;
        while (bits >= 0) { out.push_back(a[(val >> bits) & 0x3F]); bits -= 6; }
    }
    if (bits > -6) out.push_back(a[((val << 8) >> (bits + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}
const std::string kId = "4d10435cb08645eeb72acf1f";
std::string line(const std::string& id, const std::string& size, const std::string& name) { return id + " " + size + " " + b64(name); }
}

int main() {
    HandoffRequest r;
    // Valid requests.
    CHECK(parse_handoff_line(line(kId, "156672", "d3d9_probe.exe"), r));
    CHECK(r.id == kId && r.size == 156672 && r.name == L"d3d9_probe.exe");
    // The line macOS's reporter printed for a real request (run in the VM).
    CHECK(parse_handoff_line("4d10435cb08645eeb72acf1f 156672 ZDNkOV9wcm9iZS5leGU=", r) && r.name == L"d3d9_probe.exe");
    CHECK(parse_handoff_line(line(kId, "1", "Setup Steam.MSI"), r) && r.name == L"Setup Steam.MSI");
    CHECK(parse_handoff_line(line(kId, "17179869184", "Jeu d\xc3\xa9mo.exe"), r) && r.name == L"Jeu démo.exe");
    // Ids: hex, lowercase, 8-64.
    CHECK(!parse_handoff_line(line("4D10435C", "1", "a.exe"), r));
    CHECK(!parse_handoff_line(line("1234567", "1", "a.exe"), r));
    CHECK(!parse_handoff_line(line(std::string(65, 'a'), "1", "a.exe"), r));
    CHECK(!parse_handoff_line(line("../../../x", "1", "a.exe"), r));
    // Sizes: positive decimal, at most 16 GB, no leading zeros or signs.
    CHECK(!parse_handoff_line(line(kId, "0", "a.exe"), r));
    CHECK(!parse_handoff_line(line(kId, "17179869185", "a.exe"), r));
    CHECK(!parse_handoff_line(line(kId, "-5", "a.exe"), r));
    CHECK(!parse_handoff_line(line(kId, "012", "a.exe"), r));
    CHECK(!parse_handoff_line(line(kId, "1e9", "a.exe"), r));
    // Shape: exactly three fields, strict base64, not too long.
    CHECK(!parse_handoff_line(kId + " 1", r));
    CHECK(!parse_handoff_line(line(kId, "1", "a.exe") + " extra", r));
    CHECK(!parse_handoff_line(kId + " 1 YS5leGU", r));                 // unpadded
    CHECK(!parse_handoff_line(kId + " 1 " + std::string(2000, 'A'), r));
    // Names: a plain file name Windows runs as a program.
    CHECK(!parse_handoff_line(line(kId, "1", "..\\..\\Windows\\evil.exe"), r));
    CHECK(!parse_handoff_line(line(kId, "1", "dir/a.exe"), r));
    CHECK(!parse_handoff_line(line(kId, "1", "C:a.exe"), r));
    CHECK(!parse_handoff_line(line(kId, "1", "a.bat"), r));
    CHECK(!parse_handoff_line(line(kId, "1", "a.exe.lnk"), r));
    CHECK(!parse_handoff_line(line(kId, "1", "a.scr"), r));
    CHECK(!parse_handoff_line(line(kId, "1", ".exe"), r));
    CHECK(!parse_handoff_line(line(kId, "1", "a.exe."), r));
    CHECK(!parse_handoff_line(line(kId, "1", "a.exe "), r));
    CHECK(!parse_handoff_line(line(kId, "1", "CON.exe"), r));
    CHECK(!parse_handoff_line(line(kId, "1", "com1.tar.exe"), r));
    CHECK(!parse_handoff_line(line(kId, "1", "a\x01.exe"), r));
    CHECK(!parse_handoff_line(line(kId, "1", "a?.exe"), r));
    CHECK(!parse_handoff_line(line(kId, "1", std::string(197, 'a') + ".exe"), r));
    CHECK(parse_handoff_line(line(kId, "1", std::string(196, 'a') + ".exe"), r));
    CHECK(!parse_handoff_line(line(kId, "1", "\xff\xfe.exe"), r));       // not UTF-8
    // The question names the program and its size.
    HandoffRequest q{kId, 5 * 1048576 + 1, L"setup.exe"};
    const std::wstring question = handoff_question(q);
    CHECK(question.find(L"setup.exe") != std::wstring::npos && question.find(L"5.0 MB") != std::wstring::npos);
    CHECK(handoff_size_text(1000) == L"1 KB" && handoff_size_text(3ull << 30) == L"3.00 GB");
    // The reporter extension pushes a function and prints WINX lines.
    CHECK(handoff_reporter_jxa().find("orchardTick.push(orchardHandoff)") != std::string::npos);
    CHECK(handoff_reporter_jxa().find("out(\"WINX \"") != std::string::npos);

    // The worker.
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "orchard_handoff_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    bool answer = false;
    std::vector<std::string> asked, forgotten;
    std::vector<std::wstring> launched;
    uint64_t write_size = 156672;
    WindowsHandoff::Hooks hooks;
    hooks.ask = [&](const HandoffRequest& req) { asked.push_back(req.id); return answer; };
    hooks.fetch = [&](const std::string&, const std::wstring& local) {
        std::ofstream(fs::path(local), std::ios::binary) << std::string(static_cast<size_t>(write_size), 'x');
        return true;
    };
    hooks.forget = [&](const std::string& id) { forgotten.push_back(id); };
    hooks.launch = [&](const std::wstring& path) { launched.push_back(path); return true; };
    WindowsHandoff h(dir.wstring(), hooks);
    h.start();
    // Declined: nothing copied or run, the request forgotten in macOS.
    h.on_line(line("aaaaaaaa", "156672", "one.exe"));
    h.drain();
    CHECK(asked.size() == 1 && launched.empty() && forgotten.size() == 1 && !fs::exists(dir / "aaaaaaaa" / "one.exe"));
    // The same id again: not asked twice.
    h.on_line(line("aaaaaaaa", "156672", "one.exe"));
    h.drain();
    CHECK(asked.size() == 1);
    // Accepted: copied, named, marked as from the internet, run.
    answer = true;
    h.on_line(line("bbbbbbbb", "156672", "two.exe"));
    h.drain();
    const fs::path two = dir / "bbbbbbbb" / "two.exe";
    CHECK(launched.size() == 1 && launched[0] == two.wstring() && fs::file_size(two) == 156672);
    {
        std::ifstream zone(fs::path(two.wstring() + L":Zone.Identifier"));
        std::string text((std::istreambuf_iterator<char>(zone)), {});
        CHECK(text.find("ZoneId=3") != std::string::npos);
    }
    CHECK(forgotten.size() == 2 && forgotten[1] == "bbbbbbbb");
    // A copy of the wrong size: not run.
    write_size = 100;
    h.on_line(line("cccccccc", "156672", "three.exe"));
    h.drain();
    CHECK(launched.size() == 1 && !fs::exists(dir / "cccccccc" / "three.exe") && forgotten.back() == "cccccccc");
    // Invalid lines are dropped (and only counted).
    h.on_line("garbage");
    h.drain();
    CHECK(asked.size() == 3);
    h.stop();
    h.on_line(line("dddddddd", "1", "four.exe"));   // after stop: ignored
    CHECK(asked.size() == 3);
    fs::remove_all(dir, ec);
    std::cout << "orchard_windows_handoff_tests: all passed\n";
    return 0;
}
