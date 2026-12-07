#include "orchard/shell_integration.hpp"

#include <windows.h>
#include <shlobj.h>
#include <objbase.h>
#include <wrl/client.h>
#include <propkey.h>
#include <propvarutil.h>

#include <cstdint>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "propsys.lib")

namespace orchard::runtime {

namespace {

uint32_t read_be32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string wide_to_utf8(const std::wstring& s) {
    if (s.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len, nullptr, nullptr);
    return out;
}

bool set_hkcu_string(const std::string& subkey, const std::string& val_name, const std::string& data) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    LONG rc = RegSetValueExA(hKey, val_name.empty() ? nullptr : val_name.c_str(), 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(data.c_str()),
                             static_cast<DWORD>(data.size() + 1));
    RegCloseKey(hKey);
    return rc == ERROR_SUCCESS;
}

} // namespace

bool convert_icns_to_ico(const std::string& icns_path, const std::string& ico_out_path) {
    std::ifstream f(icns_path, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (data.size() < 8 || std::memcmp(data.data(), "icns", 4) != 0) return false;

    // Look for PNG-bearing icon chunks in descending resolution preference
    // ic08 (256x256), ic09 (512x512), ic10 (1024x1024), ic07 (128x128)
    const uint8_t png_sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<uint8_t> best_png;
    int best_rank = -1;

    size_t pos = 8;
    while (pos + 8 <= data.size()) {
        const char* tag = reinterpret_cast<const char*>(data.data() + pos);
        uint32_t len = read_be32(data.data() + pos + 4);
        if (len < 8 || pos + len > data.size()) break;

        size_t payload_len = len - 8;
        const uint8_t* payload = data.data() + pos + 8;
        if (payload_len > 8 && std::memcmp(payload, png_sig, 8) == 0) {
            int rank = 0;
            if (std::memcmp(tag, "ic08", 4) == 0) rank = 4;      // 256x256 ideal for Windows ICO
            else if (std::memcmp(tag, "ic09", 4) == 0) rank = 3; // 512x512
            else if (std::memcmp(tag, "ic07", 4) == 0) rank = 2; // 128x128
            else if (std::memcmp(tag, "ic10", 4) == 0) rank = 1; // 1024x1024
            if (rank > best_rank) {
                best_rank = rank;
                best_png.assign(payload, payload + payload_len);
            }
        }
        pos += len;
    }

    if (best_png.empty()) return false;

    std::filesystem::create_directories(std::filesystem::path(ico_out_path).parent_path());
    std::ofstream out(ico_out_path, std::ios::binary | std::ios::trunc);
    if (!out) return false;

    // ICONDIR (6 bytes) + ICONDIRENTRY (16 bytes) + PNG payload
    uint8_t hdr[22] = {};
    hdr[2] = 1; // type = 1 (ICO)
    hdr[4] = 1; // count = 1 image
    hdr[6] = 0; // width = 256 (0 encodes 256 in ICO)
    hdr[7] = 0; // height = 256
    hdr[10] = 1; // planes
    hdr[12] = 32; // bpp
    uint32_t png_sz = static_cast<uint32_t>(best_png.size());
    uint32_t offset = 22;
    std::memcpy(hdr + 14, &png_sz, 4);
    std::memcpy(hdr + 18, &offset, 4);

    out.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
    out.write(reinterpret_cast<const char*>(best_png.data()), best_png.size());
    return out.good();
}

namespace {

std::wstring launcher_exe_path() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return (std::filesystem::path(buf).parent_path() / L"orchardlaunch.exe").wstring();
}

// Windows forbids these in file names; a Mac app name can contain them (e.g. "Foo: Bar").
std::wstring safe_file_name(const std::string& name) {
    std::wstring w = utf8_to_wide(name);
    for (auto& c : w) if (wcschr(L"<>:\"/\\|?*", c) || c < 32) c = L' ';
    while (!w.empty() && (w.back() == L' ' || w.back() == L'.')) w.pop_back();
    return w.empty() ? L"Mac app" : w;
}

std::filesystem::path known_folder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::filesystem::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) out = p;
    CoTaskMemFree(p);
    return out;
}

