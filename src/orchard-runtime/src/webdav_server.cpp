#include "orchard/webdav_server.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <vector>

namespace orchard::runtime {
namespace fs = std::filesystem;

// ---------------------------------------------------------------- HTTP parsing

namespace webdav {
namespace {
std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}
int hex(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
bool decimal(std::string_view s, uint64_t& out) {
    if (s.empty()) return false;
    uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        const uint64_t d = static_cast<uint64_t>(c - '0');
        if (v > (std::numeric_limits<uint64_t>::max() - d) / 10) return false;
        v = v * 10 + d;
    }
    out = v;
    return true;
}
std::string url_decode(std::string_view s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        int hi = -1, lo = -1;
        if (s[i] == '%' && i + 2 < s.size() &&
            (hi = hex(static_cast<unsigned char>(s[i + 1]))) >= 0 && (lo = hex(static_cast<unsigned char>(s[i + 2]))) >= 0) {
            o.push_back(static_cast<char>(hi * 16 + lo));
            i += 2;
        } else {
            o.push_back(s[i]);
        }
    }
    return o;
}
} // namespace

bool parse_content_length(std::string_view value, uint64_t& out) {
    value = trim(value);
    if (value.empty()) { out = 0; return true; }
    return decimal(value, out);
}

bool parse_chunk_size(std::string_view line, uint64_t& out) {
    size_t i = 0;
    uint64_t v = 0;
    for (int d; i < line.size() && (d = hex(static_cast<unsigned char>(line[i]))) >= 0; ++i) {
        if (v > (std::numeric_limits<uint64_t>::max() >> 4)) return false;
        v = (v << 4) | static_cast<uint64_t>(d);
    }
    if (i == 0) return false;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    if (i < line.size() && line[i] != ';') return false;
    out = v;
    return true;
}

ByteRange parse_byte_range(std::string_view header, uint64_t size) {
    header = trim(header);
    if (header.size() < 6) return {};
    for (size_t i = 0; i < 6; ++i)
        if (std::tolower(static_cast<unsigned char>(header[i])) != "bytes="[i]) return {};
    const std::string_view spec = trim(header.substr(6));
    const size_t dash = spec.find('-');
    if (spec.find(',') != std::string_view::npos || dash == std::string_view::npos) return {};
    const std::string_view a = trim(spec.substr(0, dash)), b = trim(spec.substr(dash + 1));
    uint64_t first = 0, last = 0;
    if (a.empty()) {   // "-N": the last N bytes
        if (!decimal(b, last)) return {};
        if (size == 0 || last == 0) return {RangeKind::Unsatisfiable};
        return {RangeKind::Partial, last >= size ? 0 : size - last, size - 1};
    }
    if (!decimal(a, first)) return {};
    if (b.empty()) last = std::numeric_limits<uint64_t>::max();
    else if (!decimal(b, last) || last < first) return {};
    if (first >= size) return {RangeKind::Unsatisfiable};
    return {RangeKind::Partial, first, std::min<uint64_t>(last, size - 1)};
}

bool token_subpath(std::string_view target, const std::string& token, std::string& out) {
    target = trim(target);
    const size_t scheme = target.find("://");
    if (scheme != std::string_view::npos && target.find_first_of("/?#") > scheme) {
        const size_t slash = target.find_first_of("/?#", scheme + 3);
        target = slash == std::string_view::npos || target[slash] != '/' ? std::string_view("/") : target.substr(slash);
    }
    const size_t cut = target.find_first_of("?#");
    if (cut != std::string_view::npos) target = target.substr(0, cut);
    const std::string d = url_decode(target);
    const std::string pre = "/" + token;
    if (token.empty() || d.compare(0, pre.size(), pre) != 0 || (d.size() > pre.size() && d[pre.size()] != '/')) return false;
    out = d.substr(pre.size());
    return true;
}
} // namespace webdav

namespace {

// ---------------------------------------------------------------- text helpers

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string url_encode_segment(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o.push_back(static_cast<char>(c));
        else { o.push_back('%'); o.push_back(hex[c >> 4]); o.push_back(hex[c & 15]); }
    }
    return o;
}

std::string xml_escape(const std::string& s) {
    std::string o;
    for (char c : s) {
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            case '"': o += "&quot;"; break;
            default: o.push_back(c);
        }
    }
    return o;
}

std::string http_date(std::time_t t) {
    std::tm g{};
    gmtime_s(&g, &t);
    char b[64];
    std::strftime(b, sizeof(b), "%a, %d %b %Y %H:%M:%S GMT", &g);
    return b;
}

std::string iso_date(std::time_t t) {
    std::tm g{};
    gmtime_s(&g, &t);
    char b[64];
    std::strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%SZ", &g);
    return b;
}

