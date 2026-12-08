#include "orchard/updater.hpp"
#include "orchard/version.hpp"

#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <softpub.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "wintrust.lib")

namespace fs = std::filesystem;

namespace orchard::runtime {
namespace {

constexpr const wchar_t* kHost = L"api.github.com";
// Where this build's releases come from, as GitHub "owner/name": Orchard's own releases (never
// upstream WSM's, which share the installer AppId and would replace Orchard). A build can point
// elsewhere with /DORCHARD_RELEASE_REPO="owner/name" (and /DORCHARD_WINGET_ID="..." if it is on winget).
#ifndef ORCHARD_RELEASE_REPO
#define ORCHARD_RELEASE_REPO "KingCreeper531/Orchard"
#endif
// The installer's release asset: Orchard-Setup-<version>.exe (packaging/build-installer.ps1).
constexpr const char* kInstallerPrefix = "Orchard-Setup-";
#ifndef ORCHARD_WINGET_ID
#define ORCHARD_WINGET_ID ""
#endif
constexpr const char* kReleaseRepo = ORCHARD_RELEASE_REPO;
constexpr const char* kWingetId = ORCHARD_WINGET_ID;

// A fork that signs its releases puts its key here (packaging\sign-update.ps1 -NewKey prints it),
// or passes /DORCHARD_UPDATE_PUBLIC_KEY="..." to the compiler. Empty: releases need no signature,
// exactly as before (upstream publishes none).
// Orchard's release key: every Orchard release carries Orchard-Setup-<version>.exe.sig made with it.
#ifndef ORCHARD_UPDATE_PUBLIC_KEY
#define ORCHARD_UPDATE_PUBLIC_KEY "c95DINaXNBu6FOPHV225eYDwXGRgKORNlNkl788oPpintSMHCKhqhlBd1ThxrQNLZjbHQnwK5RU9+NifW+Fndg=="
#endif
constexpr const char* kUpdatePublicKey = ORCHARD_UPDATE_PUBLIC_KEY;
// Optional Authenticode pin: the installer must be validly signed by this publisher (the
// certificate's display name). Empty: a valid signature or none.
#ifndef ORCHARD_UPDATE_PUBLISHER
#define ORCHARD_UPDATE_PUBLISHER ""
#endif
constexpr const char* kUpdatePublisher = ORCHARD_UPDATE_PUBLISHER;

int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// jesc that keeps line breaks (as \n), for release notes.
std::string jesc_lines(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if (c == '\n') o += "\\n";
        else if (c == '\t') o += ' ';
        else if (static_cast<unsigned char>(c) >= 0x20) o += c;
    }
    return o;
}

std::string jesc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if (static_cast<unsigned char>(c) >= 0x20) o += c;
    }
    return o;
}

// HTTPS GET with redirects (release assets redirect to GitHub's object storage). Writes the
// body to `file` when given, else returns it in `body`. Only https URLs are followed.
bool https_get(const std::wstring& url, std::string* body, const std::wstring& file, uint64_t max_bytes, std::string& error) {
    URL_COMPONENTS uc{}; uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[4096] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 4095;
    wchar_t extra[2048] = {};
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2047;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) { error = "Bad update address."; return false; }
    HINTERNET session = WinHttpOpen(L"Orchard-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { error = "Windows' HTTP client isn't available."; return false; }
    WinHttpSetTimeouts(session, 10000, 15000, 30000, 60000);
    HINTERNET connect = WinHttpConnect(session, host, uc.nPort, 0);
    std::wstring object = std::wstring(path) + extra;
    HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER,
                                                     WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
    bool ok = false;
    if (request) {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
        WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
        const wchar_t* headers = L"Accept: application/vnd.github+json, application/octet-stream\r\n";
        if (WinHttpSendRequest(request, headers, static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(request, nullptr)) {
            DWORD status = 0, len = sizeof(status);
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &status, &len, WINHTTP_NO_HEADER_INDEX);
            if (status == 200) {
                std::ofstream out;
                if (!file.empty()) out.open(fs::path(file), std::ios::binary | std::ios::trunc);
                uint64_t total = 0;
                ok = file.empty() || static_cast<bool>(out);
                for (DWORD avail = 0; ok && WinHttpQueryDataAvailable(request, &avail) && avail;) {
                    std::vector<char> buf(avail);
                    DWORD got = 0;
                    if (!WinHttpReadData(request, buf.data(), avail, &got)) { ok = false; break; }
                    total += got;
                    if (total > max_bytes) { ok = false; error = "The update is larger than expected."; break; }
                    if (file.empty()) body->append(buf.data(), got);
                    else out.write(buf.data(), got);
                }
                if (!file.empty()) { out.close(); ok = ok && static_cast<bool>(out); }
                if (!ok && error.empty()) error = "The download was interrupted.";
            } else {
                error = status == 404 ? "No Orchard release was found." : "GitHub answered with HTTP " + std::to_string(status) + ".";
            }
        } else {
            error = "Orchard couldn't reach GitHub. Check the internet connection.";
        }
    } else {
        error = "Orchard couldn't reach GitHub.";
    }
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return ok;
}