bool write_link(const std::filesystem::path& lnk, const std::string& app_name, const std::string& bundle_id,
                const std::string& ico_path) {
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return false;
    std::wstring exe = launcher_exe_path();
    link->SetPath(exe.c_str());
    link->SetWorkingDirectory(std::filesystem::path(exe).parent_path().wstring().c_str());
    link->SetArguments(utf8_to_wide("\"" + bundle_id + "\"").c_str());
    link->SetDescription(utf8_to_wide(app_name).c_str());
    if (!ico_path.empty() && std::filesystem::exists(ico_path)) link->SetIconLocation(utf8_to_wide(ico_path).c_str(), 0);
    // Each Mac app gets its own taskbar identity, so it groups and pins as itself, not as Orchard.
    Microsoft::WRL::ComPtr<IPropertyStore> props;
    if (SUCCEEDED(link.As(&props))) {
        PROPVARIANT pv;
        std::wstring aumid = utf8_to_wide("WSM.App." + bundle_id);
        if (SUCCEEDED(InitPropVariantFromString(aumid.c_str(), &pv))) {
            props->SetValue(PKEY_AppUserModel_ID, pv);
            PropVariantClear(&pv);
            props->Commit();
        }
    }
    Microsoft::WRL::ComPtr<IPersistFile> persist;
    return SUCCEEDED(link.As(&persist)) && SUCCEEDED(persist->Save(lnk.wstring().c_str(), TRUE));
}

// Never overwrite or remove a Windows shortcut belonging to another application.
bool is_our_link(const std::filesystem::path& lnk, const std::string& bundle_id) {
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return false;
    Microsoft::WRL::ComPtr<IPersistFile> persist;
    if (FAILED(link.As(&persist)) || FAILED(persist->Load(lnk.c_str(), STGM_READ))) return false;
    wchar_t target[32768]{}, args[4096]{};
    if (FAILED(link->GetPath(target, static_cast<int>(std::size(target)), nullptr, SLGP_RAWPATH)) ||
        FAILED(link->GetArguments(args, static_cast<int>(std::size(args))))) return false;
    const std::wstring expected_args = L"\"" + utf8_to_wide(bundle_id) + L"\"";
    return _wcsicmp(target, launcher_exe_path().c_str()) == 0 && args == expected_args;
}

bool link_available(const std::filesystem::path& lnk, const std::string& bundle_id) {
    std::error_code ec;
    const bool exists = std::filesystem::exists(lnk, ec);
    return !ec && (!exists || is_our_link(lnk, bundle_id));
}

std::wstring shortcut_name(const std::string& app_name, unsigned int variant) {
    std::wstring name = safe_file_name(app_name);
    if (variant == 1) name += L" (macOS)";
    else if (variant > 1) name += L" (macOS " + std::to_wstring(variant) + L")";
    return name + L".lnk";
}

template <typename F> void on_sta(F&& f) {
    // COM shell objects need an STA; orchardd's request thread may be MTA.
    std::thread t([&] {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        f();
        if (SUCCEEDED(hr)) CoUninitialize();
    });
    t.join();
}

} // namespace