std::time_t to_time_t(fs::file_time_type ft) {
    using namespace std::chrono;
    auto sys = time_point_cast<system_clock::duration>(ft - fs::file_time_type::clock::now() + system_clock::now());
    return system_clock::to_time_t(sys);
}

// macOS writes these next to every file on a network volume; they never reach Windows.
bool is_mac_litter(const std::string& name) {
    return name.rfind("._", 0) == 0 || name == ".DS_Store" || name == ".localized" || name == ".metadata_never_index" ||
           name == ".Spotlight-V100" || name == ".Trashes" || name == ".fseventsd" || name == ".hidden";
}

// Windows files nobody can open, or that only confuse a Mac app.
bool is_windows_system(const std::wstring& name) {
    static const wchar_t* skip[] = {L"$recycle.bin", L"system volume information", L"pagefile.sys", L"hiberfil.sys",
                                    L"swapfile.sys", L"dumpstack.log.tmp", L"dumpstack.log", L"$winreagent", L"config.msi",
                                    L"recovery", L"$windows.~ws", L"$windows.~bt", L"$sysreset"};
    std::wstring l = name;
    for (auto& c : l) c = static_cast<wchar_t>(std::towlower(c));
    for (auto* s : skip) if (l == s) return true;
    return false;
}

bool iequal(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

// ---------------------------------------------------------------- socket helpers

bool send_all(SOCKET s, const char* p, size_t n) {
    while (n) {
        int k = send(s, p, static_cast<int>(std::min<size_t>(n, 1 << 20)), 0);
        if (k <= 0) return false;
        p += k; n -= static_cast<size_t>(k);
    }
    return true;
}
bool send_all(SOCKET s, const std::string& d) { return send_all(s, d.data(), d.size()); }

struct Conn {
    SOCKET s;
    std::string buf;   // bytes received but not consumed yet
    bool fill() {
        char tmp[65536];
        int k = recv(s, tmp, sizeof(tmp), 0);
        if (k <= 0) return false;
        buf.append(tmp, static_cast<size_t>(k));
        return true;
    }
    bool read_line(std::string& line) {
        for (;;) {
            size_t nl = buf.find("\r\n");
            if (nl != std::string::npos) { line = buf.substr(0, nl); buf.erase(0, nl + 2); return true; }
            if (buf.size() > 65536 || !fill()) return false;
        }
    }
    // Calls sink(data, n) for exactly n bytes of body.
    template <class F> bool read_body(uint64_t n, F&& sink) {
        while (n) {
            if (buf.empty() && !fill()) return false;
            size_t k = static_cast<size_t>(std::min<uint64_t>(n, buf.size()));
            if (!sink(buf.data(), k)) return false;
            buf.erase(0, k);
            n -= k;
        }
        return true;
    }
    // A malformed chunk ends the connection instead of reading as a 0 (the end of the body),
    // which silently stored a truncated file (#50).
    template <class F> bool read_chunked(F&& sink) {
        for (;;) {
            std::string line;
            uint64_t n = 0;
            if (!read_line(line) || !webdav::parse_chunk_size(line, n)) return false;
            if (n == 0) {
                for (std::string t;;) { if (!read_line(t)) return false; if (t.empty()) return true; }
            }
            if (!read_body(n, sink)) return false;
            std::string crlf;
            if (!read_line(crlf) || !crlf.empty()) return false;
        }
    }
};

struct Request {
    std::string method, path, version;
    std::map<std::string, std::string> h;   // lower-case names
    std::string header(const std::string& k) const { auto it = h.find(k); return it == h.end() ? std::string() : it->second; }
};

std::string response(int code, const char* reason, const std::string& body = {}, const std::string& type = {},
                     const std::string& extra = {}) {
    std::ostringstream o;
    o << "HTTP/1.1 " << code << " " << reason << "\r\n"
      << "Server: Orchard\r\nDAV: 1,2\r\nMS-Author-Via: DAV\r\n"
      << "Content-Length: " << body.size() << "\r\n";
    if (!type.empty()) o << "Content-Type: " << type << "\r\n";
    o << extra << "\r\n" << body;
    return o.str();
}

// ---------------------------------------------------------------- path mapping

// "/C/Users/x" (decoded, after the token) -> C:\Users\x, with what the policy allows there.
// Empty path = the drive list.
struct Target {
    bool root = false;            // the list of drives
    bool litter = false;          // a macOS AppleDouble/.DS_Store name: accepted, never stored
    fs::path path;                // otherwise the Windows path to work on (canonical for chosen folders)
    std::vector<std::string> segs;
    ShareAccess access = ShareAccess::Denied;
};

bool map_path(const std::string& rel, const SharePolicy& pol, Target& t) {
    std::vector<std::string> segs;
    std::string cur;
    for (char c : rel + "/") {
        if (c == '/') { if (!cur.empty()) segs.push_back(cur); cur.clear(); }
        else cur.push_back(c);
    }
    for (auto& s : segs) if (!share_segment_ok(s)) return false;
    t.segs = segs;
    if (segs.empty()) { t.root = true; t.access = ShareAccess::Listing; return true; }
    if (segs[0].size() != 1 || !std::isalpha(static_cast<unsigned char>(segs[0][0]))) return false;
    std::wstring p = widen(std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(segs[0][0])))) + ":\\");
    for (size_t i = 1; i < segs.size(); ++i) {
        p += widen(segs[i]);
        if (i + 1 < segs.size()) p += L"\\";
    }
    t.litter = segs.size() > 1 && is_mac_litter(segs.back());
    std::wstring resolved;
    if (t.litter) {
        // Never stored on Windows: allowed wherever its folder can be seen.
        const std::wstring parent = p.substr(0, std::max<size_t>(3, p.find_last_of(L'\\')));
        t.access = pol.access(parent, &resolved);
        if (!resolved.empty()) resolved += (resolved.back() == L'\\' ? L"" : L"\\") + widen(segs.back());
    } else {
        t.access = pol.access(p, &resolved);
    }
    t.path = fs::path(resolved.empty() ? p : resolved);
    return true;
}

