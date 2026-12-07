// What macOS can see of Windows: path validation, the share policy (chosen folders, read-only,
// junction escapes), settings and their API, and the WebDAV server itself on a loopback port,
// including the MOVE/COPY, Range and framing fixes from upstream PR #50.
#include "orchard/share_settings.hpp"
#include "orchard/webdav_server.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace fs = std::filesystem;
using namespace orchard::runtime;
namespace wd = orchard::runtime::webdav;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "Share test failed at " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

static std::string utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

static std::string read_all(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

static void write_file(const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary | std::ios::trunc) << s; }

static bool junction(const fs::path& link, const fs::path& target) {
    const std::wstring cmd = L"mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\" >nul 2>nul";
    return _wsystem(cmd.c_str()) == 0 && fs::exists(link);
}

static bool has(const std::vector<std::wstring>& v, const std::wstring& x) { return std::find(v.begin(), v.end(), x) != v.end(); }

// ---------------------------------------------------------------- a tiny HTTP client

struct Resp { int status = 0; std::string head, body; };

static std::string enc(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o.push_back(static_cast<char>(c));
        else { o.push_back('%'); o.push_back(hex[c >> 4]); o.push_back(hex[c & 15]); }
    }
    return o;
}

static Resp http(uint16_t port, const std::string& raw) {
    Resp r;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    DWORD to = 5000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) { closesocket(s); return r; }
    send(s, raw.data(), static_cast<int>(raw.size()), 0);
    std::string all;
    char buf[8192];
    for (int k; (k = recv(s, buf, sizeof(buf), 0)) > 0;) all.append(buf, static_cast<size_t>(k));
    closesocket(s);
    if (all.rfind("HTTP/1.1 ", 0) == 0) r.status = std::atoi(all.c_str() + 9);
    const size_t end = all.find("\r\n\r\n");
    r.head = all.substr(0, end);
    if (end != std::string::npos) r.body = all.substr(end + 4);
    return r;
}

struct Client {
    uint16_t port;
    std::string token;
    // URL of a Windows path ("C:\a\b" -> /<token>/C/a/b), segment by segment.
    std::string url(const std::wstring& win) const {
        std::string u = "/" + token + "/" + utf8(win.substr(0, 1));
        std::string rest = utf8(win.size() > 3 ? win.substr(3) : L"");
        std::string seg;
        for (char c : rest + "\\") {
            if (c == '\\') { if (!seg.empty()) u += "/" + enc(seg); seg.clear(); }
            else seg.push_back(c);
        }
        return u;
    }
    Resp req(const std::string& method, const std::string& target, const std::string& headers = {}, const std::string& body = {},
             bool length = true) const {
        std::string raw = method + " " + target + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n" + headers;
        if (length) raw += "Content-Length: " + std::to_string(body.size()) + "\r\n";
        return http(port, raw + "\r\n" + body);
    }
    Resp get(const std::wstring& p, const std::string& h = {}) const { return req("GET", url(p), h); }
    Resp put(const std::wstring& p, const std::string& b) const { return req("PUT", url(p), {}, b); }
    Resp del(const std::wstring& p) const { return req("DELETE", url(p)); }
    Resp mkcol(const std::wstring& p) const { return req("MKCOL", url(p)); }
    Resp propfind(const std::wstring& p, const char* depth = "1") const { return req("PROPFIND", url(p), std::string("Depth: ") + depth + "\r\n"); }
    Resp xfer(const char* m, const std::wstring& from, const std::wstring& to, const std::string& extra = {}) const {
        return req(m, url(from), "Destination: http://127.0.0.1:" + std::to_string(port) + url(to) + "\r\n" + extra);
    }
};

