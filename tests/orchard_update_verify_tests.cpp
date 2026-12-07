// Update integrity beyond the published SHA-256: release signatures (ECDSA P-256 via CNG),
// Authenticode, and packaging\sign-update.ps1 producing what the updater accepts.
#include "orchard/updater.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(lib, "crypt32.lib")

namespace fs = std::filesystem;
using namespace orchard::runtime;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "Update verify test failed at " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

static std::string b64(const unsigned char* p, size_t n) {
    DWORD len = 0;
    CryptBinaryToStringA(p, static_cast<DWORD>(n), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &len);
    std::string s(len, '\0');
    CryptBinaryToStringA(p, static_cast<DWORD>(n), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, s.data(), &len);
    s.resize(len);
    return s;
}

static void sha256(const std::string& data, unsigned char out[32]) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    BCryptHash(alg, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), static_cast<ULONG>(data.size()), out, 32);
    BCryptCloseAlgorithmProvider(alg, 0);
}

static std::string hex_of(const unsigned char* d, size_t n) {
    std::string h;
    char b[3];
    for (size_t i = 0; i < n; ++i) { snprintf(b, sizeof(b), "%02x", d[i]); h += b; }
    return h;
}

// A fresh P-256 key in CNG; signs like sign-update.ps1 does.
struct TestKey {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    std::string public_b64;
    TestKey() {
        BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0);
        BCryptGenerateKeyPair(alg, &key, 256, 0);
        BCryptFinalizeKeyPair(key, 0);
        ULONG n = 0;
        BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, nullptr, 0, &n, 0);
        std::vector<unsigned char> blob(n);
        BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob.data(), n, &n, 0);
        public_b64 = b64(blob.data() + sizeof(BCRYPT_ECCKEY_BLOB), 64);   // X || Y
    }
    ~TestKey() { BCryptDestroyKey(key); BCryptCloseAlgorithmProvider(alg, 0); }
    std::string sign(const std::string& message) const {
        unsigned char digest[32];
        sha256(message, digest);
        unsigned char sig[64];
        ULONG n = 0;
        if (BCryptSignHash(key, nullptr, digest, 32, sig, 64, &n, 0) != 0 || n != 64) return {};
        return b64(sig, 64);
    }
};

static std::string run_capture(const std::wstring& cmdline) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    CreatePipe(&rd, &wr, &sa, 0);
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = wr; si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    std::wstring cl = cmdline;
    std::string out;
    if (CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(wr); wr = nullptr;
        char buf[4096]; DWORD got = 0;
        while (ReadFile(rd, buf, sizeof(buf), &got, nullptr) && got) out.append(buf, got);
        WaitForSingleObject(pi.hProcess, 60000);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
    if (wr) CloseHandle(wr);
    CloseHandle(rd);
    return out;
}

static std::string last_line(const std::string& s) {
    std::istringstream in(s);
    std::string line, last;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) last = line;
    }
    return last;
}