bool readable(ShareAccess a) { return a == ShareAccess::ReadOnly || a == ShareAccess::ReadWrite; }

std::vector<std::string> drives() {
    std::vector<std::string> d;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        wchar_t root[4] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', 0};
        UINT type = GetDriveTypeW(root);
        if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE) d.push_back(std::string(1, static_cast<char>('A' + i)));
    }
    return d;
}

std::string mime_of(const fs::path& p) {
    std::string e = lower(narrow(p.extension().wstring()));
    static const std::map<std::string, std::string> m = {
        {".txt", "text/plain"}, {".html", "text/html"}, {".htm", "text/html"}, {".css", "text/css"},
        {".js", "text/javascript"}, {".json", "application/json"}, {".png", "image/png"}, {".jpg", "image/jpeg"},
        {".jpeg", "image/jpeg"}, {".gif", "image/gif"}, {".pdf", "application/pdf"}, {".mp4", "video/mp4"},
        {".mov", "video/quicktime"}, {".mp3", "audio/mpeg"}, {".zip", "application/zip"}, {".svg", "image/svg+xml"}};
    auto it = m.find(e);
    return it == m.end() ? "application/octet-stream" : it->second;
}

// One <D:response> of a PROPFIND.
std::string prop_entry(const std::string& href, const std::string& name, bool dir, uint64_t size, std::time_t mtime,
                       uint64_t quota_free = 0, uint64_t quota_used = 0, bool quota = false, const std::string& type = {}) {
    std::ostringstream o;
    o << "<D:response><D:href>" << xml_escape(href) << "</D:href><D:propstat><D:prop>"
      << "<D:displayname>" << xml_escape(name) << "</D:displayname>"
      << (dir ? "<D:resourcetype><D:collection/></D:resourcetype>" : "<D:resourcetype/>")
      << "<D:getlastmodified>" << http_date(mtime) << "</D:getlastmodified>"
      << "<D:creationdate>" << iso_date(mtime) << "</D:creationdate>";
    if (!dir) {
        o << "<D:getcontentlength>" << size << "</D:getcontentlength>"
          << "<D:getcontenttype>" << type << "</D:getcontenttype>"
          << "<D:getetag>\"" << std::hex << (static_cast<uint64_t>(mtime) ^ (size << 20)) << std::dec << "\"</D:getetag>";
    }
    if (quota) o << "<D:quota-available-bytes>" << quota_free << "</D:quota-available-bytes><D:quota-used-bytes>" << quota_used << "</D:quota-used-bytes>";
    o << "<D:supportedlock><D:lockentry><D:lockscope><D:exclusive/></D:lockscope><D:locktype><D:write/></D:locktype></D:lockentry></D:supportedlock>"
      << "<D:lockdiscovery/></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>";
    return o.str();
}

std::string drive_entry(const std::string& href, const std::string& d) {
    ULARGE_INTEGER fr{}, tot{};
    GetDiskFreeSpaceExW(widen(d + ":\\").c_str(), &fr, &tot, nullptr);
    return prop_entry(href, d, true, 0, std::time(nullptr), fr.QuadPart, tot.QuadPart - fr.QuadPart, true);
}

// AppleDouble / Finder files, by lower-case Windows path (one server per process).
std::map<std::string, std::string>& litter_store() { static std::map<std::string, std::string> m; return m; }
std::mutex& litter_mu() { static std::mutex m; return m; }

bool dest_target(const Request& r, const std::string& token, const SharePolicy& pol, Target& t) {
    std::string sub;
    return webdav::token_subpath(r.header("destination"), token, sub) && map_path(sub, pol, t);
}