int main() {
    // ---------------------------------------------------------------- pure parsing
    CHECK(share_segment_ok("a.txt") && share_segment_ok("com10") && share_segment_ok("conference") && share_segment_ok("._a.txt"));
    CHECK(share_segment_ok("%2e%2e"));   // a literal name: the path is decoded exactly once
    for (const char* bad : {"", ".", "..", "...", "a.", "a ", "a:b", "a.txt::$DATA", "a\\b", "a/b", "nul", "NUL.txt", "con",
                            "Con .txt", "com1", "lpt9.log", "conin$", "a*", "a?", "a|b", "a\x01"})
        CHECK(!share_segment_ok(bad));
    // NTFS allows 255 UTF-16 units per name, whatever their UTF-8 length.
    CHECK(share_segment_ok(std::string(255, 'a')) && !share_segment_ok(std::string(256, 'a')));
    CHECK(share_segment_ok(utf8(std::wstring(255, L'中'))) && !share_segment_ok(utf8(std::wstring(256, L'中'))));
    CHECK(!share_segment_ok("\xff\xfe"));   // not UTF-8
    CHECK(path_within(L"C:\\Share\\x", L"C:\\Share") && path_within(L"c:\\share", L"C:\\Share") && path_within(L"C:\\x", L"C:\\"));
    CHECK(!path_within(L"C:\\Share2", L"C:\\Share") && !path_within(L"C:\\Sha", L"C:\\Share") && !path_within(L"D:\\Share", L"C:\\Share"));

    uint64_t n = 99;
    CHECK(wd::parse_content_length("12", n) && n == 12);
    CHECK(wd::parse_content_length("", n) && n == 0);
    CHECK(wd::parse_content_length(" 7 ", n) && n == 7);
    CHECK(!wd::parse_content_length("abc", n) && !wd::parse_content_length("-1", n) && !wd::parse_content_length("1 2", n));
    CHECK(!wd::parse_content_length("99999999999999999999999", n));
    CHECK(wd::parse_chunk_size("1a", n) && n == 26);
    CHECK(wd::parse_chunk_size("0", n) && n == 0);
    CHECK(wd::parse_chunk_size("10;name=value", n) && n == 16);
    CHECK(!wd::parse_chunk_size("", n) && !wd::parse_chunk_size("zz", n) && !wd::parse_chunk_size("1g", n));
    CHECK(!wd::parse_chunk_size("10000000000000000", n));   // 2^64: overflow

    auto range = [](const char* h, uint64_t size) { return wd::parse_byte_range(h, size); };
    CHECK(range("", 100).kind == wd::RangeKind::Whole);
    { auto r = range("bytes=0-9", 100); CHECK(r.kind == wd::RangeKind::Partial && r.from == 0 && r.to == 9); }
    { auto r = range("BYTES=50-999", 100); CHECK(r.kind == wd::RangeKind::Partial && r.from == 50 && r.to == 99); }
    { auto r = range("bytes=10-", 100); CHECK(r.kind == wd::RangeKind::Partial && r.from == 10 && r.to == 99); }
    { auto r = range("bytes=-10", 100); CHECK(r.kind == wd::RangeKind::Partial && r.from == 90 && r.to == 99); }
    { auto r = range("bytes=-500", 100); CHECK(r.kind == wd::RangeKind::Partial && r.from == 0 && r.to == 99); }
    for (const char* h : {"bytes=100-", "bytes=999999-", "bytes=100-200", "bytes=-0"})
        CHECK(range(h, 100).kind == wd::RangeKind::Unsatisfiable);
    CHECK(range("bytes=0-0", 0).kind == wd::RangeKind::Unsatisfiable);
    for (const char* h : {"bytes=50-10", "bytes=0-1,4-5", "bytes=-", "bytes=a-b", "items=0-5", "bytes=99999999999999999999999-"})
        CHECK(range(h, 100).kind == wd::RangeKind::Whole);

    std::string sub;
    CHECK(wd::token_subpath("/tok/C/x", "tok", sub) && sub == "/C/x");
    CHECK(wd::token_subpath("/tok", "tok", sub) && sub.empty());
    CHECK(wd::token_subpath("http://10.0.2.2:17422/tok/C/a%20b?q=1#f", "tok", sub) && sub == "/C/a b");
    CHECK(!wd::token_subpath("/tokX/C", "tok", sub) && !wd::token_subpath("/other/tok/C", "tok", sub));
    CHECK(!wd::token_subpath("http://evil/x/tok/C", "tok", sub));

    // ---------------------------------------------------------------- a tree to share
    wchar_t tmpw[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmpw);
    const fs::path raw_base = fs::path(tmpw) / (L"orchard-share-test-" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(raw_base, ec);
    fs::create_directories(raw_base);
    const std::wstring B = final_path_of(raw_base.wstring());
    CHECK(!B.empty());
    const fs::path base(B);
    for (auto* d : {L"rw\\sub", L"ro\\inner_rw", L"outside", L"outside2", L"Share", L"Share2", L"\u00fcn\u00ef"}) fs::create_directories(base / d);
    write_file(base / L"rw\\a.txt", "hello");
    write_file(base / L"rw\\sub\\b.txt", "bee");
    write_file(base / L"ro\\c.txt", "sea");
    write_file(base / L"outside\\secret.txt", "secret");
    write_file(base / L"outside2\\keep.txt", "keep");
    write_file(base / L"Share2\\f.txt", "f");
    write_file(base / L"\u00fcn\u00ef\\u.txt", "unicode");
    const bool links = junction(base / L"rw\\esc", base / L"outside") && junction(base / L"rw\\toro", base / L"ro");
    CHECK(links);

    ShareSettings settings;
    settings.mode = ShareMode::Folders;
    settings.folders = {{B + L"\\rw", false}, {B + L"\\ro", true}, {B + L"\\ro\\inner_rw", false}, {B + L"\\Share", false},
                        {B + L"\\\u00fcn\u00ef", true}, {B + L"\\missing", false}};
    const SharePolicy pol(settings);
    std::wstring res;
    CHECK(pol.access(B + L"\\rw\\a.txt", &res) == ShareAccess::ReadWrite && res == B + L"\\rw\\a.txt");
    CHECK(pol.access(B + L"\\RW\\A.TXT", &res) == ShareAccess::ReadWrite && res == B + L"\\rw\\A.TXT");   // folder canonical, name as asked
    CHECK(pol.access(B + L"\\rw\\new.txt", &res) == ShareAccess::ReadWrite && res == B + L"\\rw\\new.txt");
    CHECK(pol.access(B + L"\\rw\\no\\such\\file", &res) == ShareAccess::ReadWrite);
    CHECK(pol.access(B + L"\\ro\\c.txt") == ShareAccess::ReadOnly);
    CHECK(pol.access(B + L"\\ro\\inner_rw\\x.txt") == ShareAccess::ReadWrite);   // the most specific folder wins
    CHECK(pol.access(B + L"\\outside\\secret.txt") == ShareAccess::Denied);
    CHECK(pol.access(B + L"\\Share2\\f.txt") == ShareAccess::Denied);           // not "inside" C:\...\Share
    CHECK(pol.access(B + L"\\\u00fcn\u00ef\\u.txt") == ShareAccess::ReadOnly);
    CHECK(pol.access(B + L"\\missing\\x") == ShareAccess::Denied);
    if (links) {
        CHECK(pol.access(B + L"\\rw\\esc\\secret.txt", &res) == ShareAccess::Denied && res == B + L"\\outside\\secret.txt");
        CHECK(pol.access(B + L"\\rw\\esc\\new.txt") == ShareAccess::Denied);
        CHECK(pol.access(B + L"\\rw\\esc", &res) == ShareAccess::Denied);
        CHECK(pol.access(B + L"\\rw\\toro", &res) == ShareAccess::ReadOnly && res == B + L"\\rw\\toro");   // the link itself
        CHECK(pol.access(B + L"\\rw\\toro\\c.txt") == ShareAccess::ReadOnly);   // read-write folder -> junction -> read-only one
        CHECK(pol.access(B + L"\\rw\\toro\\new.txt") == ShareAccess::ReadOnly);
    }
    CHECK(pol.access(B, &res) == ShareAccess::Listing && res == B);
    {
        const auto names = pol.listing(B);
        CHECK(has(names, L"rw") && has(names, L"ro") && has(names, L"Share") && has(names, L"\u00fcn\u00ef"));
        CHECK(!has(names, L"outside") && !has(names, L"Share2") && !has(names, L"missing") && !has(names, L"inner_rw"));
        CHECK(has(pol.listing(L""), B.substr(0, 1)));
        CHECK(pol.access(B.substr(0, 3)) == ShareAccess::Listing);
        CHECK(pol.listing(B.substr(0, 3)).size() == 1);
    }
    CHECK(pol.holds_protected(B) && pol.holds_protected(B + L"\\rw") && pol.holds_protected(B + L"\\ro"));
    CHECK(!pol.holds_protected(B + L"\\rw\\sub"));
    {
        // A chosen folder that isn't there yet (a USB drive, a folder made later) is kept and
        // shared once it appears.
        ShareSettings later = settings;
        later.folders.push_back({B + L"\\later", false});
        const SharePolicy lp(later);
        CHECK(lp.access(B + L"\\later") == ShareAccess::Denied && lp.access(B + L"\\later\\x.txt") == ShareAccess::Denied);
        CHECK(!has(lp.listing(B), L"later") && lp.holds_protected(B + L"\\later"));
        fs::create_directories(base / L"later");
        CHECK(lp.access(B + L"\\later\\x.txt") == ShareAccess::ReadWrite && has(lp.listing(B), L"later"));
        fs::remove(base / L"later", ec);
        // Orchard's own folder, inside a shared one: never reachable.
        const SharePolicy hp(settings, {B + L"\\rw\\sub"});
        CHECK(hp.access(B + L"\\rw\\sub\\b.txt") == ShareAccess::Denied && hp.access(B + L"\\rw\\sub") == ShareAccess::Denied);
        CHECK(hp.access(B + L"\\rw\\a.txt") == ShareAccess::ReadWrite && hp.holds_protected(B + L"\\rw"));
        CHECK(SharePolicy(settings, {B.substr(0, 3)}).access(B + L"\\rw\\a.txt") == ShareAccess::ReadWrite);   // never a whole drive
    }
    CHECK(pol.shared_path_of(B + L"\\rw\\a.txt") == B + L"\\rw\\a.txt");
    {
        std::wstring fwd = B + L"/rw/sub/b.txt";
        CHECK(pol.shared_path_of(fwd) == B + L"\\rw\\sub\\b.txt");
        CHECK(pol.shared_path_of(L"\\\\?\\" + B + L"\\ro\\c.txt") == B + L"\\ro\\c.txt");
    }
    CHECK(pol.shared_path_of(B + L"\\outside\\secret.txt").empty());
    CHECK(pol.shared_path_of(L"\\\\server\\share\\x.txt").empty());
    if (links) CHECK(pol.shared_path_of(B + L"\\rw\\esc\\secret.txt").empty());
    {
        const SharePolicy all;   // all drives: lexical hardening only, links followed as before
        CHECK(all.access(B + L"\\rw\\esc\\secret.txt", &res) == ShareAccess::ReadWrite && res == B + L"\\rw\\esc\\secret.txt");
        CHECK(all.shared_path_of(B + L"\\outside\\secret.txt") == B + L"\\outside\\secret.txt");
        ShareSettings off; off.mode = ShareMode::Off;
        CHECK(SharePolicy(off).access(B + L"\\rw\\a.txt") == ShareAccess::Denied);
        CHECK(SharePolicy(off).shared_path_of(B + L"\\rw\\a.txt").empty());
    }

    // ---------------------------------------------------------------- settings and their API
    {
        const fs::path root = base / L"orchardroot";
        fs::create_directories(root);
        const std::string r = root.string();
        ShareSettings s;
        s.mode = ShareMode::Folders;
        s.folders = {{B + L"\\\u00fcn\u00ef", true}, {B + L"\\rw", false}};
        std::string err;
        CHECK(save_share_settings(r, s, err));
        ShareSettings l = load_share_settings(r);
        CHECK(l.mode == ShareMode::Folders && l.folders.size() == 2 && l.folders[0].path == B + L"\\\u00fcn\u00ef" && l.folders[0].read_only &&
              !l.folders[1].read_only);
        CHECK(share_settings_json(l).find("\"mode\":\"folders\"") != std::string::npos);
        s.mode = ShareMode::Off;
        CHECK(save_share_settings(r, s, err) && fs::exists(root / L"runtime\\config\\share-off"));
        CHECK(load_share_settings(r).mode == ShareMode::Off);

        ShareSettings all, folders, off;
        folders.mode = ShareMode::Folders; folders.folders = {{L"C:\\A", true}};
        off.mode = ShareMode::Off;
        CHECK(share_settings_widen(off, all) && share_settings_widen(off, folders) && share_settings_widen(folders, all));
        ShareSettings all_a = folders; all_a.mode = ShareMode::AllDrives;
        CHECK(!share_settings_widen(all_a, folders) && !share_settings_widen(all, off) && !share_settings_widen(folders, off));
        CHECK(share_settings_widen(all, folders));   // a folder new to the list is asked about in any mode
        ShareSettings rw = folders; rw.folders[0].read_only = false;
        ShareSettings more = folders; more.folders.push_back({L"C:\\B", true});
        CHECK(share_settings_widen(folders, rw) && !share_settings_widen(rw, folders) && share_settings_widen(folders, more));
        ShareSettings fewer = folders; fewer.folders.clear();
        CHECK(!share_settings_widen(folders, fewer));
        // The folder list counts in every mode: it's what "chosen folders" will share later.
        ShareSettings all_ro = folders, all_rw = rw;
        all_ro.mode = all_rw.mode = ShareMode::AllDrives;
        CHECK(share_settings_widen(all_ro, all_rw) && !share_settings_widen(all_rw, all_ro));
        ShareSettings off_ro = folders; off_ro.mode = ShareMode::Off;
        ShareSettings off_rw = off_ro; off_rw.folders[0].read_only = false;
        CHECK(share_settings_widen(off_ro, off_rw) && !share_settings_widen(off_ro, off_ro));

        // First run: a new installation shares only the given folders (unavailable or repeated ones
        // skipped); one where macOS was set up keeps all drives; decided once.
        auto forget = [&] {
            for (const wchar_t* f : {L"share-off", L"share-mode", L"share-folders", L"runtime-ready.json"})
                fs::remove(root / L"runtime\\config" / f, ec);
        };
        forget();
        CHECK(apply_default_share_settings(r, {B + L"\\rw", L"", B + L"\\not-there", B + L"\\rw"}) == ShareDefault::NewInstallFolders);
        {
            const ShareSettings d = load_share_settings(r);
            CHECK(d.mode == ShareMode::Folders && d.folders.size() == 1 && !d.folders[0].read_only);
        }
        CHECK(apply_default_share_settings(r, {}) == ShareDefault::None && load_share_settings(r).folders.size() == 1);
        forget();
        std::ofstream(root / L"runtime\\config\\runtime-ready.json") << "{}";
        CHECK(apply_default_share_settings(r, {B + L"\\rw"}) == ShareDefault::ExistingAllDrives);
        CHECK(load_share_settings(r).mode == ShareMode::AllDrives && load_share_settings(r).folders.empty());
        CHECK(apply_default_share_settings(r, {B + L"\\rw"}) == ShareDefault::None);
        forget();
        // A save cut short after share-folders (no mode yet) is decided again, not left on all drives.
        std::ofstream(root / L"runtime\\config\\share-folders") << "";
        CHECK(apply_default_share_settings(r, {B + L"\\rw"}) == ShareDefault::NewInstallFolders);
        CHECK(load_share_settings(r).mode == ShareMode::Folders);
        forget();
        CHECK(!default_share_folders().empty());

        // Start from "all drives".
        fs::remove(root / L"runtime\\config\\share-off", ec);
        fs::remove(root / L"runtime\\config\\share-mode", ec);
        fs::remove(root / L"runtime\\config\\share-folders", ec);
        std::vector<std::string> asked;
        bool answer = false;
        std::wstring picked = B + L"\\rw";
        int applied = 0;
        bool last_on = false;
        SharePolicy last_policy;
        const std::string folder = utf8(B + L"\\rw");
        {
            // Synchronous: the questions are answered before handle() returns.
            ShareController api(r, [&](const SharePolicy& p, bool on) { ++applied; last_on = on; last_policy = p; },
                                [&] { return picked; }, [&](const std::string& q) { asked.push_back(q); return answer; }, {}, false);
            CHECK(applied == 1 && last_on);   // in force from the start
            int st = 0;
            std::string body;
            auto call = [&](const char* m, const char* p, const std::string& b) { body.clear(); return api.handle(m, p, b, st, body); };
            CHECK(!call("GET", "/api/shared", "") && !call("GET", "/api/sharex/y", ""));
            CHECK(call("GET", "/api/share", "") && st == 200 && body.find("\"mode\":\"all\"") != std::string::npos &&
                  body.find("\"pending\":false") != std::string::npos);
            CHECK(call("POST", "/api/share/folders/add", "ro") && st == 200 && asked.empty());       // the person picked it
            CHECK(load_share_settings(r).folders.size() == 1 && load_share_settings(r).folders[0].read_only);
            // Still "all drives", but read-only -> read-write is wider all the same: asked.
            CHECK(call("POST", "/api/share/folders/access", "rw " + folder) && st == 403 && asked.size() == 1);
            CHECK(asked[0].find("Orchard") != std::string::npos && asked[0].find("macOS") != std::string::npos);
            CHECK(load_share_settings(r).folders[0].read_only && api.settings().folders[0].read_only);
            CHECK(call("POST", "/api/share/mode", "folders") && st == 200 && asked.size() == 1);        // narrower: no question
            CHECK(last_policy.mode() == ShareMode::Folders && last_policy.access(B + L"\\rw\\a.txt") == ShareAccess::ReadOnly);
            answer = true;
            CHECK(call("POST", "/api/share/folders/access", "rw " + folder) && st == 200 && !load_share_settings(r).folders[0].read_only);
            CHECK(last_policy.access(B + L"\\rw\\a.txt") == ShareAccess::ReadWrite);
            answer = false;
            CHECK(call("POST", "/api/share/mode", "all") && st == 403 && load_share_settings(r).mode == ShareMode::Folders);
            CHECK(call("POST", "/api/share", "off") && st == 200 && load_share_settings(r).mode == ShareMode::Off && !last_on);
            CHECK(call("POST", "/api/share", "on") && st == 403 && load_share_settings(r).mode == ShareMode::Off);
            answer = true;
            CHECK(call("POST", "/api/share", "on") && st == 200 && load_share_settings(r).mode == ShareMode::Folders && last_on);   // the mode it had
            // What was applied is the baseline, not the files: settings changed behind orchardd's back
            // don't make "all drives" look like no change.
            answer = false;
            {
                ShareSettings planted = api.settings();
                planted.mode = ShareMode::AllDrives;
                std::string perr;
                CHECK(save_share_settings(r, planted, perr));
            }
            const size_t before = asked.size();
            CHECK(call("POST", "/api/share/mode", "all") && st == 403 && asked.size() == before + 1);
            CHECK(api.settings().mode == ShareMode::Folders && last_policy.mode() == ShareMode::Folders);
            CHECK(call("POST", "/api/share/folders/access", "ro " + folder) && st == 200 && load_share_settings(r).mode == ShareMode::Folders);
            // Orchard's own folder is never shared: not picked, and hidden inside a folder that is.
            fs::create_directories(root / L"runtime\\config");
            picked = (root / L"runtime").wstring();
            CHECK(call("POST", "/api/share/folders/add", "rw") && st == 400 && body.find("own folder") != std::string::npos);
            picked = B;
            CHECK(call("POST", "/api/share/folders/add", "rw") && st == 200);
            CHECK(last_policy.access(B + L"\\orchardroot\\runtime\\config\\share-folders") == ShareAccess::Denied);
            CHECK(last_policy.access(B + L"\\orchardroot") == ShareAccess::Denied && last_policy.holds_protected(B + L"\\orchardroot"));
            CHECK(last_policy.access(B + L"\\outside\\secret.txt") == ShareAccess::ReadWrite);
            CHECK(call("POST", "/api/share/folders/remove", utf8(B)) && st == 200);
            picked = L"\\\\server\\share";
            CHECK(call("POST", "/api/share/folders/add", "rw") && st == 400);
            picked = B + L"\\missing";
            CHECK(call("POST", "/api/share/folders/add", "rw") && st == 400);
            picked.clear();
            CHECK(call("POST", "/api/share/folders/add", "rw") && st == 200 && body.find("cancelled") != std::string::npos);
            CHECK(call("POST", "/api/share/folders/add", "C:\\Windows") && st == 400);   // never a path from the request
            CHECK(call("POST", "/api/share/folders/remove", folder) && st == 200 && load_share_settings(r).folders.empty());
            CHECK(call("POST", "/api/share/folders/remove", folder) && st == 404);
            CHECK(call("POST", "/api/share/mode", "everything") && st == 400);
            CHECK(applied >= 8);
        }
        {
            // Asynchronous, as in orchardd: handle() answers at once while the question is open, and
            // there is only ever one question.
            HANDLE go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            int questions = 0;
            bool yes = true;
            ShareController api(r, nullptr, [&] { return B + L"\\rw"; },
                                [&](const std::string&) { ++questions; WaitForSingleObject(go, 10000); return yes; });
            int st = 0;
            std::string body;
            auto call = [&](const char* m, const char* p, const std::string& b) { body.clear(); return api.handle(m, p, b, st, body); };
            CHECK(api.settings().mode == ShareMode::Folders);
            CHECK(call("POST", "/api/share/mode", "all") && st == 202 && body.find("\"pending\":true") != std::string::npos);
            CHECK(api.pending());
            CHECK(call("POST", "/api/share/folders/add", "rw") && st == 409);   // another question: not now
            CHECK(call("POST", "/api/share/mode", "all") && st == 409);
            CHECK(call("GET", "/api/share", "") && st == 200 && body.find("\"pending\":true") != std::string::npos);
            CHECK(call("POST", "/api/share", "off") && st == 200 && api.settings().mode == ShareMode::Off);   // narrower: at once
            SetEvent(go);
            api.wait_idle();
            CHECK(!api.pending() && questions == 1 && api.settings().mode == ShareMode::AllDrives);
            CHECK(load_share_settings(r).mode == ShareMode::AllDrives);
            CHECK(call("GET", "/api/share", "") && body.find("\"pending\":false") != std::string::npos &&
                  body.find("\"message\":\"\"") != std::string::npos);
            yes = false;
            CHECK(call("POST", "/api/share/folders/add", "rw") && st == 202);   // the picker is the consent
            api.wait_idle();
            CHECK(api.settings().folders.size() == 1 && !api.settings().folders[0].read_only);
            CHECK(call("POST", "/api/share/folders/access", "ro " + folder) && st == 200);
            CHECK(call("POST", "/api/share/folders/access", "rw " + folder) && st == 202);
            api.wait_idle();
            CHECK(questions == 2 && api.settings().folders[0].read_only);
            CHECK(call("GET", "/api/share", "") && body.find("\"message\":\"Not changed.\"") != std::string::npos);
            CloseHandle(go);
        }
    }

    // ---------------------------------------------------------------- the server
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    const std::string token = "0123456789abcdef0123456789abcdef";
    WebDavServer server(0, token);
    std::string serr;
    CHECK(server.start(serr));
    CHECK(server.port() != 0);
    server.set_policy(pol);
    const Client c{server.port(), token};

    // Reads, and what isn't shared.
    { auto r = c.get(B + L"\\rw\\a.txt"); CHECK(r.status == 200 && r.body == "hello"); }
    CHECK(c.get(B + L"\\ro\\c.txt").body == "sea");
    CHECK(c.get(B + L"\\outside\\secret.txt").status == 404);
    CHECK(c.get(B + L"\\Share2\\f.txt").status == 404);
    if (links) CHECK(c.get(B + L"\\rw\\esc\\secret.txt").status == 404);
    CHECK(server.shared_path_of(B + L"\\rw\\a.txt") == B + L"\\rw\\a.txt");

    // Traversal in every spelling stays out.
    const std::string rw = c.url(B + L"\\rw");
    for (const std::string& evil : {rw + "/../outside/secret.txt", rw + "/%2e%2e/outside/secret.txt", rw + "/%2E%2E%2Foutside%2Fsecret.txt",
                                    rw + "/..%5Coutside%5Csecret.txt", rw + "/a.txt%3A%3A%24DATA", rw + "/a.txt:x", rw + "/NUL",
                                    rw + "/a.txt.", "/" + token + "/%5C%5C%3F%5CC%3A%5CWindows", "/" + token + "/C:/Windows",
                                    "/" + token + "x/" + rw.substr(token.size() + 2)})
        CHECK(c.req("GET", evil).status == 404);
    CHECK(c.req("PUT", rw + "/%2e%2e/outside/evil.txt", {}, "x").status == 404);
    CHECK(!fs::exists(base / L"outside\\evil.txt"));

    // Listing-only folders show just the way down.
    {
        auto r = c.propfind(B);
        CHECK(r.status == 207 && r.body.find("/rw/") != std::string::npos && r.body.find("/ro/") != std::string::npos);
        CHECK(r.body.find("outside") == std::string::npos && r.body.find("Share2") == std::string::npos);
        CHECK(c.get(B).status == 200);
        CHECK(c.put(B + L"\\new.txt", "x").status == 403 && !fs::exists(base / L"new.txt"));
        auto rr = c.req("PROPFIND", "/" + token + "/", "Depth: 1\r\n");
        CHECK(rr.status == 207 && rr.body.find("/" + token + "/" + utf8(B.substr(0, 1)) + "/") != std::string::npos);
        auto inner = c.propfind(B + L"\\rw");
        CHECK(inner.body.find("a.txt") != std::string::npos && inner.body.find("/sub/") != std::string::npos);
        if (links) CHECK(inner.body.find("/esc") == std::string::npos && inner.body.find("/toro/") != std::string::npos);
    }

    // Read-only: every write method is refused and nothing changes.
    {
        const std::wstring ro = B + L"\\ro";
        CHECK(c.put(ro + L"\\new.txt", "x").status == 403 && !fs::exists(base / L"ro\\new.txt"));
        CHECK(c.put(ro + L"\\c.txt", "overwritten").status == 403 && read_all(base / L"ro\\c.txt") == "sea");
        CHECK(c.del(ro + L"\\c.txt").status == 403 && fs::exists(base / L"ro\\c.txt"));
        CHECK(c.mkcol(ro + L"\\d").status == 403 && !fs::exists(base / L"ro\\d"));
        CHECK(c.req("PROPPATCH", c.url(ro + L"\\c.txt"), {}, "<x/>").status == 403);
        CHECK(c.req("LOCK", c.url(ro + L"\\locked.txt")).status == 403 && !fs::exists(base / L"ro\\locked.txt"));
        CHECK(c.req("LOCK", c.url(ro + L"\\c.txt")).status == 200);   // advisory, changes nothing
        CHECK(c.xfer("MOVE", ro + L"\\c.txt", B + L"\\rw\\c.txt").status == 403 && fs::exists(base / L"ro\\c.txt"));
        CHECK(c.xfer("COPY", B + L"\\rw\\a.txt", ro + L"\\a.txt").status == 403 && !fs::exists(base / L"ro\\a.txt"));
        CHECK(c.xfer("MOVE", B + L"\\rw\\a.txt", ro + L"\\a.txt").status == 403 && fs::exists(base / L"rw\\a.txt"));
        CHECK(c.xfer("COPY", ro + L"\\c.txt", B + L"\\rw\\c_copy.txt").status == 201 && read_all(base / L"rw\\c_copy.txt") == "sea");
        if (links) CHECK(c.put(B + L"\\rw\\toro\\new.txt", "x").status == 403 && !fs::exists(base / L"ro\\new.txt"));
        CHECK(c.put(ro + L"\\inner_rw\\ok.txt", "ok").status == 201 && read_all(base / L"ro\\inner_rw\\ok.txt") == "ok");
        // macOS's AppleDouble files still work there: they never reach the disk.
        CHECK(c.put(ro + L"\\._c.txt", "meta").status == 201 && !fs::exists(base / L"ro\\._c.txt"));
        CHECK(c.get(ro + L"\\._c.txt").body == "meta");
        CHECK(c.put(B + L"\\outside\\._x", "m").status == 403);
    }

    // Chosen folders themselves can't be deleted or moved away; links are deleted as links.
    {
        CHECK(c.del(B + L"\\rw").status == 403 && fs::exists(base / L"rw\\a.txt"));
        CHECK(c.del(B).status == 403);
        CHECK(c.xfer("MOVE", B + L"\\ro\\inner_rw", B + L"\\rw\\moved").status == 403);   // a chosen folder itself
        if (links) {
            fs::create_directories(base / L"rw\\deljunc");
            // A link inside the share is deleted as a link; a link to a read-only folder can't be.
            fs::create_directories(base / L"rw\\sub2");
            write_file(base / L"rw\\sub2\\k.txt", "k");
            CHECK(junction(base / L"rw\\lnk", base / L"rw\\sub2"));
            CHECK(c.del(B + L"\\rw\\lnk").status == 204 && !fs::exists(base / L"rw\\lnk") && read_all(base / L"rw\\sub2\\k.txt") == "k");
            CHECK(c.del(B + L"\\rw\\toro").status == 403 && fs::exists(base / L"rw\\toro\\c.txt"));
            CHECK(junction(base / L"rw\\deljunc\\link", base / L"outside2"));
            CHECK(c.del(B + L"\\rw\\deljunc").status == 204);
            CHECK(!fs::exists(base / L"rw\\deljunc") && read_all(base / L"outside2\\keep.txt") == "keep");
            // COPY of a tree with a link out of the share doesn't copy what it points to.
            fs::create_directories(base / L"rw\\copysrc");
            write_file(base / L"rw\\copysrc\\mine.txt", "mine");
            CHECK(junction(base / L"rw\\copysrc\\link", base / L"outside"));
            CHECK(c.xfer("COPY", B + L"\\rw\\copysrc", B + L"\\rw\\copydst").status == 201);
            CHECK(read_all(base / L"rw\\copydst\\mine.txt") == "mine" && !fs::exists(base / L"rw\\copydst\\link"));
            CHECK(!fs::exists(base / L"rw\\copydst\\link\\secret.txt"));
        }
    }

    // MOVE / COPY no longer lose data (#50).
    {
        const std::wstring d = B + L"\\rw";
        write_file(base / L"rw\\case.txt", "case");
        CHECK(c.xfer("MOVE", d + L"\\case.txt", d + L"\\CASE.txt").status / 100 == 2);
        CHECK(read_all(base / L"rw\\CASE.txt") == "case" && final_path_of(B + L"\\rw\\case.txt") == B + L"\\rw\\CASE.txt");
        CHECK(c.xfer("COPY", d + L"\\a.txt", d + L"\\a.txt").status == 403 && read_all(base / L"rw\\a.txt") == "hello");
        CHECK(c.xfer("MOVE", d + L"\\a.txt", d + L"\\A.TXT", "Overwrite: T\r\n").status / 100 == 2 && read_all(base / L"rw\\A.TXT") == "hello");
        CHECK(c.xfer("MOVE", d + L"\\sub", d + L"\\sub\\inner").status == 403 && fs::exists(base / L"rw\\sub\\b.txt"));
        CHECK(c.xfer("COPY", d + L"\\sub", d + L"\\sub\\inner").status == 403 && !fs::exists(base / L"rw\\sub\\inner"));
        write_file(base / L"rw\\src.txt", "new");
        write_file(base / L"rw\\dst.txt", "old");
        CHECK(c.xfer("MOVE", d + L"\\src.txt", d + L"\\dst.txt", "Overwrite: F\r\n").status == 412 && read_all(base / L"rw\\dst.txt") == "old");
        CHECK(c.xfer("MOVE", d + L"\\src.txt", d + L"\\dst.txt").status == 204);
        CHECK(read_all(base / L"rw\\dst.txt") == "new" && !fs::exists(base / L"rw\\src.txt"));
        CHECK(c.xfer("COPY", d + L"\\sub", d + L"\\nodir\\sub").status == 409);   // missing parent
        // A folder replacing a folder: the old one goes only once the new one is complete.
        fs::create_directories(base / L"rw\\olddir");
        write_file(base / L"rw\\olddir\\o.txt", "o");
        CHECK(c.xfer("COPY", d + L"\\sub", d + L"\\olddir").status == 204);
        CHECK(read_all(base / L"rw\\olddir\\b.txt") == "bee" && !fs::exists(base / L"rw\\olddir\\o.txt") && read_all(base / L"rw\\sub\\b.txt") == "bee");
        bool leftovers = false;
        for (auto& e : fs::directory_iterator(base / L"rw")) leftovers |= e.path().filename().wstring().find(L".orchard-replaced-") != std::wstring::npos;
        CHECK(!leftovers);
        // Into another chosen folder, across a "share" boundary (same volume here).
        CHECK(c.xfer("MOVE", d + L"\\dst.txt", B + L"\\Share\\dst.txt").status == 201 && read_all(base / L"Share\\dst.txt") == "new");
    }

    // Overwrite never replaces a chosen folder, or a folder holding one (a read-only folder
    // inside a read-write one), or Orchard's own folder: the old one would be set aside and deleted.
    {
        ShareSettings nested = settings;
        nested.folders.push_back({B + L"\\rw\\proj\\archive", true});
        fs::create_directories(base / L"rw\\proj\\archive");
        fs::create_directories(base / L"rw\\orchard\\runtime");
        write_file(base / L"rw\\proj\\archive\\keep.txt", "keep");
        write_file(base / L"rw\\orchard\\runtime\\disk.img", "disk");
        server.set_policy(SharePolicy(nested, {B + L"\\rw\\orchard"}));
        const std::wstring d = B + L"\\rw";
        for (const char* m : {"COPY", "MOVE"}) {
            CHECK(c.xfer(m, d + L"\\sub", d + L"\\proj", "Overwrite: T\r\n").status == 403);
            CHECK(c.xfer(m, d + L"\\sub", d + L"\\proj\\archive", "Overwrite: T\r\n").status == 403);
            CHECK(c.xfer(m, d + L"\\sub", B + L"\\Share", "Overwrite: T\r\n").status == 403);
            CHECK(c.xfer(m, d + L"\\sub", d + L"\\orchard", "Overwrite: T\r\n").status == 403);
        }
        CHECK(read_all(base / L"rw\\proj\\archive\\keep.txt") == "keep" && read_all(base / L"Share\\dst.txt") == "new");
        CHECK(read_all(base / L"rw\\sub\\b.txt") == "bee" && read_all(base / L"rw\\orchard\\runtime\\disk.img") == "disk");
        bool leftovers = false;
        for (auto& e : fs::recursive_directory_iterator(base / L"rw\\proj")) leftovers |= e.path().filename().wstring().find(L".orchard-replaced-") != std::wstring::npos;
        CHECK(!leftovers);
        // Orchard's own folder: not readable, writable, deletable or movable, even inside a shared one.
        CHECK(c.get(d + L"\\orchard\\runtime\\disk.img").status == 404);
        CHECK(c.put(d + L"\\orchard\\runtime\\disk.img", "x").status == 403 && read_all(base / L"rw\\orchard\\runtime\\disk.img") == "disk");
        CHECK(c.del(d + L"\\orchard").status == 403 && c.xfer("MOVE", d + L"\\orchard", d + L"\\orchard2").status == 403);
        CHECK(c.propfind(d).body.find("/orchard/") == std::string::npos);
        // Replacing an ordinary folder in the same place still works.
        CHECK(c.xfer("COPY", d + L"\\sub", d + L"\\proj\\other").status == 201 && read_all(base / L"rw\\proj\\other\\b.txt") == "bee");
        CHECK(c.xfer("COPY", d + L"\\sub", d + L"\\proj\\other", "Overwrite: T\r\n").status == 204);
        server.set_policy(pol);
    }

    // Range requests (#50): never an underflowed length.
    {
        const std::wstring f = B + L"\\rw\\A.TXT";   // "hello"
        auto r = c.get(f, "Range: bytes=999999-\r\n");
        CHECK(r.status == 416 && r.head.find("Content-Range: bytes */5") != std::string::npos && r.body.empty());
        r = c.get(f, "Range: bytes=1-2\r\n");
        CHECK(r.status == 206 && r.body == "el" && r.head.find("Content-Range: bytes 1-2/5") != std::string::npos);
        r = c.get(f, "Range: bytes=-3\r\n");
        CHECK(r.status == 206 && r.body == "llo");
        r = c.get(f, "Range: bytes=3-1\r\n");
        CHECK(r.status == 200 && r.body == "hello");
        r = c.req("HEAD", c.url(f), "Range: bytes=5-\r\n");
        CHECK(r.status == 416);
    }

    // Framing (#50): a bad length or chunk is an error, not an empty body.
    {
        auto r = c.req("PUT", c.url(B + L"\\rw\\len.txt"), "Content-Length: abc\r\n", "data", false);
        CHECK(r.status == 400 && !fs::exists(base / L"rw\\len.txt"));
        r = c.req("PUT", c.url(B + L"\\rw\\chunk.txt"), "Transfer-Encoding: chunked\r\n", "zz\r\ndata\r\n0\r\n\r\n", false);
        CHECK(r.status == 0);   // connection dropped, nothing acknowledged
        r = c.req("PUT", c.url(B + L"\\rw\\chunk2.txt"), "Transfer-Encoding: chunked\r\n", "4\r\ndataXX0\r\n\r\n", false);
        CHECK(r.status == 0);
        r = c.req("PUT", c.url(B + L"\\rw\\chunk3.txt"), "Transfer-Encoding: chunked\r\n", "4;x=y\r\ndata\r\n2\r\nok\r\n0\r\n\r\n", false);
        CHECK(r.status == 201 && read_all(base / L"rw\\chunk3.txt") == "dataok");
    }

    // All drives: as before, links followed; off: nothing.
    {
        server.set_policy(SharePolicy());
        if (links) CHECK(c.get(B + L"\\rw\\esc\\secret.txt").body == "secret");
        CHECK(c.get(B + L"\\outside\\secret.txt").status == 200);
        CHECK(c.get(B + L"\\outside\\NUL").status == 404);
        server.set_enabled(false);
        CHECK(c.get(B + L"\\rw\\sub\\b.txt").status == 403);
        CHECK(server.shared_path_of(B + L"\\rw\\sub\\b.txt").empty());
    }
    server.stop();

    // Links first, so cleaning up never reaches through one.
    for (auto* l : {L"rw\\esc", L"rw\\toro", L"rw\\copysrc\\link"}) RemoveDirectoryW((base / l).c_str());
    fs::remove_all(raw_base, ec);
    if (failures) { std::cerr << failures << " share check(s) failed\n"; return 1; }
    std::cout << "share tests passed\n";
    return 0;
}