// Explicit directories also let automated tests check collision handling without touching a
// person's actual Desktop or Start menu.
bool create_app_shortcuts_in(const std::string& app_name, const std::string& bundle_id,
                             const std::string& ico_path, const std::filesystem::path& programs,
                             const std::filesystem::path& desktop, std::string& out_lnk_path) {
    bool ok = false;
    on_sta([&] {
        if (programs.empty() || desktop.empty()) return;
        for (unsigned int variant = 0; variant < 100; ++variant) {
            const auto file = shortcut_name(app_name, variant);
            const auto start = programs / file, desk = desktop / file;
            if (!link_available(start, bundle_id) || !link_available(desk, bundle_id)) continue;
            const bool start_ok = write_link(start, app_name, bundle_id, ico_path);
            const bool desk_ok = write_link(desk, app_name, bundle_id, ico_path);
            ok = start_ok && desk_ok;
            if (start_ok) out_lnk_path = wide_to_utf8(start.wstring());
            break;
        }
    });
    return ok;
}

bool create_app_start_menu_shortcut(const std::string& app_name,
                                    const std::string& bundle_id,
                                    const std::string& ico_path,
                                    std::string& out_lnk_path) {
    // Installed Mac apps appear exactly like Windows apps: their own entry at the top level of the
    // Start menu and an icon on the Desktop, both with the app's real icon.
    const auto programs = known_folder(FOLDERID_Programs), desktop = known_folder(FOLDERID_Desktop);
    bool ok = create_app_shortcuts_in(app_name, bundle_id, ico_path, programs, desktop, out_lnk_path);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok;
}