// ---------------------------------------------------------------- file operations

DWORD attributes(const fs::path& p) { return GetFileAttributesW(p.c_str()); }
std::error_code last_error() { return std::error_code(static_cast<int>(GetLastError()), std::system_category()); }

// Deletes a file or folder tree. A junction or symlink inside is removed as a link: what it
// points to is never touched.
void remove_tree(const fs::path& p, std::error_code& ec) {
    const DWORD a = attributes(p);
    if (a == INVALID_FILE_ATTRIBUTES) { ec = last_error(); return; }
    if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(p.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
    if ((a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
        std::vector<fs::path> kids;
        for (auto it = fs::directory_iterator(p, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) kids.push_back(it->path());
        if (ec) return;
        for (auto& k : kids) { remove_tree(k, ec); if (ec) return; }
    }
    if (!((a & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(p.c_str()) : DeleteFileW(p.c_str()))) ec = last_error();
}

// Copies a file or folder tree to `to` (which doesn't exist). Without follow_links, junctions
// and symlinks inside the tree are left out instead of copying what they point to.
void copy_tree(const fs::path& from, const fs::path& to, bool follow_links, std::error_code& ec) {
    if (follow_links) { fs::copy(from, to, fs::copy_options::recursive, ec); return; }
    const DWORD a = attributes(from);
    if (a == INVALID_FILE_ATTRIBUTES) { ec = last_error(); return; }
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) { fs::copy_file(from, to, ec); return; }
    if (!fs::create_directory(to, ec)) { if (!ec) ec = std::make_error_code(std::errc::file_exists); return; }
    for (auto it = fs::directory_iterator(from, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        if (attributes(it->path()) & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        copy_tree(it->path(), to / it->path().filename(), false, ec);
        if (ec) return;
    }
}

// MOVE / COPY that can't lose data (#50): an existing destination is set aside and only deleted
// once the new one is complete (put back otherwise), and a failed move leaves the source as it
// was. Moves across drives copy and then delete the source.
void transfer(const fs::path& src, const fs::path& dst, bool move, bool follow_links, std::error_code& ec) {
    std::error_code e2;
    fs::path aside;
    if (attributes(dst) != INVALID_FILE_ATTRIBUTES) {
        static std::atomic<uint32_t> seq{0};
        aside = dst.parent_path() / (dst.filename().wstring() + L".orchard-replaced-" + std::to_wstring(GetCurrentProcessId()) +
                                     L"-" + std::to_wstring(seq.fetch_add(1)));
        if (!MoveFileExW(dst.c_str(), aside.c_str(), 0)) { ec = last_error(); return; }
    }
    bool ok = false;
    if (move && MoveFileExW(src.c_str(), dst.c_str(), 0)) {
        ok = true;
    } else if (!move || GetLastError() == ERROR_NOT_SAME_DEVICE) {
        copy_tree(src, dst, follow_links, ec);
        ok = !ec;
        if (!ok) remove_tree(dst, e2);
        else if (move) remove_tree(src, e2);   // the copy is complete; a leftover source loses nothing
    } else {
        ec = last_error();
    }
    if (!aside.empty()) {
        if (ok) remove_tree(aside, e2);
        else MoveFileExW(aside.c_str(), dst.c_str(), 0);
    }
}

} // namespace

WebDavServer::WebDavServer(uint16_t port, std::string token) : port_(port), token_(std::move(token)) {}
WebDavServer::~WebDavServer() { stop(); }

void WebDavServer::set_policy(const SharePolicy& p) {
    auto next = std::make_shared<const SharePolicy>(p);
    std::lock_guard<std::mutex> l(policy_mu_);
    policy_ = std::move(next);
}

std::shared_ptr<const SharePolicy> WebDavServer::policy() const {
    std::lock_guard<std::mutex> l(policy_mu_);
    return policy_;
}

std::wstring WebDavServer::shared_path_of(const std::wstring& path) const {
    return enabled_.load() ? policy()->shared_path_of(path) : std::wstring();
}

bool WebDavServer::start(std::string& err) {
    if (running_.load()) return true;
    WSADATA w{};
    WSAStartup(MAKEWORD(2, 2), &w);
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) { err = "socket"; return false; }
    BOOL excl = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof(excl));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port_);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   // only this PC (and the runtime through QEMU)
    if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(s, 16) != 0) {
        err = "port " + std::to_string(port_) + " is in use";
        closesocket(s);
        return false;
    }
    int alen = sizeof(a);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&a), &alen) == 0) port_ = ntohs(a.sin_port);
    listen_ = static_cast<uintptr_t>(s);
    running_.store(true);
    acceptor_ = std::thread(&WebDavServer::accept_loop, this);
    return true;
}

