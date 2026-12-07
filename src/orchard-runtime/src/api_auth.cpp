#include "orchard/api_auth.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <sddl.h>

#include <cstring>
#include <string>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "advapi32.lib")

namespace orchard::runtime {

namespace {

// "D:P(A;;GA;;;<this user>)S:(ML;;NRNWNX;;;ME)": only this user's SID, nothing inherited, and
// no reading up from below medium integrity (same-user low-integrity sandboxes).
std::wstring user_only_sddl() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::wstring sddl;
    std::string buf(size, '\0');
    if (size && GetTokenInformation(token, TokenUser, buf.data(), size, &size)) {
        LPWSTR sid = nullptr;
        if (ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid, &sid)) {
            sddl = std::wstring(L"D:P(A;;GA;;;") + sid + L")S:(ML;;NRNWNX;;;ME)";
            LocalFree(sid);
        }
    }
    CloseHandle(token);
    return sddl;
}

}  // namespace

bool publish_api_key(std::string& key, std::string& error, const wchar_t* section) {
    key.clear();
    unsigned char raw[kApiKeyChars / 2];
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, raw, sizeof(raw), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        error = "no random numbers for the API key";
        return false;
    }
    static const char hex[] = "0123456789abcdef";
    std::string k;
    for (unsigned char b : raw) { k += hex[b >> 4]; k += hex[b & 15]; }
    SecureZeroMemory(raw, sizeof(raw));

    const std::wstring sddl = user_only_sddl();
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (sddl.empty() || !ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
        error = "can't restrict the API key to this user";
        return false;
    }
    SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
    // The name can be held briefly by a client still reading the previous orchardd's key: retry.
    HANDLE map = nullptr;
    DWORD failure = 0;
    for (int attempt = 0; attempt < 20; ++attempt) {
        map = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, static_cast<DWORD>(kApiKeyChars + 1), section);
        failure = GetLastError();
        if (map && failure == ERROR_ALREADY_EXISTS) { CloseHandle(map); map = nullptr; Sleep(100); continue; }
        break;
    }
    LocalFree(sd);
    if (!map) {
        error = "the API key's name is taken or can't be created (error " + std::to_string(failure) + ")";
        return false;
    }
    char* view = static_cast<char*>(MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, kApiKeyChars + 1));
    if (!view) {
        CloseHandle(map);
        error = "can't write the API key";
        return false;
    }
    std::memcpy(view, k.data(), kApiKeyChars);
    view[kApiKeyChars] = '\0';
    UnmapViewOfFile(view);
    // `map` stays open for the life of the process: the section (and key) goes away with orchardd.
    key = std::move(k);
    return true;
}

}  // namespace orchard::runtime
