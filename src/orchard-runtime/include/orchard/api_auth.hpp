#pragma once
// Who may use orchardd's HTTP API on 127.0.0.1:17421 (SECURITY.md, "Local API").
//
// Loopback alone keeps nobody out: web pages in the user's browser can send it requests
// (simple POSTs need no CORS preflight, DNS rebinding makes a site same-origin with it) and
// macOS reaches the host's loopback as 10.0.2.2, arriving from 127.0.0.1 like Orchard's own
// programs. So every request must:
//   - name the API itself as Host (a rebinding site's requests carry its own name);
//   - not come from another site (Origin, Sec-Fetch-Site);
//   - and, except for the static UI files, carry the API key: random per orchardd run, kept in
//     memory only, in a named section that only this Windows user's processes can open.
//     macOS and web pages can't open Windows kernel objects; the key is never stored in a file.
// The pure check is check_api_request(); the key is published by publish_api_key() (orchardd)
// and read by read_api_key() (OrchardManager, orchardlaunch). The Host/Origin checks follow upstream PR #135.
#include <windows.h>

#include <cstddef>
#include <string>
#include <string_view>

namespace orchard::runtime {

inline constexpr unsigned kApiPort = 17421;
inline constexpr char kApiKeyHeader[] = "X-Orchard-Token";
inline constexpr size_t kApiKeyChars = 64;   // 32 random bytes as hex
// Local\: per Windows session. The port is in the name so the key matches the server.
inline constexpr wchar_t kApiKeySection[] = L"Local\\Orchard-ApiKey-17421";

enum class ApiVerdict { Allow, Malformed, ForeignHost, ForeignOrigin, CrossSite, NoKey };

namespace api_auth_detail {
inline bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}
inline std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}
}  // namespace api_auth_detail

// Same time for every guess of the same length; a length mismatch fails without a shortcut.
inline bool api_key_matches(std::string_view given, std::string_view expected) {
    if (expected.empty()) return false;   // no key published: nothing matches
    unsigned diff = given.size() != expected.size() ? 1u : 0u;
    for (size_t i = 0; i < expected.size(); ++i)
        diff |= static_cast<unsigned char>(expected[i]) ^ static_cast<unsigned char>(i < given.size() ? given[i] : 0);
    return diff == 0;
}

// The static UI (pages, scripts, styles, images). Holds no secrets, and the Manager's window
// has to load it before anything can add a key.
inline bool api_path_is_public(std::string_view method, std::string_view path) {
    return method == "GET" && (path == "/" || path == "/index.html" || path == "/setup" || path == "/setup.html" ||
                               path.substr(0, 4) == "/ui/");
}

// The raw request (head and any body) in, a verdict out. `api_key` empty denies every
// non-public request.
inline ApiVerdict check_api_request(std::string_view request, std::string_view api_key, unsigned port = kApiPort) {
    using namespace api_auth_detail;
    const size_t head_end = request.find("\r\n\r\n");
    if (head_end == std::string_view::npos) return ApiVerdict::Malformed;
    std::string_view head = request.substr(0, head_end + 2);   // each line ends in \r\n
    const size_t line_end = head.find("\r\n");
    const std::string_view line = head.substr(0, line_end);
    const size_t sp1 = line.find(' '), sp2 = sp1 == std::string_view::npos ? sp1 : line.find(' ', sp1 + 1);
    if (sp1 == 0 || sp2 == std::string_view::npos) return ApiVerdict::Malformed;
    const std::string_view method = line.substr(0, sp1);
    std::string_view path = line.substr(sp1 + 1, sp2 - sp1 - 1);
    path = path.substr(0, path.find('?'));   // as orchardd's router sees it

    // A repeated header could mean one thing here and another to a proxy or the router: refuse.
    std::string_view host, origin, site, key;
    int hosts = 0, origins = 0, sites = 0, keys = 0;
    for (size_t at = line_end + 2; at < head.size();) {
        const size_t end = head.find("\r\n", at);
        const std::string_view h = head.substr(at, end - at);
        at = end + 2;
        const size_t colon = h.find(':');
        if (colon == std::string_view::npos || colon == 0) return ApiVerdict::Malformed;
        const std::string_view name = h.substr(0, colon), value = trim(h.substr(colon + 1));
        if (iequals(name, "Host")) { host = value; ++hosts; }
        else if (iequals(name, "Origin")) { origin = value; ++origins; }
        else if (iequals(name, "Sec-Fetch-Site")) { site = value; ++sites; }
        else if (iequals(name, kApiKeyHeader)) { key = value; ++keys; }
    }
    if (hosts > 1 || origins > 1 || sites > 1 || keys > 1) return ApiVerdict::Malformed;

    // DNS rebinding: the page's own name arrives as Host. Bare names come from native clients.
    const std::string p = ":" + std::to_string(port);
    const bool host_ok = iequals(host, "127.0.0.1" + p) || iequals(host, "localhost" + p) ||
                         iequals(host, "127.0.0.1") || iequals(host, "localhost");
    if (!host_ok) return ApiVerdict::ForeignHost;
    // Browsers send Origin on POSTs and cross-origin requests; "null" is a sandboxed or file page.
    if (origins && !iequals(origin, "http://127.0.0.1" + p) && !iequals(origin, "http://localhost" + p))
        return ApiVerdict::ForeignOrigin;
    // Also catches no-cors GETs (an <img>), which carry no Origin. "same-site" is another port
    // on this PC, e.g. some other local server's page.
    if (sites && site != "same-origin" && site != "none") return ApiVerdict::CrossSite;
    if (api_path_is_public(method, path)) return ApiVerdict::Allow;
    return api_key_matches(key, api_key) ? ApiVerdict::Allow : ApiVerdict::NoKey;
}

// The running orchardd's key, read from its section. False when orchardd isn't running (or is an older
// one without a key). Opens, copies and closes: holding the section would keep a stale key
// alive across a orchardd restart.
inline bool read_api_key(std::string& key, const wchar_t* section = kApiKeySection) {
    key.clear();
    HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, section);
    if (!map) return false;
    const char* view = static_cast<const char*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, kApiKeyChars + 1));
    if (view) {
        std::string k(view, kApiKeyChars);
        UnmapViewOfFile(view);
        bool hex = true;
        for (char c : k) hex &= (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (hex) key = std::move(k);
    }
    CloseHandle(map);
    return !key.empty();
}

// "X-Orchard-Token: <key>\r\n" for a raw HTTP request, or "" when there is no key to send.
inline std::string api_key_header_line() {
    std::string key;
    return read_api_key(key) ? std::string(kApiKeyHeader) + ": " + key + "\r\n" : std::string{};
}

// orchardd: a new random key in a section readable only by this Windows user (and not by
// lower-integrity processes of that user, e.g. a sandboxed browser). The section lives as
// long as orchardd. False if the name is already taken: a key written into someone else's
// section could be read by them. Defined in api_auth.cpp (needs bcrypt).
bool publish_api_key(std::string& key, std::string& error, const wchar_t* section = kApiKeySection);

}  // namespace orchard::runtime