void WebDavServer::stop() {
    if (!running_.exchange(false)) return;
    closesocket(static_cast<SOCKET>(listen_));
    if (acceptor_.joinable()) acceptor_.join();
    // Connections are served on detached threads that use this object: give the ones finishing
    // a request a moment (idle keep-alive connections end with the process).
    for (int i = 0; i < 100 && clients_.load() > 0; ++i) Sleep(20);
}

void WebDavServer::accept_loop() {
    while (running_.load()) {
        SOCKET c = accept(static_cast<SOCKET>(listen_), nullptr, nullptr);
        if (c == INVALID_SOCKET) { if (!running_.load()) break; Sleep(50); continue; }
        if (clients_.load() >= 32) { closesocket(c); continue; }
        clients_.fetch_add(1);
        std::thread([this, c] { serve(static_cast<uintptr_t>(c)); clients_.fetch_sub(1); }).detach();
    }
}

void WebDavServer::serve(uintptr_t sock) {
    SOCKET s = static_cast<SOCKET>(sock);
    DWORD to = 120000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
    Conn c{s, {}};
    const std::string pre = "/" + token_;

    for (;;) {
        // ---- request line and headers
        Request r;
        std::string line;
        if (!c.read_line(line)) break;
        if (line.empty()) continue;
        {
            std::istringstream rl(line);
            rl >> r.method >> r.path >> r.version;
        }
        bool bad = false;
        while (c.read_line(line) && !line.empty()) {
            size_t colon = line.find(':');
            if (colon == std::string::npos) { bad = true; continue; }
            std::string v = line.substr(colon + 1);
            while (!v.empty() && v.front() == ' ') v.erase(0, 1);
            r.h[lower(line.substr(0, colon))] = v;
        }
        if (bad || r.method.empty()) break;
        const bool close_after = lower(r.header("connection")) == "close";
        const bool chunked = lower(r.header("transfer-encoding")).find("chunked") != std::string::npos;
        uint64_t clen = 0;
        // A Content-Length that isn't a number used to read as 0, leaving the body to be taken
        // for the next request (#50).
        if (!chunked && !webdav::parse_content_length(r.header("content-length"), clen)) {
            send_all(s, response(400, "Bad Request", {}, {}, "Connection: close\r\n"));
            break;
        }

        // Reads (or skips) the body before answering, so the connection stays in step.
        std::string small_body;
        auto collect = [&](const char* p, size_t n) { if (small_body.size() < (1 << 20)) small_body.append(p, n); return true; };
        auto drain = [&] { return chunked ? c.read_chunked(collect) : c.read_body(clen, collect); };

        const auto pol = policy();
        std::string sub;
        Target t;
        bool ok_path = webdav::token_subpath(r.path, token_, sub) && map_path(sub, *pol, t);
        std::string out;
        const std::string& m = r.method;
        const bool writes = m == "PUT" || m == "DELETE" || m == "MKCOL" || m == "PROPPATCH" || m == "MOVE" || m == "COPY";

        if (!enabled_.load() || !ok_path || t.access == ShareAccess::Denied) {
            if (!drain()) break;
            out = !enabled_.load() ? response(403, "Forbidden")
                  : ok_path && writes ? response(403, "Forbidden") : response(404, "Not Found");
            if (!enabled_.load() || !ok_path) {   // as before: a request outside the share ends the connection
                send_all(s, out);
                break;
            }
            if (!send_all(s, out) || close_after) break;
            continue;
        }
        // href of the target, as the client should see it.
        std::string href = pre + "/";
        for (size_t i = 0; i < t.segs.size(); ++i) href += url_encode_segment(t.segs[i]) + (i + 1 < t.segs.size() ? "/" : "");
        std::error_code ec;

        // macOS's AppleDouble ("._name") and Finder files: kept in memory, never on the Windows
        // drive. macOS writes one next to a file before opening it and reads it back; when that
        // read failed it reported the file itself as "no permission". So they work in read-only
        // and listing-only folders too: Windows' files stay untouched either way.
        if (t.litter) {
            const std::string key = lower(narrow(t.path.wstring()));
            auto& store = litter_store();
            std::unique_lock<std::mutex> lk(litter_mu());
            auto it = store.find(key);
            if (r.method == "PUT") {
                std::string data;
                lk.unlock();
                auto keep = [&](const char* p, size_t n) { if (data.size() < (1u << 20)) data.append(p, n); return true; };
                if (!(chunked ? c.read_chunked(keep) : c.read_body(clen, keep))) break;
                lk.lock();
                bool existed = store.count(key) != 0;
                if (store.size() < 20000) store[key] = std::move(data);
                out = existed ? response(204, "No Content") : response(201, "Created");
            } else {
                if (!drain()) break;
                if (r.method == "DELETE") { if (it != store.end()) store.erase(it); out = response(204, "No Content"); }
                else if (r.method == "LOCK" || r.method == "UNLOCK" || r.method == "PROPPATCH" || r.method == "OPTIONS")
                    out = r.method == "UNLOCK" ? response(204, "No Content") : response(200, "OK", {}, {},
                          r.method == "LOCK" ? "Lock-Token: <opaquelocktoken:orchard-litter>\r\n" : "");
                else if (it == store.end()) out = response(404, "Not Found");
                else if (r.method == "PROPFIND")
                    out = response(207, "Multi-Status", "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\">" +
                                   prop_entry(href, t.segs.back(), false, it->second.size(), std::time(nullptr), 0, 0, false,
                                              "application/octet-stream") + "</D:multistatus>", "application/xml; charset=utf-8");
                else if (r.method == "GET" || r.method == "HEAD")
                    out = response(200, "OK", r.method == "GET" ? it->second : std::string(), "application/octet-stream");
                else if (r.method == "MOVE" || r.method == "COPY") {
                    Target d;
                    if (dest_target(r, token_, *pol, d) && d.litter && d.access != ShareAccess::Denied) {
                        std::string v = it->second;
                        if (r.method == "MOVE") store.erase(it);
                        store[lower(narrow(d.path.wstring()))] = std::move(v);
                    }
                    out = response(201, "Created");
                } else out = response(405, "Method Not Allowed");
            }
            if (!send_all(s, out) || close_after) break;
            continue;
        }

        // ---- the single write gate: read-only and listing-only folders change nothing.
        const bool exists = t.root || fs::exists(t.path, ec);
        const bool creates_by_lock = m == "LOCK" && !exists;
        if ((writes || creates_by_lock) && t.access != ShareAccess::ReadWrite && m != "COPY") {
            if (!drain()) break;
            out = response(403, "Forbidden");
            if (!send_all(s, out) || close_after) break;
            continue;
        }

        const bool is_dir = t.root || (exists && fs::is_directory(t.path, ec));

        if (r.method == "OPTIONS") {
            drain();
            out = response(200, "OK", {}, {}, "Allow: OPTIONS, GET, HEAD, PUT, DELETE, MKCOL, COPY, MOVE, PROPFIND, PROPPATCH, LOCK, UNLOCK\r\n");
        } else if (r.method == "PROPFIND") {
            drain();
            if (!exists) {
                out = response(404, "Not Found");
            } else {
                std::string depth = r.header("depth");
                bool children = is_dir && depth != "0";
                std::string body = "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\">";
                if (t.root) {
                    body += prop_entry(pre + "/", "Windows", true, 0, std::time(nullptr));
                    if (children) {
                        if (pol->mode() == ShareMode::AllDrives)
                            for (auto& d : drives()) body += drive_entry(pre + "/" + d + "/", d);
                        else
                            for (auto& d : pol->listing(L"")) body += drive_entry(pre + "/" + narrow(d) + "/", narrow(d));
                    }
                } else if (t.access == ShareAccess::Listing) {
                    // Above a chosen folder: only the way down to it.
                    body += prop_entry(href + "/", t.segs.back(), true, 0, std::time(nullptr));
                    if (children)
                        for (auto& n : pol->listing(t.path.wstring())) {
                            const std::string u = narrow(n);
                            body += prop_entry(href + "/" + url_encode_segment(u) + "/", u, true, 0, std::time(nullptr));
                        }
                } else {
                    std::string self_href = href + (is_dir ? "/" : "");
                    std::string name = t.segs.size() == 1 ? t.segs[0] : t.segs.back();
                    uint64_t sz = is_dir ? 0 : fs::file_size(t.path, ec);
                    std::time_t mt = to_time_t(fs::last_write_time(t.path, ec));
                    if (t.segs.size() == 1) {
                        ULARGE_INTEGER fr{}, tot{};
                        GetDiskFreeSpaceExW(t.path.wstring().c_str(), &fr, &tot, nullptr);
                        body += prop_entry(self_href, name, true, 0, mt, fr.QuadPart, tot.QuadPart - fr.QuadPart, true);
                    } else {
                        body += prop_entry(self_href, name, is_dir, sz, mt, 0, 0, false, mime_of(t.path));
                    }
                    if (children) {
                        for (auto it = fs::directory_iterator(t.path, fs::directory_options::skip_permission_denied, ec);
                             !ec && it != fs::directory_iterator(); it.increment(ec)) {
                            std::wstring wn = it->path().filename().wstring();
                            if (is_windows_system(wn)) continue;
                            std::string n = narrow(wn);
                            if (is_mac_litter(n)) continue;
                            // A link that leads out of the chosen folders isn't shown, nor Orchard's own folder.
                            if (pol->mode() == ShareMode::Folders && (attributes(it->path()) & FILE_ATTRIBUTE_REPARSE_POINT) &&
                                !readable(pol->access(it->path().wstring())))
                                continue;
                            if (pol->hidden(it->path().wstring())) continue;
                            std::error_code e2;
                            bool d = it->is_directory(e2);
                            if (e2) continue;
                            uint64_t fsz = d ? 0 : it->file_size(e2);
                            if (e2) continue;
                            std::time_t mtime = to_time_t(it->last_write_time(e2));
                            body += prop_entry(href + "/" + url_encode_segment(n) + (d ? "/" : ""), n, d, fsz, mtime, 0, 0, false,
                                               d ? std::string() : mime_of(it->path()));
                        }
                    }
                }
                body += "</D:multistatus>";
                out = response(207, "Multi-Status", body, "application/xml; charset=utf-8");
            }
        } else if (r.method == "GET" || r.method == "HEAD") {
            drain();
            if (!exists) {
                out = response(404, "Not Found");
            } else if (is_dir) {
                out = response(200, "OK", "<html><body>Orchard: Windows drives for macOS.</body></html>", "text/html");
            } else {
                const uint64_t size = fs::file_size(t.path, ec);
                // A range past the end used to leave `from` beyond `to`, and the length
                // underflowed into an 18-exabyte Content-Length (#50).
                const auto range = webdav::parse_byte_range(r.header("range"), size);
                const bool ranged = range.kind == webdav::RangeKind::Partial;
                const uint64_t from = ranged ? range.from : 0, len = ranged ? range.to - range.from + 1 : size;
                std::ifstream f;
                if (r.method == "GET" && len) {
                    f.open(t.path, std::ios::binary);
                    if (f) f.seekg(static_cast<std::streamoff>(from));
                }
                if (ec) {
                    out = response(403, "Forbidden");
                } else if (range.kind == webdav::RangeKind::Unsatisfiable) {
                    out = response(416, "Range Not Satisfiable", {}, {}, "Content-Range: bytes */" + std::to_string(size) + "\r\n");
                } else if (r.method == "GET" && len && !f) {
                    out = response(403, "Forbidden");   // locked or unreadable: say so before any header went out
                } else {
                    std::ostringstream hd;
                    hd << "HTTP/1.1 " << (ranged ? "206 Partial Content" : "200 OK") << "\r\nServer: Orchard\r\nAccept-Ranges: bytes\r\n"
                       << "Content-Type: " << mime_of(t.path) << "\r\nContent-Length: " << len << "\r\n"
                       << "Last-Modified: " << http_date(to_time_t(fs::last_write_time(t.path, ec))) << "\r\n";
                    if (ranged) hd << "Content-Range: bytes " << range.from << "-" << range.to << "/" << size << "\r\n";
                    hd << "\r\n";
                    if (!send_all(s, hd.str())) break;
                    if (r.method == "GET" && len) {
                        std::vector<char> b(1 << 20);
                        uint64_t left = len;
                        bool okw = true;
                        while (left && f && okw) {
                            f.read(b.data(), static_cast<std::streamsize>(std::min<uint64_t>(left, b.size())));
                            std::streamsize got = f.gcount();
                            if (got <= 0) break;
                            okw = send_all(s, b.data(), static_cast<size_t>(got));
                            left -= static_cast<uint64_t>(got);
                        }
                        if (!okw || left) break;   // the client can't trust this connection any more
                    }
                    if (close_after) break;
                    continue;
                }
            }
        } else if (r.method == "PUT") {
            if (t.root || t.segs.size() < 2) {
                if (!drain()) break;
                out = response(403, "Forbidden");
            } else if (is_dir) {
                if (!drain()) break;
                out = response(405, "Method Not Allowed");
            } else if (!fs::is_directory(t.path.parent_path(), ec)) {
                if (!drain()) break;
                out = response(409, "Conflict");
            } else {
                const bool existed = exists;
                std::ofstream f(t.path, std::ios::binary | std::ios::trunc);
                auto write = [&](const char* p, size_t n) { f.write(p, static_cast<std::streamsize>(n)); return true; };
                bool got = chunked ? c.read_chunked(write) : c.read_body(clen, write);
                bool wrote = static_cast<bool>(f);
                f.close();
                if (!got) break;
                out = !wrote ? response(403, "Forbidden") : existed ? response(204, "No Content") : response(201, "Created");
            }
        } else if (r.method == "DELETE") {
            drain();
            if (t.root || t.segs.size() < 2 || pol->holds_protected(t.path.wstring())) out = response(403, "Forbidden");
            else if (!exists) out = response(404, "Not Found");
            else { remove_tree(t.path, ec); out = ec ? response(403, "Forbidden") : response(204, "No Content"); }
        } else if (r.method == "MKCOL") {
            drain();
            if (t.root || t.segs.size() < 2) out = response(403, "Forbidden");
            else if (exists) out = response(405, "Method Not Allowed");
            else if (!fs::is_directory(t.path.parent_path(), ec)) out = response(409, "Conflict");
            else out = fs::create_directory(t.path, ec) ? response(201, "Created") : response(403, "Forbidden");
        } else if (r.method == "MOVE" || r.method == "COPY") {
            drain();
            const bool move = r.method == "MOVE";
            Target d;
            const bool overwrite = lower(r.header("overwrite")) != "f";
            const bool have_dest = dest_target(r, token_, *pol, d);
            // With Overwrite an existing destination is replaced (set aside in its folder, then
            // deleted): never a chosen folder, or one holding a chosen (e.g. read-only) or hidden
            // folder. What's left is strictly inside a read-write folder, and so is its parent,
            // where the replaced copy is set aside.
            if (t.root || t.segs.size() < 2 || !have_dest || d.root || d.segs.size() < 2 || d.access != ShareAccess::ReadWrite ||
                !readable(t.access) || (move && pol->holds_protected(t.path.wstring())) || pol->holds_protected(d.path.wstring())) {
                out = response(403, "Forbidden");
            } else if (t.litter || d.litter) {
                out = response(201, "Created");
            } else if (!exists) {
                out = response(404, "Not Found");
            } else if (!fs::is_directory(d.path.parent_path(), ec)) {
                out = response(409, "Conflict");
            } else {
                const std::wstring sp = t.path.wstring(), dp = d.path.wstring();
                const bool dest_existed = fs::exists(d.path, ec);
                std::error_code eq;
                const bool same = iequal(sp, dp) || (dest_existed && fs::equivalent(t.path, d.path, eq) && !eq);
                if (same) {
                    // foo.txt -> Foo.txt is one file on NTFS: the old code deleted the
                    // "destination" first, which was the source (#50). Rename in place.
                    if (move && iequal(sp, dp) && sp != dp)
                        out = MoveFileExW(sp.c_str(), dp.c_str(), 0) ? response(201, "Created") : response(409, "Conflict");
                    else
                        out = response(403, "Forbidden");
                } else if (path_within(dp, sp)) {
                    out = response(403, "Forbidden");   // a folder into itself
                } else if (dest_existed && !overwrite) {
                    out = response(412, "Precondition Failed");
                } else {
                    transfer(t.path, d.path, move, pol->follow_links(), ec);
                    out = ec ? response(409, "Conflict") : dest_existed ? response(204, "No Content") : response(201, "Created");
                }
            }
        } else if (r.method == "PROPPATCH") {
            drain();
            std::string body = "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>" +
                               xml_escape(href) + "</D:href><D:propstat><D:prop/><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>";
            out = response(207, "Multi-Status", body, "application/xml; charset=utf-8");
        } else if (r.method == "LOCK") {
            drain();
            // Locks are advisory only (one user, one Mac); macOS needs class 2 to mount read-write.
            char tok[64];
            snprintf(tok, sizeof(tok), "opaquelocktoken:orchard-%08lx-%08lx", static_cast<unsigned long>(GetTickCount()),
                     static_cast<unsigned long>(reinterpret_cast<uintptr_t>(&c) & 0xffffffff));
            std::string body = std::string("<?xml version=\"1.0\" encoding=\"utf-8\"?><D:prop xmlns:D=\"DAV:\"><D:lockdiscovery><D:activelock>") +
                               "<D:locktype><D:write/></D:locktype><D:lockscope><D:exclusive/></D:lockscope><D:depth>0</D:depth>" +
                               "<D:timeout>Second-3600</D:timeout><D:locktoken><D:href>" + tok + "</D:href></D:locktoken>" +
                               "</D:activelock></D:lockdiscovery></D:prop>";
            if (!exists && !t.root && t.segs.size() >= 2 && fs::is_directory(t.path.parent_path(), ec))
                std::ofstream(t.path, std::ios::binary | std::ios::app);   // LOCK on a new name creates it
            out = response(200, "OK", body, "application/xml; charset=utf-8", std::string("Lock-Token: <") + tok + ">\r\n");
        } else if (r.method == "UNLOCK") {
            drain();
            out = response(204, "No Content");
        } else {
            drain();
            out = response(405, "Method Not Allowed");
        }
        if (const char* lg = std::getenv("ORCHARD_SHARE_LOG")) {   // diagnostics: one line per request
            std::ofstream(lg, std::ios::app) << r.method << " " << sub << " -> " << out.substr(9, 3)
                                             << " depth=" << r.header("depth") << "\n";
        }
        if (!send_all(s, out) || close_after) break;
    }
    closesocket(s);
}

} // namespace orchard::runtime