void remove_app_shortcuts(const std::string& app_name, const std::string& bundle_id) {
    on_sta([&] {
        const auto programs = known_folder(FOLDERID_Programs), desktop = known_folder(FOLDERID_Desktop);
        if (programs.empty() || desktop.empty()) return;
        for (unsigned int variant = 0; variant < 100; ++variant) {
            const auto file = shortcut_name(app_name, variant);
            for (const auto& p : {programs / file, desktop / file, programs / L"WSM Apps" / file}) {
                std::error_code ec;
                if (std::filesystem::exists(p, ec) && !ec && is_our_link(p, bundle_id)) std::filesystem::remove(p, ec);
            }
        }
    });
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

bool register_windows_shell_associations(const std::string& orchard_exe_path, std::string& err) {
    struct Assoc { const char* ext; const char* prog_id; const char* desc; };
    const Assoc list[] = {
        {".dmg", "WSM.MacDiskImage", "macOS Disk Image (Orchard)"},
        {".pkg", "WSM.MacPackage",   "macOS Installer Package (Orchard)"},
        {".app", "WSM.MacAppBundle", "macOS Application Bundle (Orchard)"},
    };

    for (const auto& a : list) {
        if (!set_hkcu_string(std::string("Software\\Classes\\") + a.ext, "", a.prog_id) ||
            !set_hkcu_string(std::string("Software\\Classes\\") + a.prog_id, "", a.desc) ||
            !set_hkcu_string(std::string("Software\\Classes\\") + a.prog_id + "\\shell\\open\\command",
                             "", "\"" + orchard_exe_path + "\" --install \"%1\"") ||
            !set_hkcu_string(std::string("Software\\Classes\\") + a.prog_id + "\\DefaultIcon", "", "\"" + orchard_exe_path + "\",0")) {
            err = std::string("Failed to write HKCU shell association for ") + a.ext;
            return false;
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

int remove_launcher_shortcuts_in(const std::vector<std::filesystem::path>& dirs, const std::wstring& launcher) {
    int removed = 0;
    on_sta([&] {
        for (const auto& dir : dirs) {
            std::error_code ec;
            for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                const auto& lnk = it->path();
                if (_wcsicmp(lnk.extension().c_str(), L".lnk") != 0) continue;
                Microsoft::WRL::ComPtr<IShellLinkW> link;
                Microsoft::WRL::ComPtr<IPersistFile> persist;
                wchar_t target[32768]{};
                if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
                    FAILED(link.As(&persist)) || FAILED(persist->Load(lnk.c_str(), STGM_READ)) ||
                    FAILED(link->GetPath(target, static_cast<int>(std::size(target)), nullptr, SLGP_RAWPATH)) ||
                    _wcsicmp(target, launcher.c_str()) != 0) continue;
                persist.Reset(); link.Reset();   // let go of the file before deleting it
                std::error_code rec;
                if (std::filesystem::remove(lnk, rec)) ++removed;
            }
        }
    });
    return removed;
}

int migrate_wsm_shortcuts_in(const std::vector<std::filesystem::path>& dirs, const std::filesystem::path& root,
                             const std::vector<std::filesystem::path>& old_roots) {
    namespace fs = std::filesystem;
    static const std::pair<const wchar_t*, const wchar_t*> renamed[] = {
        {L"wsmlaunch.exe", L"orchardlaunch.exe"}, {L"WsmManager.exe", L"OrchardManager.exe"},
        {L"wsm.exe", L"orchard.exe"}, {L"wsmd.exe", L"orchardd.exe"}};
    auto lower = [](std::wstring s) { for (auto& c : s) c = static_cast<wchar_t>(towlower(c)); return s; };
    auto exists = [](const std::wstring& p) { std::error_code ec; return !p.empty() && fs::exists(p, ec); };
    // A path inside an old installation folder, moved into this one; an old program name renamed.
    auto moved = [&](const std::wstring& p) -> std::wstring {
        std::wstring out = p;
        const std::wstring lp = lower(p);
        for (const auto& old : old_roots) {
            const std::wstring prefix = lower(old.wstring()) + L"\\";
            if (old.empty() || lp.compare(0, prefix.size(), prefix) != 0) continue;
            out = root.wstring() + p.substr(prefix.size() - 1);
            break;
        }
        const fs::path f(out);
        if (lower(f.parent_path().wstring()) == lower((root / L"bin").wstring()))
            for (const auto& [from, to] : renamed)
                if (_wcsicmp(f.filename().c_str(), from) == 0) out = (f.parent_path() / to).wstring();
        return out;
    };
    int changed = 0;
    on_sta([&] {
        for (const auto& dir : dirs) {
            std::error_code ec;
            for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                const auto& lnk = it->path();
                if (_wcsicmp(lnk.extension().c_str(), L".lnk") != 0) continue;
                Microsoft::WRL::ComPtr<IShellLinkW> link;
                Microsoft::WRL::ComPtr<IPersistFile> persist;
                wchar_t target[MAX_PATH]{}, work[MAX_PATH]{}, icon[MAX_PATH]{};
                int icon_index = 0;
                if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
                    FAILED(link.As(&persist)) || FAILED(persist->Load(lnk.c_str(), STGM_READWRITE)) ||
                    FAILED(link->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH))) continue;
                if (exists(target)) continue;
                const std::wstring new_target = moved(target);
                if (new_target == target || !exists(new_target)) continue;
                link->SetPath(new_target.c_str());
                if (SUCCEEDED(link->GetWorkingDirectory(work, MAX_PATH)) && work[0] && !exists(work))
                    link->SetWorkingDirectory(moved(work).c_str());
                if (SUCCEEDED(link->GetIconLocation(icon, MAX_PATH, &icon_index)) && icon[0] && !exists(icon) &&
                    exists(moved(icon)))
                    link->SetIconLocation(moved(icon).c_str(), icon_index);
                if (SUCCEEDED(persist->Save(nullptr, TRUE))) ++changed;
            }
        }
    });
    return changed;
}