std::string json_string_after(const std::string& json, const std::string& key, size_t from = 0, size_t* at = nullptr) {
    const std::string k = "\"" + key + "\"";
    size_t p = json.find(k, from);
    if (p == std::string::npos) return {};
    p = json.find(':', p + k.size());
    if (p == std::string::npos) return {};
    p = json.find('"', p);
    if (p == std::string::npos) return {};
    const size_t e = json.find('"', p + 1);
    if (e == std::string::npos) return {};
    if (at) *at = p;
    return json.substr(p + 1, e - p - 1);
}

// SHA-256 of a file (when `file` is set) or of `data`.
bool sha256(const fs::path* file, const std::string& data, unsigned char digest[32]) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
    bool ok = BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    if (file) {
        std::ifstream in(*file, std::ios::binary);
        ok = ok && static_cast<bool>(in);
        std::vector<char> buf(1 << 20);
        while (ok && in) {
            in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            const auto n = in.gcount();
            if (n > 0) ok = BCryptHashData(hash, reinterpret_cast<PUCHAR>(buf.data()), static_cast<ULONG>(n), 0) == 0;
        }
    } else if (ok && !data.empty()) {
        ok = BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), static_cast<ULONG>(data.size()), 0) == 0;
    }
    ok = ok && BCryptFinishHash(hash, digest, 32, 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool sha256_file(const fs::path& file, std::string& hex) {
    unsigned char digest[32] = {};
    if (!sha256(&file, {}, digest)) return false;
    char h[65] = {};
    for (int i = 0; i < 32; ++i) snprintf(h + i * 2, 3, "%02x", digest[i]);
    hex = h;
    return true;
}

std::vector<unsigned char> from_base64(const std::string& b64) {
    DWORD n = 0;
    if (b64.empty() || !CryptStringToBinaryA(b64.c_str(), static_cast<DWORD>(b64.size()), CRYPT_STRING_BASE64, nullptr, &n, nullptr, nullptr))
        return {};
    std::vector<unsigned char> out(n);
    if (!CryptStringToBinaryA(b64.c_str(), static_cast<DWORD>(b64.size()), CRYPT_STRING_BASE64, out.data(), &n, nullptr, nullptr))
        return {};
    out.resize(n);
    return out;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

int run_capture(const std::wstring& cmdline, std::string& out, DWORD timeout_ms) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    std::wstring cl = cmdline;
    if (!CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(rd); CloseHandle(wr); return -1;
    }
    CloseHandle(wr);
    const auto deadline = GetTickCount64() + timeout_ms;
    char buf[4096]; DWORD n = 0, avail = 0;
    for (;;) {
        while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail && ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n)
            if (out.size() < (1 << 20)) out.append(buf, n);
        if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) break;
        if (GetTickCount64() > deadline) { TerminateProcess(pi.hProcess, 1); break; }
    }
    while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail && ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n) out.append(buf, n);
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(rd); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

