#include "orchard/app_installer.hpp"
#include "orchard/guest_app_path.hpp"
#include "orchard/shell_integration.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace orchard::runtime {

namespace fs = std::filesystem;

namespace {

std::string jesc(const std::string& s) {
    std::string o;
    for (char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': break;
            case '\t': o += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) break;
                o += c;
        }
    }
    return o;
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// A file name that's safe on the remote command line; keeps compound extensions (.tar.gz).
std::string safe_remote_name(const std::string& name) {
    std::string o;
    for (char c : name) o += (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_') ? c : '_';
    return o.empty() ? std::string("package") : o;
}

std::vector<std::string> split(const std::string& s, char d) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == d) { out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    out.push_back(cur);
    return out;
}

// Paths arrive as UTF-8 (HTTP body from the manager, Explorer handler, file picker). The narrow
// std::filesystem / CreateProcessA APIs read them in the ANSI code page instead, so any non-ASCII
// character (a Chinese, Cyrillic or accented folder name) made a present file "not found" (#123).
std::wstring widen(const std::string& s, UINT cp) {
    if (s.empty()) return {};
    const DWORD flags = cp == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0;
    int n = MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// The file as Windows knows it: UTF-8 first, then the ANSI code page (older callers).
fs::path resolve_local(const std::string& utf8) {
    std::error_code ec;
    fs::path p(widen(utf8, CP_UTF8));
    if (!p.empty() && fs::exists(p, ec)) return p;
    fs::path a(widen(utf8, CP_ACP));
    if (!a.empty() && fs::exists(a, ec)) return a;
    return p.empty() ? a : p;
}

// Last path component of a UTF-8 path, without converting through the ANSI code page.
std::string utf8_filename(const std::string& path) {
    std::string p = path;
    while (!p.empty() && (p.back() == '\\' || p.back() == '/')) p.pop_back();
    const auto cut = p.find_last_of("\\/");
    return cut == std::string::npos ? p : p.substr(cut + 1);
}

std::string utf8_stem(const std::string& path) {
    std::string n = utf8_filename(path);
    const auto dot = n.find_last_of('.');
    return dot == std::string::npos || dot == 0 ? n : n.substr(0, dot);
}

bool ascii_only(const std::wstring& w) {
    for (wchar_t c : w) if (c > 126 || c < 32) return false;
    return true;
}

int run_hidden_w(std::wstring cmdline, DWORD timeout_ms) {
    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return -1;
    if (WaitForSingleObject(pi.hProcess, timeout_ms) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 255);
    DWORD code = 255;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

} // namespace

bool png_to_ico(const std::string& png_path, const std::string& ico_path) {
    std::ifstream in(png_path, std::ios::binary);
    if (!in) return false;
    std::string png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (png.size() < 24 || png.compare(1, 3, "PNG") != 0) return false;
    auto u32 = [](uint32_t v, std::string& o) { for (int i = 0; i < 4; ++i) o += static_cast<char>((v >> (8 * i)) & 0xFF); };
    auto u16 = [](uint16_t v, std::string& o) { o += static_cast<char>(v & 0xFF); o += static_cast<char>(v >> 8); };
    std::string ico;
    u16(0, ico); u16(1, ico); u16(1, ico);               // ICONDIR: reserved, type=icon, count
    ico += '\0'; ico += '\0'; ico += '\0'; ico += '\0';  // 256x256 (0 = 256), no palette, reserved
    u16(1, ico); u16(32, ico);                           // planes, bpp
    u32(static_cast<uint32_t>(png.size()), ico);
    u32(22, ico);                                        // data offset
    ico += png;
    fs::create_directories(fs::path(ico_path).parent_path());
    std::ofstream out(ico_path, std::ios::binary | std::ios::trunc);
    out.write(ico.data(), static_cast<std::streamsize>(ico.size()));
    return static_cast<bool>(out);
}

bool preflight_path_allowed(const std::string& path) {
    // UNC and device paths (\\server\share, \\?\UNC\..., \\.\...) and root-relative ones.
    if (path.size() < 3 || path[0] == '\\' || path[0] == '/') return false;
    const unsigned char d = static_cast<unsigned char>(path[0]);
    if (!std::isalpha(d) || path[1] != ':' || (path[2] != '\\' && path[2] != '/')) return false;
    // A mapped network drive: GetDriveTypeW answers from the drive table, without connecting.
    const wchar_t root[] = {static_cast<wchar_t>(d), L':', L'\\', 0};
    const UINT type = GetDriveTypeW(root);
    return type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_CDROM || type == DRIVE_RAMDISK;
}

AppPreflight preflight_app(const std::string& raw) {
    AppPreflight r;
    std::string path = raw;
    while (!path.empty() && (path.back() == '\r' || path.back() == '\n' || path.back() == ' ' || path.back() == '"')) path.pop_back();
    while (!path.empty() && (path.front() == '"' || path.front() == ' ')) path.erase(0, 1);
    // Runs on orchardd's HTTP thread: never reach out over the network (an SMB connection stalls
    // it), and never let a std::filesystem exception out (nothing above catches it).
    if (!preflight_path_allowed(path)) return r;
    try {
        std::error_code ec;
        fs::path app = resolve_local(path);
        if (app.empty() || !fs::is_directory(app, ec)) return r;
        // A folder holding the app (an unpacked .zip) is installed like the app itself. Names are
        // compared wide: path::string() throws for names outside the ANSI code page.
        if (!fs::exists(app / "Contents" / "Info.plist", ec)) {
            fs::path inner;
            fs::directory_iterator it(app, ec), end;
            for (int n = 0; !ec && it != end && n < 1000; it.increment(ec), ++n) {
                std::error_code dir_ec;
                if (it->is_directory(dir_ec) && _wcsicmp(it->path().extension().c_str(), L".app") == 0) { inner = it->path(); break; }
            }
            if (inner.empty()) return r;
            app = inner;
        }
        const fs::path plist_path = app / "Contents" / "Info.plist";
        const auto plist_size = fs::file_size(plist_path, ec);
        if (ec || plist_size > 8 * 1024 * 1024) return r;       // Info.plists are kilobytes
        std::ifstream in(plist_path, std::ios::binary);
        if (!in) return r;
        const std::string plist((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        r.name = plist_string(plist, "CFBundleDisplayName");
        if (r.name.empty()) r.name = plist_string(plist, "CFBundleName");
        if (r.name.empty()) r.name = utf8_stem(narrow_utf8(app.wstring()));
        r.min_macos = plist_string(plist, "LSMinimumSystemVersion");
        const std::string exe = plist_string(plist, "CFBundleExecutable");
        // A bare file name only: an absolute one ("\\server\x") would replace the whole path.
        if (!exe.empty() && exe.find_first_of("\\/:") == std::string::npos)
            r.arch = macho_arch_of_file(app / "Contents" / "MacOS" / fs::path(widen(exe, CP_UTF8)));
        r.inspected = true;
        r.verdict = app_verdict(r.arch, r.min_macos);
        r.message = verdict_message(r.verdict, r.name, r.min_macos);
    } catch (...) {
        return AppPreflight{};       // can't tell: install as usual, macOS checks it then
    }
    return r;
}

std::string preflight_json(const AppPreflight& p) {
    std::ostringstream o;
    o << "{\"ok\":true,\"inspected\":" << (p.inspected ? "true" : "false")
      << ",\"verdict\":\"" << verdict_code(p.verdict) << "\",\"arch\":\"" << jesc(arch_to_string(p.arch))
      << "\",\"name\":\"" << jesc(p.name) << "\",\"min_macos\":\"" << jesc(p.min_macos)
      << "\",\"message\":\"" << jesc(p.message) << "\"}";
    return o.str();
}

AppInstaller::AppInstaller(std::string orchard_root, RuntimeHost& runtime, WindowStreamer& streamer,
                           AppRegistry& registry, std::mutex& registry_mu)
    : root_(std::move(orchard_root)), runtime_(runtime), streamer_(streamer), registry_(registry), registry_mu_(registry_mu) {}

AppInstaller::~AppInstaller() {
    if (worker_.joinable()) worker_.join();
}

uint64_t AppInstaller::start(const std::string& raw, bool open_after) {
    if (busy_.exchange(true)) return 0;
    std::string path = raw;
    while (!path.empty() && (path.back() == '\r' || path.back() == '\n' || path.back() == ' ' || path.back() == '"')) path.pop_back();
    while (!path.empty() && (path.front() == '"' || path.front() == ' ')) path.erase(0, 1);
    uint64_t job = next_job_.fetch_add(1);
    {
        std::lock_guard<std::mutex> lk(mu_);
        st_ = InstallStatus{};
        st_.job = job;
        st_.running = true;
        st_.file = utf8_filename(path);
        st_.stage = "Getting ready";
        st_.opens = open_after;
    }
    if (worker_.joinable()) worker_.join();
    worker_ = std::thread(&AppInstaller::run, this, job, path, open_after, false);
    return job;
}

uint64_t AppInstaller::start_builtin(const std::string& a, bool open_after) {
    if (!is_guest_app_path(a) || busy_.exchange(true)) return 0;
    uint64_t job = next_job_.fetch_add(1);
    {
        std::lock_guard<std::mutex> lk(mu_);
        st_ = InstallStatus{};
        st_.job = job;
        st_.running = true;
        st_.file = guest_app_name(a);
        st_.stage = "Getting ready";
        st_.opens = open_after;
    }
    if (worker_.joinable()) worker_.join();
    worker_ = std::thread(&AppInstaller::run, this, job, a, open_after, true);
    return job;
}

InstallStatus AppInstaller::status() const {
    std::lock_guard<std::mutex> lk(mu_);
    return st_;
}

std::string AppInstaller::status_json() const {
    InstallStatus s = status();
    std::ostringstream o;
    o << "{\"job\":" << s.job << ",\"running\":" << (s.running ? "true" : "false")
      << ",\"done\":" << (s.done ? "true" : "false") << ",\"ok\":" << (s.ok ? "true" : "false")
      << ",\"percent\":" << s.percent << ",\"stage\":\"" << jesc(s.stage) << "\",\"error\":\"" << jesc(s.error)
      << "\",\"file\":\"" << jesc(s.file) << "\",\"opens\":" << (s.opens ? "true" : "false")
      << ",\"warning\":\"" << jesc(s.warning) << "\",\"apps\":[";
    for (size_t i = 0; i < s.app_ids.size(); ++i)
        o << (i ? "," : "") << "{\"id\":\"" << jesc(s.app_ids[i]) << "\",\"name\":\"" << jesc(s.app_names[i]) << "\"}";
    o << "]}";
    return o.str();
}

void AppInstaller::set(int percent, const std::string& stage) {
    std::lock_guard<std::mutex> lk(mu_);
    st_.percent = percent;
    st_.stage = stage;
}

void AppInstaller::fail(const std::string& error) {
    std::lock_guard<std::mutex> lk(mu_);
    st_.running = false;
    st_.done = true;
    st_.ok = false;
    st_.error = error;
}

void AppInstaller::run(uint64_t, std::string path, bool open_after, bool builtin) {
    struct Release { std::atomic<bool>& b; ~Release() { b.store(false); } } release{busy_};
    std::error_code ec;
    fs::path source;
    if (!builtin) {
        source = path.empty() ? fs::path() : resolve_local(path);
        if (source.empty() || !fs::exists(source, ec)) { fail("That file couldn't be found. It may have been moved."); return; }
    }

    // 1. Runtime awake and reachable.
    set(5, "Starting the macOS runtime");
    std::string err;
    const bool was_running = runtime_.status().state == RtState::Running;
    if (!runtime_.ensure_running(err)) { fail("The macOS runtime couldn't start: " + err); return; }
    if (!was_running || !streamer_.watching()) streamer_.kick();
    bool up = false;
    for (int i = 0; i < 120 && !up; ++i) {
        up = streamer_.guest_exec("true", nullptr, 15000) == 0;
        if (!up) Sleep(2000);
    }
    if (!up) { fail("The macOS runtime didn't respond. Try again in a minute."); return; }

    const std::string inbox = "Library/Caches/Orchard/inbox";
    streamer_.guest_exec("mkdir -p ~/" + inbox + " ~/Library/Caches/Orchard/icons", nullptr, 20000);
    if (!streamer_.copy_to_guest(root_ + "\\src\\orchard-guest\\agent\\orchard-install.sh", "Library/Caches/Orchard/orchard-install.sh")) {
        fail("The installer couldn't be copied into the macOS runtime."); return;
    }
    std::string install_cmd;
    if (builtin) {
        // Ships with macOS: nothing to copy, the script only reports it (path vetted in start_builtin).
        set(45, "Adding " + guest_app_name(path));
        const std::string command = "zsh ~/Library/Caches/Orchard/orchard-install.sh --builtin " +
                                    guest_shell_quote(path) + " ~/Library/Caches/Orchard/icons";
        // SSH is launched through the Windows ANSI API; encode UTF-8 commands so Unicode app
        // names arrive unchanged and shell metacharacters remain inside the quoted argument.
        install_cmd = "printf %s " + guest_command_base64(command) + " | base64 -D | zsh";
    } else {
    // 2. Copy in. A folder (.app on Windows) is packed first; it can't be copied as one file.
    const std::string display_name = utf8_filename(path);
    set(20, "Copying " + display_name);
    std::string local, remote_name;
    std::string tmp_pack;     // removed after the copy
    const std::wstring staging_dir = widen(root_, CP_ACP) + L"\\cache\\tmp\\orchard-import";
    fs::create_directories(staging_dir, ec);
    if (fs::is_directory(source, ec)) {
        // tar runs with the wide command line, so the source folder may have any name.
        const std::wstring pack = staging_dir + L"\\orchard-pack-" + std::to_wstring(GetTickCount64()) + L".tar";
        std::wstring cmd = L"C:\\Windows\\System32\\tar.exe -cf \"" + pack + L"\" -C \"" +
                           source.parent_path().wstring() + L"\" \"" + source.filename().wstring() + L"\"";
        if (run_hidden_w(cmd, 10 * 60 * 1000) != 0) { fail("The app folder couldn't be packed for copying."); return; }
        tmp_pack = narrow_utf8(pack);
        local = fs::path(pack).string();
        remote_name = safe_remote_name(display_name) + ".tar";
    } else if (ascii_only(source.wstring())) {
        local = source.string();
        remote_name = safe_remote_name(display_name);
    } else {
        // scp gets an ANSI command line: hand it an ASCII name for the same file. A hard link
        // costs nothing on the same volume; elsewhere the file is copied once.
        const std::wstring ext = source.extension().wstring();
        const std::wstring staged = staging_dir + L"\\import-" + std::to_wstring(GetTickCount64()) +
                                    (ascii_only(ext) ? ext : std::wstring());
        if (!CreateHardLinkW(staged.c_str(), source.c_str(), nullptr) &&
            !CopyFileExW(source.c_str(), staged.c_str(), nullptr, nullptr, nullptr, 0)) {
            fail("The file couldn't be prepared for copying. Check that there is free space on the Orchard drive."); return;
        }
        tmp_pack = narrow_utf8(staged);
        local = fs::path(staged).string();
        remote_name = safe_remote_name(display_name);
    }
    bool copied = streamer_.copy_to_guest(local, inbox + "/" + remote_name);
    if (!tmp_pack.empty()) fs::remove(fs::path(widen(tmp_pack, CP_UTF8)), ec);
    if (!copied) { fail("The file couldn't be copied into the macOS runtime."); return; }

    // 3. Install inside macOS.
    set(45, "Installing");
    install_cmd = "zsh ~/Library/Caches/Orchard/orchard-install.sh ~/" + inbox + "/" + remote_name + " ~/Library/Caches/Orchard/icons; "
                  "rc=$?; rm -f ~/" + inbox + "/" + remote_name + "; exit $rc";
    }
    // archs, min_macos and macos (the runtime's sw_vers) come from newer orchard-install.sh only.
    struct Found { std::string id, name, ver, app, png, archs, min_macos, macos; };
    std::vector<Found> found;
    std::string last_error;
    int rc = streamer_.guest_exec(
        install_cmd,
        nullptr, 120 * 60 * 1000,   // Xcode: unpacking a .xip and its first-launch setup
        [&](const std::string& line) {
            if (line.rfind("STAGE ", 0) == 0) set(60, line.substr(6));
            else if (line.rfind("ERROR ", 0) == 0) last_error = line.substr(6);
            else if (line.rfind("APP ", 0) == 0) {
                auto f = split(line.substr(4), '\t');
                if (f.size() >= 5 && !f[0].empty()) {
                    f.resize(8);
                    found.push_back({f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]});
                }
            }
        });
    if (rc != 0 || found.empty()) {
        std::string why = last_error.empty() ? "the installer stopped unexpectedly" : last_error;
        fail(std::string(builtin ? "Couldn't add " : "Couldn't install ") +
             (builtin ? guest_app_name(path) : utf8_stem(path)) + ": " + why + ".");
        return;
    }

    // 4. Icons, registry, shortcuts.
    set(85, "Adding to Start menu and Desktop");
    std::vector<std::string> ids, names, warnings;
    std::string open_id;     // the first app that can run; one that can't would only fail to open
    for (auto& a : found) {
        std::string png = root_ + "\\runtime\\apps\\icons\\" + a.id + ".png";
        std::string ico = root_ + "\\runtime\\apps\\icons\\" + a.id + ".ico";
        fs::create_directories(root_ + "\\runtime\\apps\\icons", ec);
        if (streamer_.copy_from_guest(a.png, png)) png_to_ico(png, ico);

        AppBundleInfo info;
        info.id = a.id;
        info.name = a.name;
        info.version = a.ver;
        info.bundle_path = a.app;                         // path inside the runtime
        info.executable_path = a.app;
        info.icon_path = fs::exists(png, ec) ? png : std::string();
        info.min_macos = a.min_macos;
        info.arch = arch_from_names(a.archs);
        info.requires_arm64_translation = info.arch == BinaryArch::Arm64;
        // Kept in the library either way (it's in macOS now), marked as unable to run (#62).
        const AppVerdict verdict = app_verdict(info.arch, a.min_macos, a.macos.empty() ? kRuntimeMacosVersion : a.macos);
        if (verdict != AppVerdict::Ok)
            warnings.push_back(verdict_message(verdict, a.name, a.min_macos, a.macos.empty() ? kRuntimeMacosVersion : a.macos));
        else if (open_id.empty())
            open_id = a.id;
        {
            std::lock_guard<std::mutex> lk(registry_mu_);
            registry_.upsert(info);
            registry_.save();
        }
        std::string lnk;
        create_app_start_menu_shortcut(a.name, a.id, fs::exists(ico, ec) ? ico : std::string(), lnk);
        ids.push_back(a.id);
        names.push_back(a.name);
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        st_.app_ids = ids;
        st_.app_names = names;
        for (const auto& w : warnings) st_.warning += (st_.warning.empty() ? "" : " ") + w;
        if (open_after && open_id.empty()) st_.opens = false;
    }

    // 5. Open it.
    if (open_after && !open_id.empty()) {
        set(95, "Opening " + names[static_cast<size_t>(std::find(ids.begin(), ids.end(), open_id) - ids.begin())]);
        std::string lerr;
        streamer_.launch_app(open_id, lerr);
    }
    std::lock_guard<std::mutex> lk(mu_);
    st_.percent = 100;
    st_.stage = names.size() == 1 ? (names.front() + (builtin ? " is ready" : " is installed")) : (std::to_string(names.size()) + " apps installed");
    if (names.size() == 1 && !warnings.empty()) st_.stage = names.front() + " was added, but can't run in Orchard";
    st_.running = false;
    st_.done = true;
    st_.ok = true;
}

} // namespace orchard::runtime