void migrate_from_wsm(const std::filesystem::path& root) {
    const auto programs = known_folder(FOLDERID_Programs), desktop = known_folder(FOLDERID_Desktop);
    const auto roaming = known_folder(FOLDERID_RoamingAppData), user_programs = known_folder(FOLDERID_UserProgramFiles);
    std::vector<std::filesystem::path> dirs;
    if (!programs.empty()) { dirs.push_back(programs); dirs.push_back(programs / L"WSM Apps"); }
    if (!desktop.empty()) dirs.push_back(desktop);
    if (!roaming.empty()) dirs.push_back(roaming / L"Microsoft\Internet Explorer\Quick Launch\User Pinned\TaskBar");
    std::vector<std::filesystem::path> old_roots;
    if (!user_programs.empty()) old_roots.push_back(user_programs / L"WSM");   // %LOCALAPPDATA%\Programs\WSM
    if (migrate_wsm_shortcuts_in(dirs, root, old_roots) > 0)
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    // Setup's copy of the manager under its old name, for the updater of a build from before the
    // rename to restart; gone once nothing runs it.
    std::error_code ec;
    if (std::filesystem::exists(root / L"bin" / L"OrchardManager.exe", ec))
        std::filesystem::remove(root / L"bin" / L"WsmManager.exe", ec);

    // The start-at-sign-in entry under its old name, while it starts an old launcher.
    const wchar_t* run_key = L"Software\Microsoft\Windows\CurrentVersion\Run";
    wchar_t value[4096]{}; DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, run_key, L"WSM", RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS) {
        std::wstring v = value;
        for (auto& c : v) c = static_cast<wchar_t>(towlower(c));
        if (v.find(L"wsmlaunch.exe") != std::wstring::npos) RegDeleteKeyValueW(HKEY_CURRENT_USER, run_key, L"WSM");
    }
}

void remove_windows_shell_integration() {
    const std::wstring launcher = launcher_exe_path();
    // Without our own path, a bare "orchardlaunch.exe" would match every Orchard installation's entries.
    if (!std::filesystem::path(launcher).is_absolute()) return;
    auto lower =[](std::wstring s) { for (auto& c : s) c = static_cast<wchar_t>(towlower(c)); return s; };
    auto read = [](const std::wstring& key, const wchar_t* name) {
        wchar_t value[4096]{}; DWORD size = sizeof(value);
        return RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS
            ? std::wstring(value) : std::wstring();
    };
    const auto ours = [&](const std::wstring& command) { return lower(command).find(lower(launcher)) != std::wstring::npos; };

    const auto programs = known_folder(FOLDERID_Programs), desktop = known_folder(FOLDERID_Desktop);
    std::vector<std::filesystem::path> dirs;
    if (!programs.empty()) { dirs.push_back(programs); dirs.push_back(programs / L"WSM Apps"); }
    if (!desktop.empty()) dirs.push_back(desktop);
    remove_launcher_shortcuts_in(dirs, launcher);
    std::error_code ec;
    if (!programs.empty() && std::filesystem::is_empty(programs / L"WSM Apps", ec) && !ec)
        std::filesystem::remove(programs / L"WSM Apps", ec);

    // Same list as register_windows_shell_associations; only a ProgID that still opens this
    // installation's launcher is ours to remove, and an extension only while it points at it.
    const std::pair<const wchar_t*, const wchar_t*> associations[] = {
        {L".dmg", L"WSM.MacDiskImage"}, {L".pkg", L"WSM.MacPackage"}, {L".app", L"WSM.MacAppBundle"}};
    for (const auto& [ext, prog_id] : associations) {
        const std::wstring prog_key = std::wstring(L"Software\\Classes\\") + prog_id;
        if (!ours(read(prog_key + L"\\shell\\open\\command", nullptr))) continue;
        const std::wstring ext_key = std::wstring(L"Software\\Classes\\") + ext;
        if (_wcsicmp(read(ext_key, nullptr).c_str(), prog_id) == 0) RegDeleteKeyValueW(HKEY_CURRENT_USER, ext_key.c_str(), nullptr);
        RegDeleteTreeW(HKEY_CURRENT_USER, prog_key.c_str());
        RegDeleteKeyW(HKEY_CURRENT_USER, prog_key.c_str());
    }
    const wchar_t* run_key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    if (ours(read(run_key, L"Orchard"))) RegDeleteKeyValueW(HKEY_CURRENT_USER, run_key, L"Orchard");
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

} // namespace orchard::runtime
