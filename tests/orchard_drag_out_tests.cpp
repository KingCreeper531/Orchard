// Drag out (files from a Mac window to File Explorer): the pasteboard reply, names and paths from
// macOS, the plan and its limits, staging folders, the controller's sequence with fake guest
// hooks, and the OLE data object handed to DoDragDrop (no interactive drag is started).
#include "orchard/drag_out.hpp"
#include "orchard/file_drag.hpp"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <atomic>
#include <cctype>
#include <cstring>
#include <functional>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace orchard::runtime;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "Drag-out test failed at " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

static std::string utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

static std::string enc(const std::string& s) {   // encodeURIComponent
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (std::isalnum(c) || std::strchr("-_.!~*'()", c)) o.push_back(static_cast<char>(c));
        else { o.push_back('%'); o.push_back(hex[c >> 4]); o.push_back(hex[c & 15]); }
    }
    return o;
}

// C:\a\b -> <home>/Windows/C/a/b (as the share is mounted in macOS)
static std::string guest_of(const std::wstring& win, const std::string& home = "/Users/orchard") {
    std::string rest = utf8(win.substr(3));
    for (auto& c : rest) if (c == '\\') c = '/';
    return home + "/Windows/" + std::string(1, static_cast<char>(towupper(win[0]))) + "/" + rest;
}

static bool same_path(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

static bool wait_for(const std::function<bool()>& f, int ms = 5000) {
    for (int i = 0; i < ms / 10; ++i) { if (f()) return true; Sleep(10); }
    return f();
}

static std::vector<std::wstring> hdrop_paths(IDataObject* d) {
    std::vector<std::wstring> out;
    FORMATETC fe{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM m{};
    if (FAILED(d->GetData(&fe, &m))) return out;
    auto drop = static_cast<HDROP>(m.hGlobal);
    const UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < n; ++i) {
        const UINT len = DragQueryFileW(drop, i, nullptr, 0);
        std::wstring p(len, L'\0');
        DragQueryFileW(drop, i, p.data(), len + 1);
        out.push_back(p);
    }
    ReleaseStgMedium(&m);
    return out;
}

static DWORD preferred_effect(IDataObject* d) {
    FORMATETC fe{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT)), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM m{};
    if (FAILED(d->GetData(&fe, &m))) return 0xFFFFFFFF;
    DWORD v = 0xFFFFFFFF;
    if (auto* p = static_cast<DWORD*>(GlobalLock(m.hGlobal))) { v = *p; GlobalUnlock(m.hGlobal); }
    ReleaseStgMedium(&m);
    return v;
}

static bool enumerates(IDataObject* d, CLIPFORMAT cf) {
    IEnumFORMATETC* e = nullptr;
    if (FAILED(d->EnumFormatEtc(DATADIR_GET, &e)) || !e) return false;
    FORMATETC fe{};
    bool found = false;
    while (e->Next(1, &fe, nullptr) == S_OK) {
        if (fe.cfFormat == cf) found = true;
        if (fe.ptd) CoTaskMemFree(fe.ptd);
    }
    e->Release();
    return found;
}