// A process that outlives orchardd: no handle inheritance, outside orchardd's job, no console window.
// Started in the system folder: a working folder inside the installation would keep setup from
// moving it (Programs\WSM to Programs\Orchard).
bool launch_detached(const std::wstring& cmdline) {
    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring cl = cmdline;
    wchar_t sys[MAX_PATH] = {};
    const wchar_t* cwd = GetSystemDirectoryW(sys, MAX_PATH) ? sys : nullptr;
    BOOL ok = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, FALSE,
                             CREATE_NO_WINDOW | CREATE_BREAKAWAY_FROM_JOB | CREATE_NEW_PROCESS_GROUP, nullptr, cwd, &si, &pi);
    if (!ok) ok = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP,
                                 nullptr, cwd, &si, &pi);
    if (!ok) return false;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}

std::wstring system_cmd() {
    wchar_t dir[MAX_PATH] = {};
    GetSystemDirectoryW(dir, MAX_PATH);
    return std::wstring(dir) + L"\\cmd.exe";
}

} // namespace

int compare_versions(const std::string& a, const std::string& b) {
    auto parts = [](const std::string& v) {
        std::vector<long> out;
        long cur = -1;
        for (char c : v) {
            if (c >= '0' && c <= '9') cur = (cur < 0 ? 0 : cur) * 10 + (c - '0');
            else if (c == '.' || c == '-' || c == '+') { if (cur >= 0) out.push_back(cur); cur = -1; if (c != '.') break; }
        }
        if (cur >= 0) out.push_back(cur);
        return out;
    };
    auto x = parts(a), y = parts(b);
    for (size_t i = 0; i < std::max(x.size(), y.size()); ++i) {
        const long p = i < x.size() ? x[i] : 0, q = i < y.size() ? y[i] : 0;
        if (p != q) return p < q ? -1 : 1;
    }
    // Same numbers: a pre-release ("0.2.7-dev") comes before its release ("0.2.7"), so a
    // development build is offered the real release. Build metadata ("+abc") doesn't count.
    auto pre = [](const std::string& v) {
        const auto dash = v.find('-'), plus = v.find('+');
        return dash != std::string::npos && (plus == std::string::npos || dash < plus);
    };
    if (pre(a) != pre(b)) return pre(a) ? -1 : 1;
    if (!pre(a)) return 0;
    // Both pre-releases of the same version: "beta1" < "beta3" (no number counts as 0), so the
    // beta channel offers the next beta. Different labels ("dev" and "rc1") have no order.
    auto label = [](const std::string& v, long& number) {
        const size_t end = std::min(v.find('+'), v.size());
        size_t i = v.find('-') + 1;
        std::string name;
        for (; i < end && std::isalpha(static_cast<unsigned char>(v[i])); ++i)
            name += static_cast<char>(std::tolower(static_cast<unsigned char>(v[i])));
        while (i < end && (v[i] == '.' || v[i] == '-' || v[i] == '_')) ++i;   // "beta.2", "beta-2"
        number = 0;
        for (; i < end && v[i] >= '0' && v[i] <= '9'; ++i) number = number * 10 + (v[i] - '0');
        return name;
    };
    long m = 0, n = 0;
    if (label(a, m) != label(b, n) || m == n) return 0;
    return m < n ? -1 : 1;
}

std::string update_signed_message(const std::string& asset_name, const std::string& sha256_hex) {
    std::string hex = sha256_hex;
    for (auto& c : hex) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return "wsm-update-v1\n" + asset_name + "\n" + hex + "\n";
}