static std::string read_all(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

static std::string file_sha(const fs::path& p) {
    unsigned char d[32];
    sha256(read_all(p), d);
    return hex_of(d, 32);
}

int main(int, char** argv) {
    // ---- release signatures
    {
        TestKey k, other;
        const std::string name = "Orchard-Setup-1.2.3.exe";
        unsigned char d[32];
        sha256("installer bytes", d);
        const std::string hex = hex_of(d, 32);
        const std::string sig = k.sign(update_signed_message(name, hex));
        std::string err;
        CHECK(!sig.empty());
        CHECK(update_signed_message(name, hex) == "wsm-update-v1\nOrchard-Setup-1.2.3.exe\n" + hex + "\n");
        CHECK(verify_update_signature(name, hex, sig, k.public_b64, err));
        std::string upper = hex;
        for (auto& c : upper) c = static_cast<char>(toupper(c));
        CHECK(verify_update_signature(name, upper, sig, k.public_b64, err));                      // hex case doesn't matter
        CHECK(!verify_update_signature("Orchard-Setup-9.9.9.exe", hex, sig, k.public_b64, err));     // old installer as a new version
        std::string other_hex = hex; other_hex[0] = other_hex[0] == 'a' ? 'b' : 'a';
        CHECK(!verify_update_signature(name, other_hex, sig, k.public_b64, err));                 // other content
        CHECK(!verify_update_signature(name, hex, sig, other.public_b64, err));                   // other key
        CHECK(!verify_update_signature(name, hex, other.sign(update_signed_message(name, hex)), k.public_b64, err));
        std::string bad = sig; bad[5] = bad[5] == 'A' ? 'B' : 'A';
        CHECK(!verify_update_signature(name, hex, bad, k.public_b64, err));                       // flipped bits
        CHECK(!verify_update_signature(name, hex, "", k.public_b64, err));
        CHECK(!verify_update_signature(name, hex, "not base64 at all!", k.public_b64, err));
        CHECK(!verify_update_signature(name, hex, sig.substr(0, 40), k.public_b64, err));         // short
        CHECK(!verify_update_signature(name, hex, sig, "", err));
        CHECK(!verify_update_signature(name, hex, sig, k.public_b64.substr(0, 40), err));
        CHECK(!verify_update_signature(name, "abcd", sig, k.public_b64, err));
        // A key that isn't a point on the curve.
        std::vector<unsigned char> junk(64, 7);
        CHECK(!verify_update_signature(name, hex, sig, b64(junk.data(), 64), err));
    }

    wchar_t tmpw[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmpw);
    const fs::path dir = fs::path(tmpw) / (L"orchard-update-test-" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);

    // ---- Authenticode
    {
        std::string pub, detail;
        const fs::path self = fs::absolute(argv[0]);
        CHECK(check_authenticode(self.wstring(), pub, detail) == Authenticode::Unsigned);   // this test isn't signed
        const fs::path text = dir / L"plain.txt";
        std::ofstream(text) << "not a program";
        CHECK(check_authenticode(text.wstring(), pub, detail) != Authenticode::Trusted);
        const fs::path signed_pe = fs::path(ORCHARD_TEST_SIGNED_PE);
        if (fs::exists(signed_pe)) {
            CHECK(check_authenticode(signed_pe.wstring(), pub, detail) == Authenticode::Trusted);
            CHECK(pub.find("Microsoft") != std::string::npos);
            // One byte changed in the signed code: the signature is now broken, not "absent".
            const fs::path tampered = dir / L"tampered.dll";
            fs::copy_file(signed_pe, tampered);
            {
                std::fstream f(tampered, std::ios::in | std::ios::out | std::ios::binary);
                f.seekg(0x400);
                char c = 0; f.read(&c, 1);
                f.seekp(0x400); c = static_cast<char>(c ^ 0x5a); f.write(&c, 1);
            }
            CHECK(check_authenticode(tampered.wstring(), pub, detail) == Authenticode::Untrusted);
            std::string err;
            CHECK(!verify_installer(tampered.wstring(), "Orchard-Setup-1.0.0.exe", "", {}, err));   // broken: refused even unpinned
            CHECK(verify_installer(signed_pe.wstring(), "Orchard-Setup-1.0.0.exe", "", {"", "Microsoft Corporation"}, err));
            CHECK(!verify_installer(signed_pe.wstring(), "Orchard-Setup-1.0.0.exe", "", {"", "Someone Else"}, err));
        } else {
            std::cerr << "note: no signed PE at " << ORCHARD_TEST_SIGNED_PE << "; Authenticode-positive checks skipped\n";
        }
    }

    // ---- verify_installer: the policy the updater applies
    {
        const fs::path setup = dir / L"Orchard-Setup-2.0.0.exe";
        fs::copy_file(fs::absolute(argv[0]), setup);   // an unsigned PE
        TestKey k;
        const std::string name = "Orchard-Setup-2.0.0.exe";
        const std::string sig = k.sign(update_signed_message(name, file_sha(setup)));
        std::string err;
        CHECK(verify_installer(setup.wstring(), name, "", {}, err));                  // nothing pinned: as before
        CHECK(verify_installer(setup.wstring(), name, sig, {k.public_b64, ""}, err)); // key pinned, good .sig
        CHECK(!verify_installer(setup.wstring(), name, "", {k.public_b64, ""}, err)); // key pinned, no .sig
        CHECK(err.find(".sig") != std::string::npos);
        CHECK(!verify_installer(setup.wstring(), "Orchard-Setup-3.0.0.exe", sig, {k.public_b64, ""}, err));
        CHECK(!verify_installer(setup.wstring(), name, "", {"", "Orchard Maintainer"}, err));   // publisher pinned, unsigned
        { std::ofstream(setup, std::ios::app) << "x"; }                                   // changed after signing
        CHECK(!verify_installer(setup.wstring(), name, sig, {k.public_b64, ""}, err));
        CHECK(!update_trust().public_key_b64.empty() && update_trust().publisher.empty());  // Orchard pins its release key
    }

    // ---- packaging\sign-update.ps1 makes keys and signatures the updater accepts
    {
        const fs::path script = fs::path(ORCHARD_SIGN_SCRIPT);
        const fs::path key = dir / L"key.json", setup = dir / L"Orchard-Setup-4.5.6.exe";
        std::ofstream(setup, std::ios::binary) << "pretend installer\n";
        const std::wstring ps = L"powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"" + script.wstring() + L"\" ";
        const std::string pub = last_line(run_capture(ps + L"-NewKey -KeyFile \"" + key.wstring() + L"\""));
        run_capture(ps + L"-Installer \"" + setup.wstring() + L"\" -KeyFile \"" + key.wstring() + L"\"");
        const std::string sig = read_all(setup.wstring() + L".sig");
        std::string err;
        CHECK(pub.size() == 88);
        CHECK(!sig.empty());
        CHECK(verify_installer(setup.wstring(), "Orchard-Setup-4.5.6.exe", sig, {pub, ""}, err));
        if (!err.empty()) std::cerr << "sign-update.ps1 round trip: " << err << "\n";
        CHECK(!verify_installer(setup.wstring(), "Orchard-Setup-4.5.7.exe", sig, {pub, ""}, err));
        // An existing key is never overwritten.
        const std::string again = run_capture(ps + L"-NewKey -KeyFile \"" + key.wstring() + L"\"");
        CHECK(again.find("already exists") != std::string::npos);
    }

    fs::remove_all(dir, ec);
    if (failures) { std::cerr << failures << " update verification check(s) failed\n"; return 1; }
    std::cout << "update verification tests passed\n";
    return 0;
}