int main() {
    // ---------------------------------------------------------------- the JXA and its command
    const std::string jxa = drag_pasteboard_jxa();
    CHECK(jxa.find('\'') == std::string::npos);   // it sits inside '...' in zsh
    CHECK(jxa.find('\n') == std::string::npos && jxa.find('\r') == std::string::npos);
    CHECK(jxa.find("NSPasteboardNameDrag") != std::string::npos && jxa.find("filePathURL") != std::string::npos);
    const std::string cmd = drag_pasteboard_command();
    CHECK(cmd.rfind("osascript -l JavaScript -e '", 0) == 0 && cmd.back() == '\'');
    if (const char* dump = std::getenv("ORCHARD_DRAG_OUT_DUMP_JXA")) std::ofstream(dump, std::ios::binary) << jxa;

    CHECK(sh_single_quote("a b") == "'a b'");
    CHECK(sh_single_quote("it's") == "'it'\\''s'");
    CHECK(sh_single_quote("$(x)`y`") == "'$(x)`y`'");

    std::string dec;
    CHECK(percent_decode("a%20b%2Fc", dec) && dec == "a b/c");
    CHECK(!percent_decode("a%2", dec) && !percent_decode("%zz", dec));

    // ---------------------------------------------------------------- the reply
    {
        const std::string out =
            "2026-12-06 osascript[1:2] some warning\n"
            "ORCHARDDRAG 1\r\n"
            "C 42\n"
            "H %2FUsers%2Forchard\n"
            "F f 12 " + enc("/Users/orchard/Desktop/a b.txt") + "\n"
            "F d 0 " + enc("/Users/orchard/Desktop/Folder") + "\n"
            "F x 3 " + enc("/Users/orchard/odd") + "\n"
            "F f 12 relative%2Fpath\n"            // not absolute: dropped
            "F f -1 %2Fa\n"                       // bad size: dropped
            "F f 7 %2Fa%00b\n"                    // NUL: dropped
            "F f 9 " + enc("/Users/orchard/Desktop/END\nF f 1 /etc/passwd") + "\n"   // a forged line stays one path
            "garbage line\n"
            "T 3\n"
            "END\n";
        const DragReply r = parse_drag_reply(out);
        CHECK(r.complete && r.change_count == 42 && r.home == "/Users/orchard");
        CHECK(r.items.size() == 4);
        if (r.items.size() == 4) {
            CHECK(r.items[0].kind == 'f' && r.items[0].size == 12 && r.items[0].path == "/Users/orchard/Desktop/a b.txt");
            CHECK(r.items[1].kind == 'd');
            CHECK(r.items[2].kind == 'o');
            CHECK(r.items[3].path == "/Users/orchard/Desktop/END\nF f 1 /etc/passwd");
        }
        CHECK(r.truncated == 3 + 3);
    }
    CHECK(!parse_drag_reply("ORCHARDDRAG 1\nC 1\nF f 1 %2Fa\n").complete);          // no END
    CHECK(parse_drag_reply("ORCHARDDRAG 1\nC 1\nF f 1 %2Fa\n").items.empty());
    CHECK(!parse_drag_reply("ORCHARDDRAG 1\nH %2Fx\nEND\n").complete);              // no count
    CHECK(!parse_drag_reply("C 1\nEND\n").complete);                              // no header
    CHECK(parse_drag_reply("ORCHARDDRAG 1\nC 18446744073709551615\nEND\n").change_count == -1);
    {
        std::string many = "ORCHARDDRAG 1\nC 1\nH %2FUsers%2Forchard\n";
        for (int i = 0; i < 300; ++i) many += "F f 1 %2Fx" + std::to_string(i) + "\n";
        many += "F f 1 %2F" + std::string(kMaxDragReplyLine, 'a') + "\nEND\n";
        const DragReply r = parse_drag_reply(many);
        CHECK(r.complete && r.items.size() == kMaxDragReplyItems && r.truncated == 300 - kMaxDragReplyItems + 1);
    }

    // ---------------------------------------------------------------- paths and names
    CHECK(windows_path_of_guest("/Users/orchard/Windows/C/Users/me/a.txt", "/Users/orchard") == L"C:\\Users\\me\\a.txt");
    CHECK(windows_path_of_guest("/Users/orchard/Windows/d/x.bin", "/Users/orchard") == L"D:\\x.bin");
    CHECK(windows_path_of_guest(utf8(L"/Users/orchard/Windows/C/\u65e5\u672c/\u00e9.txt"), "/Users/orchard") == L"C:\\\u65e5\u672c\\\u00e9.txt");
    for (const char* bad : {"/Users/orchard/Windows/C", "/Users/orchard/Windows/C/", "/Users/orchard/Windows/C/a/../../x", "/Users/orchard/Windows/C/a/./x",
                            "/Users/orchard/Windows/C/a:b", "/Users/orchard/Windows/C/a.txt:$DATA", "/Users/orchard/Windows/C//x",
                            "/Users/orchard/Windows/C/nul", "/Users/orchard/Windows/C/x\\..\\y", "/Users/orchard/Windows/CC/a",
                            "/Users/orchard/Windows/1/a", "/Users/orchard/WindowsX/C/a", "/Users/other/Windows/C/a", "/Users/orchard/Desktop/a",
                            "/Users/orchard/Windows/C/a/b."})
        CHECK(windows_path_of_guest(bad, "/Users/orchard").empty());
    CHECK(windows_path_of_guest("/Users/orchard/Windows/C/a", "").empty() && windows_path_of_guest("/Users/orchard/Windows/C/a", "/Users/orchard/").empty());

    CHECK(drag_out_file_name("/Users/orchard/a b.txt") == L"a b.txt");
    CHECK(drag_out_file_name("/x/a:b?<c>|\"d*.txt") == L"a_b__c___d_.txt");
    CHECK(drag_out_file_name("/x/name. . ") == L"name");
    CHECK(drag_out_file_name("/x/CON.txt") == L"_CON.txt");
    CHECK(drag_out_file_name("/x/nul") == L"_nul");
    CHECK(drag_out_file_name("/x/com1.log") == L"_com1.log");
    CHECK(drag_out_file_name("/x/...").empty() && drag_out_file_name("/x/..").empty() && drag_out_file_name("/").empty());
    CHECK(drag_out_file_name("/x/a\x01" "b") == L"a_b");
    CHECK(drag_out_file_name(utf8(L"/x/\u65e5\u672c.txt")) == L"\u65e5\u672c.txt");
    CHECK(drag_out_file_name("/x/dir/") == L"dir");
    {
        const std::wstring n = drag_out_file_name("/x/" + std::string(300, 'a') + ".pdf");
        CHECK(n.size() <= 180 && n.size() > 100 && n.substr(n.size() - 4) == L".pdf");
        std::wstring emoji;
        for (int i = 0; i < 150; ++i) emoji += L"\U0001F600";
        const std::wstring e = drag_out_file_name("/x/" + utf8(emoji));
        CHECK(!e.empty() && e.size() <= 180 && !(e.back() >= 0xD800 && e.back() <= 0xDBFF));   // no half pair
    }

    // ---------------------------------------------------------------- scratch files
    const fs::path scratch = fs::path(ORCHARD_TEST_SCRATCH);
    std::error_code ec;
    fs::remove_all(scratch, ec);
    fs::create_directories(scratch / "share" / "sub", ec);
    fs::create_directories(scratch / "private", ec);
    fs::create_directories(scratch / "root", ec);
    std::ofstream(scratch / "share" / "a.txt") << "shared a";
    std::ofstream(scratch / "share" / "sub" / "b.txt") << "shared b";
    std::ofstream(scratch / "private" / "secret.txt") << "secret";
    const std::wstring share_dir = fs::canonical(scratch / "share").wstring();
    const std::wstring private_dir = fs::canonical(scratch / "private").wstring();
    auto shared = [&](const std::wstring& p) -> std::wstring {
        return p.size() > share_dir.size() && same_path(p.substr(0, share_dir.size()), share_dir) && p[share_dir.size()] == L'\\' ? p : std::wstring();
    };

    // ---------------------------------------------------------------- the plan
    {
        DragReply r;
        r.complete = true;
        r.change_count = 1;
        r.home = "/Users/orchard";
        r.truncated = 1;
        r.items = {
            {guest_of(share_dir + L"\\a.txt"), 'f', 8},             // in place
            {guest_of(share_dir + L"\\sub\\b.txt"), 'f', 8},        // in place
            {guest_of(private_dir + L"\\secret.txt"), 'f', 6},      // on ~/Windows, not shared
            {guest_of(share_dir + L"\\missing.txt"), 'f', 1},       // shared, not there
            {guest_of(share_dir + L"\\sub"), 'f', 0},               // macOS says file, Windows has a folder
            {"/Users/orchard/Desktop/Folder", 'd', 0},
            {"/Users/orchard/Desktop/pipe", 'o', 0},
            {"/Users/orchard/Desktop/Report.pdf", 'f', 100},             // copied
            {"/Users/orchard/Documents/report.PDF", 'f', 100},           // copied, renamed
            {"/Users/orchard/Desktop/big.iso", 'f', 2000},               // over the copy limit
            {"/Users/orchard/Desktop/two\nlines", 'f', 1},
            {"/Users/orchard/Desktop/c.txt", 'f', 1},
            {"/Users/orchard/Desktop/d.txt", 'f', 1},                    // over the file count
        };
        DragLimits lim;
        lim.max_files = 5;
        lim.max_copy_bytes = 1000;
        const DragPlan p = plan_drag_out(r, shared, lim);
        CHECK(p.files.size() == 5);
        if (p.files.size() == 5) {
            CHECK(p.files[0].direct && p.files[0].windows_path == share_dir + L"\\a.txt");
            CHECK(p.files[1].direct && p.files[1].windows_path == share_dir + L"\\sub\\b.txt");
            CHECK(!p.files[2].direct && p.files[2].name == L"Report.pdf" && p.files[2].guest_path == "/Users/orchard/Desktop/Report.pdf");
            CHECK(!p.files[3].direct && p.files[3].name == L"report (2).PDF");
            CHECK(!p.files[4].direct && p.files[4].name == L"c.txt");
        }
        CHECK(p.copy_bytes == 201);
        CHECK(p.skipped.size() == 1 /*truncated*/ + 7 + 1 /*d.txt*/);
        // Sharing off: nothing on ~/Windows is offered.
        const DragPlan off = plan_drag_out(r, {}, lim);
        CHECK(off.files.size() == 4 && !off.files[0].direct && off.files[0].name == L"Report.pdf");
        // An incomplete reply plans nothing.
        DragReply bad = r;
        bad.complete = false;
        CHECK(plan_drag_out(bad, shared, lim).files.empty());
    }

    // ---------------------------------------------------------------- staging folders
    {
        const std::string root = (scratch / "root").string();
        CHECK(drag_out_staging_root(root) == root + "\\cache\\dragout");
        const std::string a = new_drag_out_staging(root), b = new_drag_out_staging(root);
        CHECK(!a.empty() && !b.empty() && a != b && fs::is_directory(a));
        CHECK(fs::path(a).filename().string().size() == 16);
        std::ofstream(fs::path(a) / "x.txt") << "x";
        const fs::path keep_foreign = fs::path(drag_out_staging_root(root)) / "not-ours";
        fs::create_directories(keep_foreign, ec);
        const auto old = fs::file_time_type::clock::now() - std::chrono::hours(48);
        fs::last_write_time(a, old, ec);
        CHECK(!ec);
        fs::last_write_time(keep_foreign, old, ec);
        CHECK(clean_drag_out_staging(root, std::chrono::hours(24)) == 1);
        CHECK(!fs::exists(a) && fs::exists(b) && fs::exists(keep_foreign));
        CHECK(clean_drag_out_staging((scratch / "nowhere").string(), std::chrono::hours(24)) == 0);
    }

    // ---------------------------------------------------------------- the controller
    {
        const std::string root = (scratch / "root").string();
        std::mutex m;
        int64_t count = 5;
        std::vector<std::string> items;   // "F ..." lines
        std::vector<std::string> commands;
        std::vector<std::wstring> dragged;
        std::vector<std::pair<int, int>> cancels;
        std::atomic<int> drags{0}, queries{0};
        auto reply = [&] {
            std::lock_guard<std::mutex> lk(m);
            std::string s = "ORCHARDDRAG 1\nC " + std::to_string(count) + "\nH %2FUsers%2Forchard\n";
            for (auto& i : items) s += i + "\n";
            return s + "END\n";
        };
        DragOutController::Hooks h;
        h.quick = [&](const std::string& c, std::string* out, uint32_t) {
            { std::lock_guard<std::mutex> lk(m); commands.push_back(c); }
            if (c == drag_pasteboard_command()) { ++queries; if (out) *out = reply(); return 0; }
            if (c.find("ln -s") != std::string::npos) { if (out) *out = "ORCHARD_LINKED\n"; return 0; }
            if (out) out->clear();
            return 0;
        };
        const std::string src = (scratch / "mac-file.txt").string();
        std::ofstream(src, std::ios::binary) << "from mac";
        std::atomic<int> fetches{0};
        h.fetch_command = [&](const std::string& remote) {
            ++fetches;
            CHECK(remote.rfind("Library/Caches/Orchard/dragout/", 0) == 0);
            return "cmd.exe /c type \"" + src + "\"";
        };
        h.shared_path = shared;
        h.cancel_guest_drag = [&](int x, int y) { std::lock_guard<std::mutex> lk(m); cancels.push_back({x, y}); };
        h.host_drag = [&](uint64_t, std::vector<std::wstring> files, std::function<bool()> start, std::function<void(bool, bool)> done) {
            const bool s = start();
            { std::lock_guard<std::mutex> lk(m); dragged = files; }
            done(s, s);
            ++drags;
            return true;
        };
        DragOutController c(root, h);
        CHECK(wait_for([&] { return c.baseline() == 5; }));

        // A press whose gesture is no drag (count unchanged): nothing happens.
        CHECK(!c.on_left_button(7, true, 10, 10));
        c.on_pointer_left(7);
        CHECK(wait_for([&] { return queries.load() == 2; }));
        Sleep(50);
        CHECK(drags.load() == 0);
        CHECK(!c.on_left_button(7, false, 300, 10));   // moved: read again
        CHECK(wait_for([&] { return queries.load() == 3 && c.baseline() == 5; }));

        // A Finder drag: one shared file in place, one copied from the Mac disk.
        {
            std::lock_guard<std::mutex> lk(m);
            count = 6;
            items = {"F f 8 " + enc(guest_of(share_dir + L"\\a.txt")), "F f 9 " + enc("/Users/orchard/Desktop/it's here.txt"),
                     "F f 6 " + enc(guest_of(private_dir + L"\\secret.txt"))};
        }
        CHECK(!c.on_left_button(7, true, 20, 30));
        c.on_pointer_left(7);
        c.on_pointer_left(7);   // once per press
        CHECK(wait_for([&] { return drags.load() == 1; }));
        {
            std::lock_guard<std::mutex> lk(m);
            CHECK(cancels.size() == 1 && cancels[0] == std::make_pair(20, 30));
            CHECK(dragged.size() == 2);
            if (dragged.size() == 2) {
                CHECK(dragged[0] == share_dir + L"\\a.txt");
                CHECK(fs::path(dragged[1]).filename() == L"it's here.txt" && fs::exists(dragged[1]));
                std::ifstream in(dragged[1], std::ios::binary);
                std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                CHECK(body == "from mac");
                // Mark of the Web on the copy, as a download has.
                std::ifstream zone(dragged[1] + L":Zone.Identifier", std::ios::binary);
                std::string z((std::istreambuf_iterator<char>(zone)), std::istreambuf_iterator<char>());
                CHECK(z.find("ZoneId=3") != std::string::npos);
                CHECK(fs::path(dragged[1]).parent_path().parent_path() == fs::path(drag_out_staging_root(root)));
            }
            bool linked = false, removed = false;
            for (auto& s : commands) {
                if (s.find("ln -s '/Users/orchard/Desktop/it'\\''s here.txt'") != std::string::npos) linked = true;
                if (s.find("rm -rf \"$HOME/Library/Caches/Orchard/dragout/") != std::string::npos) removed = true;
            }
            CHECK(linked && removed);
        }
        CHECK(!c.swallow_input());
        CHECK(wait_for([&] { return c.baseline() == 6; }));   // read again after the drag

        // A later rubber-band selection leaving the window: the pasteboard still holds those
        // files, but its count hasn't moved, so they aren't dragged again.
        CHECK(!c.on_left_button(7, true, 50, 50));
        c.on_pointer_left(7);
        const int q = queries.load();
        CHECK(wait_for([&] { return queries.load() == q + 1; }));
        Sleep(50);
        CHECK(drags.load() == 1);
        // The button comes up before the guest answers: no Windows drag either.
        c.on_left_button(7, false, 50, 50);
        // Another window's exit doesn't count for this press.
        CHECK(!c.on_left_button(7, true, 1, 1));
        c.on_pointer_left(8);
        c.on_left_button(7, false, 1, 1);
        Sleep(100);
        CHECK(drags.load() == 1);

        // A file picked up and put back where it was: the release is at the press point, but the
        // pointer went far meanwhile, so the count is read again and the next gesture that
        // leaves the window doesn't take those files.
        CHECK(wait_for([&] { return c.baseline() == 6; }));
        CHECK(!c.on_left_button(7, true, 40, 40));
        { std::lock_guard<std::mutex> lk(m); count = 7; }
        CHECK(!c.on_move(200, 200) && !c.on_move(40, 40));
        CHECK(!c.on_left_button(7, false, 40, 40));
        CHECK(wait_for([&] { return c.baseline() == 7; }));
        CHECK(!c.on_left_button(7, true, 40, 40));
        c.on_pointer_left(7);
        Sleep(150);
        CHECK(drags.load() == 1);
        c.on_left_button(7, false, 40, 40);

        // A release that never arrives (the window closed mid-drag): the next press doesn't
        // trust the old count.
        CHECK(wait_for([&] { return c.baseline() == 7; }));
        CHECK(!c.on_left_button(7, true, 60, 60));
        { std::lock_guard<std::mutex> lk(m); count = 8; }   // that press started a drag
        CHECK(!c.on_left_button(7, true, 60, 60));          // its release was never seen
        c.on_pointer_left(7);
        Sleep(150);
        CHECK(drags.load() == 1);
        c.on_left_button(7, false, 60, 60);
        CHECK(wait_for([&] { return c.baseline() == 8; }));
    }

    // ---------------------------------------------------------------- capped copies
    {
        const std::string big = (scratch / "big.bin").string();
        { std::ofstream o(big, std::ios::binary); o << std::string(100000, 'x'); }
        const std::wstring dst = (scratch / "copy.part").wstring();
        const int64_t later = drag_out_steady_ms() + 60000;
        CHECK(run_capped_copy("cmd.exe /c type \"" + big + "\"", dst, 200000, later, {}) == CopyResult::Ok);
        CHECK(fs::file_size(dst, ec) == 100000);
        // More than the budget arrives: stopped, nothing left on disk.
        CHECK(run_capped_copy("cmd.exe /c type \"" + big + "\"", dst, 1000, later, {}) == CopyResult::TooBig);
        CHECK(!fs::exists(dst));
        CHECK(run_capped_copy("cmd.exe /c exit 3", dst, 1000, later, {}) == CopyResult::Failed && !fs::exists(dst));
        CHECK(run_capped_copy("no-such-program-orchard.exe", dst, 1000, later, {}) == CopyResult::Failed);
        // A transfer that never ends: cut off by the deadline, or when cancelled.
        auto t0 = std::chrono::steady_clock::now();
        CHECK(run_capped_copy("ping.exe -n 30 127.0.0.1", dst, 1 << 20, drag_out_steady_ms() + 300, {}) == CopyResult::TimedOut);
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5) && !fs::exists(dst));
        t0 = std::chrono::steady_clock::now();
        CHECK(run_capped_copy("ping.exe -n 30 127.0.0.1", dst, 1 << 20, later,
                              [&] { return std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(300); }) == CopyResult::Cancelled);
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5) && !fs::exists(dst));

        const std::wstring marked = (scratch / "marked.txt").wstring();
        std::ofstream(marked) << "x";
        CHECK(mark_from_internet(marked));
        std::ifstream zone(marked + L":Zone.Identifier", std::ios::binary);
        std::string z((std::istreambuf_iterator<char>(zone)), std::istreambuf_iterator<char>());
        CHECK(z == "[ZoneTransfer]\r\nZoneId=3\r\n");
    }

    // ---------------------------------------------------------------- shutdown during a copy
    {
        const std::string root = (scratch / "root").string();
        std::atomic<bool> copying{false};
        DragOutController::Hooks h;
        std::atomic<int64_t> count{1};
        h.quick = [&](const std::string& c, std::string* out, uint32_t) {
            if (c == drag_pasteboard_command()) {
                if (out) *out = "ORCHARDDRAG 1\nC " + std::to_string(count.load()) + "\nH %2FUsers%2Forchard\nF f 1 %2FUsers%2Forchard%2Fx.bin\nEND\n";
                return 0;
            }
            if (out) *out = c.find("ln -s") != std::string::npos ? "ORCHARD_LINKED\n" : "";
            return 0;
        };
        h.fetch_command = [&](const std::string&) { copying = true; return std::string("ping.exe -n 60 127.0.0.1"); };
        std::atomic<int> drags{0};
        h.host_drag = [&](uint64_t, std::vector<std::wstring>, std::function<bool()>, std::function<void(bool, bool)>) { ++drags; return true; };
        auto c = std::make_unique<DragOutController>(root, h);
        CHECK(wait_for([&] { return c->baseline() == 1; }));
        count = 2;
        c->on_left_button(3, true, 5, 5);
        c->on_pointer_left(3);
        CHECK(wait_for([&] { return copying.load(); }));
        const auto t0 = std::chrono::steady_clock::now();
        c.reset();   // orchardd stopping mid-copy: the transfer is killed, not waited out
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3));
        CHECK(drags.load() == 0);
    }
    {
        using orchard::compositor::drop_is_own_drag;
        const std::wstring x = L"C:\\a\\x.txt", y = L"D:\\cache\\y.txt";
        const std::vector<std::wstring> offered{x, y};
        CHECK(drop_is_own_drag({L"c:\\A\\X.txt"}, offered, 100));
        CHECK(drop_is_own_drag({x, y}, offered, 9000));
        CHECK(!drop_is_own_drag({x, L"C:\\other.txt"}, offered, 100));
        CHECK(!drop_is_own_drag({x}, offered, 20000));
        CHECK(!drop_is_own_drag({}, offered, 100) && !drop_is_own_drag({x}, {}, 100));
    }

    // ---------------------------------------------------------------- the OLE data object
    {
        CHECK(SUCCEEDED(OleInitialize(nullptr)));
        const std::wstring a = share_dir + L"\\a.txt", b = share_dir + L"\\sub\\b.txt", s = private_dir + L"\\secret.txt";
        IDataObject* d = nullptr;
        CHECK(SUCCEEDED(orchard::compositor::create_file_data_object({a, b, s}, &d)) && d);
        if (d) {
            const auto got = hdrop_paths(d);
            CHECK(got.size() == 3);
            if (got.size() == 3) CHECK(same_path(got[0], a) && same_path(got[1], b) && same_path(got[2], s));
            CHECK(enumerates(d, CF_HDROP));
            // The shell's own object (Explorer's formats), not the fallback, for files in two folders.
            CHECK(enumerates(d, static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_SHELLIDLIST))));
            CHECK(preferred_effect(d) == DROPEFFECT_COPY);
            d->Release();
        }
        IDataObject* h = nullptr;
        CHECK(SUCCEEDED(orchard::compositor::make_hdrop_data_object({a, s}, &h)) && h);
        if (h) {
            const auto got = hdrop_paths(h);
            CHECK(got.size() == 2 && got[0] == a && got[1] == s);
            CHECK(enumerates(h, CF_HDROP));
            CHECK(preferred_effect(h) == DROPEFFECT_COPY);
            FORMATETC text{CF_TEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
            CHECK(h->QueryGetData(&text) == DV_E_FORMATETC);
            // What a drop target or the drag image helper sets is kept and given back.
            const CLIPFORMAT custom = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"OrchardDragOutTest"));
            FORMATETC fe{custom, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
            STGMEDIUM med{};
            med.tymed = TYMED_HGLOBAL;
            med.hGlobal = GlobalAlloc(GMEM_MOVEABLE, 8);
            if (auto* p = static_cast<char*>(GlobalLock(med.hGlobal))) { std::memcpy(p, "orchard", 8); GlobalUnlock(med.hGlobal); }
            CHECK(SUCCEEDED(h->SetData(&fe, &med, TRUE)));
            STGMEDIUM back{};
            CHECK(SUCCEEDED(h->GetData(&fe, &back)));
            if (back.hGlobal) {
                if (auto* p = static_cast<char*>(GlobalLock(back.hGlobal))) { CHECK(std::strcmp(p, "orchard") == 0); GlobalUnlock(back.hGlobal); }
                ReleaseStgMedium(&back);
            }
            CHECK(enumerates(h, custom));
            h->Release();
        }
        IDataObject* none = nullptr;
        CHECK(FAILED(orchard::compositor::make_hdrop_data_object({}, &none)) && !none);
        OleUninitialize();
    }

    fs::remove_all(scratch, ec);
    if (failures) { std::cerr << failures << " drag-out test(s) failed\n"; return 1; }
    std::cout << "drag-out tests passed\n";
    return 0;
}