bool verify_update_signature(const std::string& asset_name, const std::string& sha256_hex,
                             const std::string& signature_b64, const std::string& public_key_b64, std::string& error) {
    const auto key = from_base64(public_key_b64);
    const auto sig = from_base64(signature_b64);
    if (key.size() != 64) { error = "This build's update key is malformed."; return false; }
    if (sig.size() != 64) { error = "The update's signature is malformed."; return false; }
    if (sha256_hex.size() != 64 || asset_name.empty()) { error = "The update can't be checked."; return false; }
    unsigned char digest[32] = {};
    if (!sha256(nullptr, update_signed_message(asset_name, sha256_hex), digest)) { error = "Windows' cryptography isn't available."; return false; }
    // BCRYPT_ECCPUBLIC_BLOB: header, then X and Y.
    std::vector<unsigned char> blob(sizeof(BCRYPT_ECCKEY_BLOB) + 64);
    auto* hdr = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(blob.data());
    hdr->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    hdr->cbKey = 32;
    std::copy(key.begin(), key.end(), blob.begin() + sizeof(BCRYPT_ECCKEY_BLOB));
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE handle = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) == 0 &&
              BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &handle, blob.data(), static_cast<ULONG>(blob.size()), 0) == 0;
    if (!ok) error = "This build's update key is malformed.";
    else if (BCryptVerifySignature(handle, nullptr, digest, sizeof(digest), const_cast<PUCHAR>(sig.data()),
                                   static_cast<ULONG>(sig.size()), 0) != 0) {
        ok = false;
        error = "The update isn't signed with Orchard's update key.";
    }
    if (handle) BCryptDestroyKey(handle);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

Authenticode check_authenticode(const std::wstring& file, std::string& publisher, std::string& detail) {
    publisher.clear();
    detail.clear();
    WINTRUST_FILE_INFO fi{};
    fi.cbStruct = sizeof(fi);
    fi.pcwszFilePath = file.c_str();
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_DATA wd{};
    wd.cbStruct = sizeof(wd);
    wd.dwUIChoice = WTD_UI_NONE;
    wd.fdwRevocationChecks = WTD_REVOKE_NONE;
    wd.dwUnionChoice = WTD_CHOICE_FILE;
    wd.pFile = &fi;
    wd.dwStateAction = WTD_STATEACTION_VERIFY;
    wd.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;   // offline: never waits on a certificate server
    const LONG st = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wd);
    const DWORD last = GetLastError();
    Authenticode result = Authenticode::Untrusted;
    if (st == ERROR_SUCCESS) {
        result = Authenticode::Trusted;
        if (CRYPT_PROVIDER_DATA* pd = WTHelperProvDataFromStateData(wd.hWVTStateData)) {
            CRYPT_PROVIDER_SGNR* sg = WTHelperGetProvSignerFromChain(pd, 0, FALSE, 0);
            if (sg && sg->csCertChain && sg->pasCertChain && sg->pasCertChain[0].pCert) {
                wchar_t name[256] = {};
                CertGetNameStringW(sg->pasCertChain[0].pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, 256);
                publisher = narrow(name);
            }
        }
    } else if (st == TRUST_E_SUBJECT_FORM_UNKNOWN || st == TRUST_E_PROVIDER_UNKNOWN ||
               (st == TRUST_E_NOSIGNATURE && (last == static_cast<DWORD>(TRUST_E_NOSIGNATURE) ||
                                               last == static_cast<DWORD>(TRUST_E_SUBJECT_FORM_UNKNOWN) ||
                                               last == static_cast<DWORD>(TRUST_E_PROVIDER_UNKNOWN)))) {
        // No signature at all (Microsoft's documented way to tell it from a damaged one).
        result = Authenticode::Unsigned;
    }
    if (result == Authenticode::Untrusted) {
        char b[32];
        snprintf(b, sizeof(b), "0x%08lx", static_cast<unsigned long>(st));
        detail = b;
    }
    wd.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wd);
    return result;
}

bool verify_installer(const std::wstring& file, const std::string& asset_name, const std::string& signature_b64,
                      const UpdateTrust& trust, std::string& error) {
    std::string publisher, detail;
    const Authenticode ac = check_authenticode(file, publisher, detail);
    if (ac == Authenticode::Untrusted) {
        error = "The update's digital signature is broken or not trusted (" + detail + ").";
        return false;
    }
    if (!trust.publisher.empty() && (ac != Authenticode::Trusted || publisher != trust.publisher)) {
        error = ac == Authenticode::Trusted ? "The update is signed by " + publisher + ", not by " + trust.publisher + "."
                                            : "The update isn't signed by " + trust.publisher + ".";
        return false;
    }
    if (!trust.public_key_b64.empty()) {
        if (signature_b64.empty()) { error = "The release has no update signature (" + asset_name + ".sig)."; return false; }
        std::string hex;
        const fs::path p(file);
        if (!sha256_file(p, hex)) { error = "The downloaded update can't be read."; return false; }
        if (!verify_update_signature(asset_name, hex, signature_b64, trust.public_key_b64, error)) return false;
    }
    return true;
}

