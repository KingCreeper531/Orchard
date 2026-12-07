// Who may use orchardd's HTTP API (api_auth.hpp): Host (DNS rebinding), Origin, Sec-Fetch-Site and
// the per-run API key, plus publishing and reading that key.
#include "orchard/api_auth.hpp"

#include <windows.h>
#include <aclapi.h>

#include <initializer_list>
#include <iostream>
#include <string>

using namespace orchard::runtime;
using V = ApiVerdict;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "API auth test failed at " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

static const std::string K = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static std::string req(const std::string& line, std::initializer_list<std::string> headers, const std::string& body = "") {
    std::string r = line + "\r\n";
    for (const auto& h : headers) r += h + "\r\n";
    return r + "\r\n" + body;
}
static const std::string H = "Host: 127.0.0.1:17421";
static const std::string T = "X-Orchard-Token: " + K;
static V post(std::initializer_list<std::string> headers, const std::string& key = K) {
    return check_api_request(req("POST /api/provision/delete HTTP/1.1", headers), key);
}

int main() {
    // Orchard's own programs and pages.
    CHECK(post({H, T}) == V::Allow);
    CHECK(post({H, T, "Origin: http://127.0.0.1:17421", "Sec-Fetch-Site: same-origin"}) == V::Allow);
    CHECK(post({"host: LOCALHOST:17421", "x-orchard-token: " + K, "Origin: http://localhost:17421"}) == V::Allow);
    CHECK(post({"Host: 127.0.0.1", T}) == V::Allow);          // native clients may omit the port
    CHECK(post({"Host:   127.0.0.1:17421 \t", T}) == V::Allow);   // optional whitespace
    CHECK(post({H, T, "Sec-Fetch-Site: none"}) == V::Allow);       // typed into the address bar

    // Host: DNS rebinding, other names and ports, nothing at all.
    CHECK(post({T}) == V::ForeignHost);
    CHECK(post({"Host: evil.example:17421", T}) == V::ForeignHost);
    CHECK(post({"Host: evil.example", T}) == V::ForeignHost);
    CHECK(post({"Host: 127.0.0.1:17421.evil.example", T}) == V::ForeignHost);
    CHECK(post({"Host: localhost.evil.example:17421", T}) == V::ForeignHost);
    CHECK(post({"Host: 127.0.0.1:8080", T}) == V::ForeignHost);
    CHECK(post({"Host: 127.0.0.1:174210", T}) == V::ForeignHost);
    CHECK(post({"Host: 10.0.2.2:17421", T}) == V::ForeignHost);    // macOS's name for the host
    CHECK(post({"Host: [::1]:17421", T}) == V::ForeignHost);
    CHECK(post({"Host: 2130706433:17421", T}) == V::ForeignHost);
    CHECK(post({"Host:", T}) == V::ForeignHost);
    CHECK(post({H, "Host: evil.example", T}) == V::Malformed);
    CHECK(check_api_request(req("GET / HTTP/1.1", {"Host: rebind.evil.example:17421"}), K) == V::ForeignHost);

    // Origin: absent or Orchard's own only.
    CHECK(post({H, T, "Origin: null"}) == V::ForeignOrigin);
    CHECK(post({H, T, "Origin: https://evil.example"}) == V::ForeignOrigin);
    CHECK(post({H, T, "Origin: http://127.0.0.1:8080"}) == V::ForeignOrigin);
    CHECK(post({H, T, "Origin: https://127.0.0.1:17421"}) == V::ForeignOrigin);
    CHECK(post({H, T, "Origin: http://127.0.0.1:17421/"}) == V::ForeignOrigin);
    CHECK(post({H, T, "Origin: http://127.0.0.1:17421.evil.example"}) == V::ForeignOrigin);
    CHECK(post({H, T, "Origin:"}) == V::ForeignOrigin);
    CHECK(post({H, T, "Origin: http://127.0.0.1:17421", "Origin: https://evil.example"}) == V::Malformed);

    // Sec-Fetch-Site: same-origin or a user's own navigation.
    CHECK(post({H, T, "Sec-Fetch-Site: cross-site"}) == V::CrossSite);
    CHECK(post({H, T, "Sec-Fetch-Site: same-site"}) == V::CrossSite);
    CHECK(post({H, T, "Sec-Fetch-Site: Same-Origin"}) == V::CrossSite);
    CHECK(post({H, T, "Sec-Fetch-Site: same-origin", "Sec-Fetch-Site: cross-site"}) == V::Malformed);
    // An <img> on another site: no Origin, but marked cross-site. Even for public files.
    CHECK(check_api_request(req("GET /api/setup/frame HTTP/1.1", {H, T, "Sec-Fetch-Site: cross-site"}), K) == V::CrossSite);
    CHECK(check_api_request(req("GET /ui/app.js HTTP/1.1", {H, "Sec-Fetch-Site: cross-site"}), K) == V::CrossSite);
    CHECK(check_api_request(req("GET / HTTP/1.1", {H, "Origin: null"}), K) == V::ForeignOrigin);

    // The key: absent, wrong, wrong length, wrong place. (A guest request passes Host/Origin.)
    CHECK(post({H}) == V::NoKey);
    CHECK(post({H, "X-Orchard-Token: " + std::string(64, '0')}) == V::NoKey);
    CHECK(post({H, "X-Orchard-Token: " + K.substr(0, 63) + "0"}) == V::NoKey);
    CHECK(post({H, "X-Orchard-Token: " + K.substr(0, 63)}) == V::NoKey);
    CHECK(post({H, "X-Orchard-Token: " + K + "0"}) == V::NoKey);
    CHECK(post({H, "X-Orchard-Token: " + K.substr(0, 1)}) == V::NoKey);
    CHECK(post({H, "X-Orchard-Token: " + K + K}) == V::NoKey);
    CHECK(post({H, "X-Orchard-Token:"}) == V::NoKey);
    CHECK(post({H, "X-Orchard-Token: 0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF"}) == V::NoKey);
    CHECK(post({H, "Authorization: Bearer " + K}) == V::NoKey);
    CHECK(post({H, T, "X-Orchard-Token: " + std::string(64, '0')}) == V::Malformed);
    CHECK(check_api_request(req("POST /api/vm/stop?X-Orchard-Token=" + K + " HTTP/1.1", {H}), K) == V::NoKey);
    CHECK(check_api_request(req("POST /api/vm/stop HTTP/1.1", {H}, "X-Orchard-Token: " + K + "\r\n\r\n"), K) == V::NoKey);
    // No key published (orchardd couldn't): nothing but the static files.
    CHECK(post({H, "X-Orchard-Token:"}, "") == V::NoKey);
    CHECK(post({H, T}, "") == V::NoKey);

    // Only the static UI is open; every /api/ path, OPTIONS and other methods need the key.
    for (const char* p : {"/", "/index.html", "/setup", "/setup.html", "/ui/app.js", "/ui/orchard.png", "/?x=1", "/setup?y"})
        CHECK(check_api_request(req(std::string("GET ") + p + " HTTP/1.1", {H}), K) == V::Allow);
    for (const char* line : {"GET /api/health HTTP/1.1", "GET /api/share HTTP/1.1", "GET /api/setup/frame HTTP/1.1",
                             "GET /api/apps/icon?id=com.apple.Safari HTTP/1.1", "POST / HTTP/1.1", "POST /ui/app.js HTTP/1.1",
                             "OPTIONS /api/vm/stop HTTP/1.1", "HEAD / HTTP/1.1", "GET /ui HTTP/1.1", "GET /uix/a HTTP/1.1",
                             "GET http://127.0.0.1:17421/ HTTP/1.1", "GET /api/../ HTTP/1.1"})
        CHECK(check_api_request(req(line, {H}), K) == V::NoKey);
    CHECK(check_api_request(req("GET /api/apps/icon?id=x HTTP/1.1", {H, T}), K) == V::Allow);

    // Not HTTP.
    CHECK(check_api_request("", K) == V::Malformed);
    CHECK(check_api_request("GET / HTTP/1.1\r\nHost: 127.0.0.1:17421\r\n", K) == V::Malformed);   // unfinished head
    CHECK(check_api_request(req("GET /", {H}), K) == V::Malformed);
    CHECK(check_api_request(req("GET / HTTP/1.1", {H, "no colon"}), K) == V::Malformed);
    CHECK(check_api_request("\r\n\r\n", K) == V::Malformed);

    CHECK(api_key_matches(K, K));
    CHECK(!api_key_matches("", K));
    CHECK(!api_key_matches(K, ""));
    CHECK(!api_key_matches("", ""));

    // Publishing and reading the key, under a name of this test's own.
    {
        const std::wstring name = L"Local\\Orchard-ApiKey-test-" + std::to_wstring(GetCurrentProcessId());
        std::string key, error, read;
        CHECK(!read_api_key(read, name.c_str()) && read.empty());
        CHECK(publish_api_key(key, error, name.c_str()));
        CHECK(key.size() == kApiKeyChars);
        for (char c : key) CHECK((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
        CHECK(read_api_key(read, name.c_str()) && read == key);
        CHECK(check_api_request(req("POST /api/vm/stop HTTP/1.1", {H, std::string(kApiKeyHeader) + ": " + read}), key) == V::Allow);
        // A taken name is refused: the key must never go into someone else's section.
        std::string second, second_error;
        CHECK(!publish_api_key(second, second_error, name.c_str()) && second.empty() && !second_error.empty());
        CHECK(read_api_key(read, name.c_str()) && read == key);
        // A fresh key each run.
        const std::wstring other = name + L"-b";
        CHECK(publish_api_key(second, second_error, other.c_str()) && second != key);
        // Only this user, nothing inherited: one ACE, for our SID.
        HANDLE map = OpenFileMappingW(READ_CONTROL, FALSE, name.c_str());
        CHECK(map != nullptr);
        PACL dacl = nullptr;
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (map && GetSecurityInfo(map, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &sd) == ERROR_SUCCESS) {
            CHECK(dacl && dacl->AceCount == 1);
            void* ace = nullptr;
            HANDLE token = nullptr;
            char buf[256]{};
            DWORD size = 0;
            if (dacl && GetAce(dacl, 0, &ace) && OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) &&
                GetTokenInformation(token, TokenUser, buf, sizeof(buf), &size)) {
                auto* allowed = static_cast<ACCESS_ALLOWED_ACE*>(ace);
                CHECK(allowed->Header.AceType == ACCESS_ALLOWED_ACE_TYPE);
                CHECK(EqualSid(&allowed->SidStart, reinterpret_cast<TOKEN_USER*>(buf)->User.Sid));
            } else {
                CHECK(!"read the DACL");
            }
            if (token) CloseHandle(token);
            LocalFree(sd);
        } else {
            CHECK(!"GetSecurityInfo");
        }
        // Medium integrity, no read up: a same-user low-integrity sandbox can't read it.
        PACL sacl = nullptr;
        sd = nullptr;
        if (map && GetSecurityInfo(map, SE_KERNEL_OBJECT, LABEL_SECURITY_INFORMATION, nullptr, nullptr, nullptr, &sacl, &sd) == ERROR_SUCCESS) {
            void* ace = nullptr;
            CHECK(sacl && sacl->AceCount == 1 && GetAce(sacl, 0, &ace));
            if (ace) {
                auto* label = static_cast<SYSTEM_MANDATORY_LABEL_ACE*>(ace);
                CHECK(label->Header.AceType == SYSTEM_MANDATORY_LABEL_ACE_TYPE);
                CHECK(label->Mask & SYSTEM_MANDATORY_LABEL_NO_READ_UP);
                auto* sid = reinterpret_cast<PSID>(&label->SidStart);
                CHECK(*GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1) == SECURITY_MANDATORY_MEDIUM_RID);
            }
            LocalFree(sd);
        } else {
            CHECK(!"read the integrity label");
        }
        if (map) CloseHandle(map);
    }

    if (failures) { std::cerr << failures << " API auth check(s) failed\n"; return 1; }
    std::cout << "API auth tests passed\n";
    return 0;
}