UpdateTrust update_trust() { return {kUpdatePublicKey, kUpdatePublisher}; }

bool release_source_valid(const std::string& repo) {
    const size_t slash = repo.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 == repo.size() || repo.find('/', slash + 1) != std::string::npos)
        return false;
    for (char c : repo)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' || c == '/')) return false;
    return true;
}

std::string release_source() { return release_source_valid(kReleaseRepo) ? kReleaseRepo : ""; }

ReleaseInfo parse_release(const std::string& body, bool exact_installer) {
    ReleaseInfo r;
    std::string tag = json_string_after(body, "tag_name");
    while (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V')) tag.erase(0, 1);
    r.version = tag;
    // GitHub writes "draft" before the release notes, so the first one is the release's own.
    const size_t draft_at = body.find("\"draft\"");
    if (draft_at != std::string::npos) {
        size_t p = body.find(':', draft_at + 7);
        while (p != std::string::npos && ++p < body.size() && std::isspace(static_cast<unsigned char>(body[p]))) {}
        r.draft = p != std::string::npos && body.compare(p, 4, "true") == 0;
    }
    r.notes = release_notes(body);
    // The Windows installer asset: Orchard-Setup-<version>.exe.
    const std::string wanted = kInstallerPrefix + tag + ".exe";
    for (size_t from = 0;;) {
        size_t at = 0;
        const std::string url = json_string_after(body, "browser_download_url", from, &at);
        if (url.empty()) break;
        from = at + 1;
        const std::string name = url.substr(url.find_last_of('/') + 1);
        if (name.rfind(kInstallerPrefix, 0) != 0 || name.size() < 5 || name.substr(name.size() - 4) != ".exe") continue;
        // The signature covers the name the tag gives (see install()), so on the beta channel,
        // where any release may win, an installer under another name would never verify.
        if (exact_installer && name != wanted) continue;
        if (url.rfind("https://github.com/", 0) != 0) continue;
        r.installer_url = url;
        // Fields of the same asset come before browser_download_url.
        const size_t asset_start = body.rfind("\"url\"", at);
        const size_t size_at = body.rfind("\"size\":", at);
        if (size_at != std::string::npos && (asset_start == std::string::npos || size_at > asset_start))
            r.installer_size = std::strtoull(body.c_str() + size_at + 7, nullptr, 10);
        size_t digest_at = 0;
        const std::string digest = json_string_after(body, "digest", asset_start == std::string::npos ? 0 : asset_start, &digest_at);
        if (digest_at < at && digest.rfind("sha256:", 0) == 0) r.installer_sha256 = digest.substr(7);
        break;
    }
    // Its detached signature, "<installer>.sig" in the same release.
    if (!r.installer_url.empty())
        for (size_t from = 0;;) {
            size_t at = 0;
            const std::string url = json_string_after(body, "browser_download_url", from, &at);
            if (url.empty()) break;
            from = at + 1;
            if (url == r.installer_url + ".sig" && url.rfind("https://github.com/", 0) == 0) { r.installer_sig_url = url; break; }
        }
    return r;
}

bool pick_beta_release(const std::string& releases_json, ReleaseInfo& out) {
    bool found = false;
    // /releases is an array of release objects. Cut out each top-level object, skipping braces
    // and quotes inside strings: release notes are free text and may contain either.
    int depth = 0;
    bool in_string = false, escaped = false;
    size_t start = 0;
    for (size_t i = 0; i < releases_json.size(); ++i) {
        const char c = releases_json[i];
        if (in_string) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') in_string = true;
        else if (c == '{') { if (depth++ == 0) start = i; }
        else if (c == '}' && depth > 0 && --depth == 0) {
            const ReleaseInfo r = parse_release(releases_json.substr(start, i - start + 1), true);
            // A beta build insists on the signature even before downloading: without it the
            // install would only fail later, after macOS was shut down for it.
            if (r.draft || r.version.empty() || r.installer_url.empty() || r.installer_sig_url.empty()) continue;
            if (!found || compare_versions(r.version, out.version) > 0) { out = r; found = true; }
        }
    }
    return found;
}

std::string release_notes(const std::string& json, size_t max) {
    // The release's own "body": a string value (assets and authors have none).
    for (size_t at = 0; (at = json.find("\"body\"", at)) != std::string::npos; at += 6) {
        size_t p = at + 6;
        while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
        if (p >= json.size() || json[p] != ':') continue;
        ++p;
        while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
        if (p >= json.size() || json[p] != '"') return {};   // null: no notes
        std::string out;
        for (++p; p < json.size() && json[p] != '"' && out.size() < max; ++p) {
            if (json[p] != '\\') { out += json[p]; continue; }
            if (++p >= json.size()) break;
            switch (json[p]) {
                case 'n': out += '\n'; break;
                case 'r': break;
                case 't': out += '\t'; break;
                case 'b': case 'f': break;
                case 'u': {
                    if (p + 4 >= json.size()) return out;
                    unsigned cp = static_cast<unsigned>(std::strtoul(json.substr(p + 1, 4).c_str(), nullptr, 16));
                    p += 4;
                    // A surrogate pair (emoji) becomes one code point.
                    if (cp >= 0xD800 && cp < 0xDC00 && p + 6 < json.size() && json[p + 1] == '\\' && json[p + 2] == 'u') {
                        const unsigned lo = static_cast<unsigned>(std::strtoul(json.substr(p + 3, 4).c_str(), nullptr, 16));
                        if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); p += 6; }
                    }
                    if (cp < 0x80) out += static_cast<char>(cp);
                    else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
                    else if (cp < 0x10000) { out += static_cast<char>(0xE0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
                    else { out += static_cast<char>(0xF0 | (cp >> 18)); out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
                    break;
                }
                default: out += json[p];   // quote, backslash, slash
            }
        }
        return out;
    }
    return {};
}

bool update_offered(const ReleaseInfo& release, const std::string& current) {
    return !release.version.empty() && compare_versions(release.version, current) > 0 && !release.installer_url.empty();
}

Updater::Updater(std::string orchard_root) : root_(std::move(orchard_root)) {
    st_.current = kOrchardVersion;
    st_.enabled = !release_source().empty();
    std::error_code ec;
    st_.automatic = fs::exists(root_ + "\\runtime\\config\\auto-update", ec);
    st_.beta = fs::exists(root_ + "\\runtime\\config\\update-beta", ec);
    std::ifstream last(root_ + "\\runtime\\config\\update-checked");
    last >> st_.checked_at;
}

Updater::~Updater() {
    if (worker_.joinable()) worker_.join();
}

UpdateState Updater::state() const {
    std::lock_guard<std::mutex> l(mu_);
    return st_;
}

std::string Updater::state_json() const {
    const UpdateState s = state();
    std::ostringstream o;
    o << "{\"current\":\"" << jesc(s.current) << "\",\"latest\":\"" << jesc(s.latest) << "\",\"available\":"
      << (s.available ? "true" : "false") << ",\"checking\":" << (s.checking ? "true" : "false")
      << ",\"installing\":" << (s.installing ? "true" : "false") << ",\"automatic\":" << (s.automatic ? "true" : "false")
      << ",\"beta\":" << (s.beta ? "true" : "false") << ",\"notes\":\"" << jesc_lines(s.notes) << "\""
      << ",\"winget\":" << (s.winget ? "true" : "false") << ",\"checked_at\":" << s.checked_at
      << ",\"error\":\"" << jesc(s.error) << "\",\"enabled\":" << (s.enabled ? "true" : "false")
      << ",\"source\":\"" << jesc(kReleaseRepo) << "\"}";
    return o.str();
}

void Updater::set_automatic(bool on) {
    std::error_code ec;
    const std::string marker = root_ + "\\runtime\\config\\auto-update";
    if (on) { fs::create_directories(root_ + "\\runtime\\config", ec); std::ofstream(marker) << "on\n"; }
    else fs::remove(marker, ec);
    std::lock_guard<std::mutex> l(mu_);
    st_.automatic = on;
}

bool Updater::beta_channel() const {
    std::lock_guard<std::mutex> l(mu_);
    return st_.beta;
}

bool Updater::set_beta_channel(bool on, std::string& error) {
    std::error_code ec;
    const std::string dir = root_ + "\\runtime\\config", marker = dir + "\\update-beta";
    if (on) {
        fs::create_directories(dir, ec);
        std::ofstream f(marker);
        f << "on\n";
        f.close();
        if (!f) { error = "Orchard couldn't save the update channel."; return false; }
    } else if (!fs::remove(marker, ec) && ec) {
        error = "Orchard couldn't save the update channel.";
        return false;
    }
    std::lock_guard<std::mutex> l(mu_);
    if (st_.beta == on) return true;
    st_.beta = on;
    // What the other channel found doesn't apply here: a beta offered there must not be installed
    // (automatically or not) after going back to stable. checked_at 0 makes tick() check again
    // soon even if nobody asks.
    st_.latest.clear();
    st_.available = false;
    st_.installer_url.clear(); st_.installer_size = 0; st_.installer_sha256.clear(); st_.installer_sig_url.clear(); st_.notes.clear();
    st_.winget = false;
    st_.error.clear();
    st_.checked_at = 0;
    return true;
}

bool Updater::detect_winget() const {
    if (!*kWingetId) return false;
    std::string out;
    const int rc = run_capture(L"winget list --id " + widen(kWingetId) + L" -e --accept-source-agreements --disable-interactivity", out, 60000);
    return rc == 0 && out.find(kWingetId) != std::string::npos;
}

void Updater::check_async() {
    if (!st_.enabled) return;   // set once in the constructor
    if (busy_.exchange(true)) return;
    if (worker_.joinable()) worker_.join();
    { std::lock_guard<std::mutex> l(mu_); st_.checking = true; st_.error.clear(); }
    // A check whose channel was switched while it ran is dropped and made again for the new one.
    worker_ = std::thread([this] { while (!check_now()) {} busy_ = false; });
}

bool Updater::check_now() {
    UpdateState next;
    {
        std::lock_guard<std::mutex> l(mu_);
        next = st_;
    }
    const bool beta = next.beta;
    std::string body, error;
    // Stable: /releases/latest, which never names a pre-release. Beta: the newest releases, to
    // choose from (pick_beta_release).
    const bool got = https_get(std::wstring(L"https://") + kHost + L"/repos/" + widen(release_source()) +
                                   (beta ? L"/releases?per_page=20" : L"/releases/latest"),
                               &body, L"", 4u << 20, error);
    next.checking = false;
    next.checked_at = unix_now();
    if (!got) {
        next.error = error;
    } else {
        ReleaseInfo rel;
        if (beta) pick_beta_release(body, rel);
        else rel = parse_release(body);
        next.latest = rel.version;
        next.error.clear();
        next.installer_url = rel.installer_url;
        next.installer_size = rel.installer_size;
        next.installer_sha256 = rel.installer_sha256;
        next.installer_sig_url = rel.installer_sig_url;
        next.notes = rel.notes;
        next.available = update_offered(rel, next.current);
        // winget installs what its manifest names, out of reach of these checks: a build that pins
        // a key or publisher always downloads and checks the installer itself. winget's manifest
        // is a stable release, so the beta channel never goes through it.
        const UpdateTrust trust = update_trust();
        next.winget = false;
        if (next.available && !beta && trust.public_key_b64.empty() && trust.publisher.empty()) next.winget = detect_winget();
    }
    std::lock_guard<std::mutex> l(mu_);
    if (st_.beta != beta) return false;   // set_beta_channel() ran meanwhile: this answer is for the other channel
    std::ofstream(root_ + "\\runtime\\config\\update-checked") << next.checked_at << "\n";
    next.automatic = st_.automatic;   // switched in Settings while the check ran
    st_ = next;
    return true;
}

void Updater::tick(bool runtime_stopped) {
    UpdateState s = state();
    if (!s.enabled || s.checking || s.installing) return;
    if (unix_now() - s.checked_at > 24 * 3600) { check_async(); return; }
    if (s.available && s.automatic && runtime_stopped) {
        std::string error;
        install(error);
    }
}

bool Updater::install(std::string& error) {
    UpdateState s = state();
    if (!s.enabled) { error = kUpdatesOffMessage; return false; }
    if (!s.available) { error = "Orchard is up to date."; return false; }
    if (s.installing) { error = "The update is already being installed."; return false; }
    { std::lock_guard<std::mutex> l(mu_); st_.installing = true; st_.error.clear(); }
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const fs::path bin = fs::path(exe).parent_path();
    const std::wstring manager = (bin / L"OrchardManager.exe").wstring();
    std::wstring cmd;
    if (s.winget) {
        cmd = L"\"" + system_cmd() + L"\" /c winget upgrade --id " + widen(kWingetId) +
              L" -e --silent --accept-package-agreements --accept-source-agreements --disable-interactivity"
              L" --override \"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /UPGRADE=1\" & start \"\" \"" + manager + L"\"";
    } else {
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        const fs::path dir = fs::path(tmp) / L"Orchard-Update";
        std::error_code ec;
        fs::create_directories(dir, ec);
        const fs::path setup = dir / (widen(kInstallerPrefix) + widen(s.latest) + L".exe");
        std::string dl_error;
        bool ok = https_get(widen(s.installer_url), nullptr, setup.wstring(), 1ull << 31, dl_error);
        if (ok && s.installer_size && fs::file_size(setup, ec) != s.installer_size) { ok = false; dl_error = "The downloaded update is incomplete."; }
        if (ok && !s.installer_sha256.empty()) {
            std::string hex;
            if (!sha256_file(setup, hex) || hex != s.installer_sha256) { ok = false; dl_error = "The downloaded update didn't match its published checksum."; }
        }
        if (ok) {
            // Beyond the checksum: Authenticode when present, and this build's key / publisher pin.
            // The signature covers the name the tag says, so an older installer can't pose as new.
            const UpdateTrust trust = update_trust();
            std::string sig;
            if (!trust.public_key_b64.empty() && !s.installer_sig_url.empty() &&
                !https_get(widen(s.installer_sig_url), &sig, L"", 4096, dl_error))
                ok = false;
            if (ok) ok = verify_installer(setup.wstring(), kInstallerPrefix + s.latest + ".exe", sig, trust, dl_error);
        }
        if (!ok) {
            fs::remove(setup, ec);
            std::lock_guard<std::mutex> l(mu_);
            st_.installing = false; st_.error = dl_error; error = dl_error;
            return false;
        }
        const fs::path app = bin.parent_path();
        // /MOVE=1: an installation still in the folder from before the rename (Programs\WSM) moves
        // to Programs\Orchard, and setup starts Orchard there; otherwise it is started here. When
        // the folder can't move (open in File Explorer), setup replaces nothing and fails; then it
        // updates in place, and the move waits for the next update.
        const std::wstring run = L"\"" + setup.wstring() + L"\" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /UPGRADE=1 ";
        cmd = L"\"" + system_cmd() + L"\" /c \"" + run + L"/MOVE=1 /DIR=\"" + app.wstring() + L"\" || " +
              run + L"/DIR=\"" + app.wstring() + L"\" & if exist \"" + manager + L"\" start \"\" \"" + manager + L"\"\"";
    }
    if (!launch_detached(cmd)) {
        std::lock_guard<std::mutex> l(mu_);
        st_.installing = false; st_.error = "The update couldn't be started."; error = st_.error;
        return false;
    }
    return true;
}

} // namespace orchard::runtime
