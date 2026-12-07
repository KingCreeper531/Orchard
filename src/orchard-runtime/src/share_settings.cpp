#include "orchard/share_settings.hpp"

#include <windows.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <knownfolders.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

namespace orchard::runtime {
namespace fs = std::filesystem;

namespace {

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string jesc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if (static_cast<unsigned char>(c) >= 0x20) o += c;
    }
    return o;
}

// Ordinal, case-insensitive (what NTFS does for names).
bool iequal(const wchar_t* a, size_t na, const wchar_t* b, size_t nb) {
    return CompareStringOrdinal(a, static_cast<int>(na), b, static_cast<int>(nb), TRUE) == CSTR_EQUAL;
}
bool iequal(const std::wstring& a, const std::wstring& b) { return iequal(a.data(), a.size(), b.data(), b.size()); }

// X:\ or X:\... with backslashes only.
bool drive_path(const std::wstring& p) {
    return p.size() >= 3 && std::iswalpha(p[0]) && p[0] < 0x80 && p[1] == L':' && p[2] == L'\\' &&
           p.find(L'/') == std::wstring::npos;
}

std::wstring strip_trailing_sep(std::wstring p) {
    while (p.size() > 3 && p.back() == L'\\') p.pop_back();
    return p;
}

bool is_dir(const std::wstring& p) {
    const DWORD a = GetFileAttributesW((L"\\\\?\\" + p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::string mode_name(ShareMode m) { return m == ShareMode::Off ? "off" : m == ShareMode::Folders ? "folders" : "all"; }

std::string config_dir(const std::string& root) { return root + "\\runtime\\config"; }

// The mode sharing comes back in when it's switched on again.
ShareMode saved_on_mode(const std::string& root) {
    std::ifstream in(config_dir(root) + "\\share-mode");
    std::string m;
    in >> m;
    return m == "folders" ? ShareMode::Folders : ShareMode::AllDrives;
}

const SharedFolder* find_folder(const std::vector<SharedFolder>& v, const std::wstring& p) {
    for (auto& f : v) if (iequal(f.path, p)) return &f;
    return nullptr;
}

std::string with_ok(const std::string& json) { return "{\"ok\":true," + json.substr(1); }
std::string fail(const std::string& error) { return "{\"ok\":false,\"error\":\"" + jesc(error) + "\"}"; }

HWND manager_window() { return FindWindowW(L"OrchardNativeManagerWindow", nullptr); }

} // namespace

// ---------------------------------------------------------------- paths

bool share_segment_ok(const std::string& s) {
    if (s.empty() || s == "." || s == "..") return false;
    // NTFS allows 255 UTF-16 units per name (a CJK character is 3 UTF-8 bytes but 1 unit).
    const int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (units <= 0 || units > 255) return false;
    for (unsigned char c : s)
        if (c < 0x20 || c == 0x7f || c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' ||
            c == '>' || c == '|')
            return false;
    if (s.back() == '.' || s.back() == ' ') return false;
    // Device names, with or without an extension ("nul.txt" is NUL too).
    std::string base = s.substr(0, s.find('.'));
    while (!base.empty() && base.back() == ' ') base.pop_back();
    for (auto& c : base) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    static const char* devices[] = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$", "CLOCK$"};
    for (auto* d : devices) if (base == d) return false;
    if (base.size() == 4 && (base.rfind("COM", 0) == 0 || base.rfind("LPT", 0) == 0) && base[3] >= '0' && base[3] <= '9')
        return false;
    // COM¹ ... LPT³ (superscript digits, UTF-8 C2 B9 / C2 B2 / C2 B3) are devices as well.
    if (base.size() == 5 && (base.rfind("COM", 0) == 0 || base.rfind("LPT", 0) == 0) &&
        static_cast<unsigned char>(base[3]) == 0xC2 &&
        (static_cast<unsigned char>(base[4]) == 0xB9 || static_cast<unsigned char>(base[4]) == 0xB2 ||
         static_cast<unsigned char>(base[4]) == 0xB3))
        return false;
    return true;
}

bool path_within(const std::wstring& path, const std::wstring& root) {
    if (root.empty() || path.size() < root.size()) return false;
    if (!iequal(path.data(), root.size(), root.data(), root.size())) return false;
    if (path.size() == root.size()) return true;
    return root.back() == L'\\' || path[root.size()] == L'\\';
}

std::wstring final_path_of(const std::wstring& path) {
    if (!drive_path(path)) return {};
    // \\?\: no Win32 renaming of the (already validated) names on the way in.
    HANDLE h = CreateFileW((L"\\\\?\\" + path).c_str(), FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::wstring buf(1024, L'\0');
    DWORD n = GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (n >= buf.size()) {
        buf.assign(n + 1, L'\0');
        n = GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    }
    CloseHandle(h);
    if (n == 0 || n >= buf.size()) return {};
    buf.resize(n);
    if (buf.rfind(L"\\\\?\\", 0) == 0) buf.erase(0, 4);
    // \\?\UNC\server\share (a mapped network drive, a link to a share): not a local drive.
    if (!drive_path(buf)) return {};
    buf[0] = static_cast<wchar_t>(std::towupper(buf[0]));
    return strip_trailing_sep(buf);
}

std::wstring resolve_share_path(const std::wstring& path) {
    if (!drive_path(path)) return {};
    std::wstring cur = strip_trailing_sep(path), rest;
    for (;;) {
        std::wstring f = final_path_of(cur);
        if (!f.empty()) return rest.empty() ? f : (f.back() == L'\\' ? f : f + L"\\") + rest;
        // Only a name that really isn't there may be resolved through its parent; one that
        // exists but can't be opened (a dangling link, no access) is refused.
        const DWORD a = GetFileAttributesW((L"\\\\?\\" + cur).c_str());
        const DWORD e = GetLastError();
        if (a != INVALID_FILE_ATTRIBUTES || (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND)) return {};
        const size_t slash = cur.find_last_of(L'\\');
        if (cur.size() <= 3 || slash == std::wstring::npos) return {};
        const std::wstring name = cur.substr(slash + 1);
        rest = rest.empty() ? name : name + L"\\" + rest;
        cur = slash == 2 ? cur.substr(0, 3) : cur.substr(0, slash);
    }
}

// ---------------------------------------------------------------- policy

SharePolicy::SharePolicy(const ShareSettings& s, const std::vector<std::wstring>& hidden) : mode_(s.mode) {
    if (mode_ != ShareMode::Folders) return;
    for (const auto& f : s.folders) {
        const std::wstring c = final_path_of(f.path);
        if (!c.empty() && !is_dir(c)) continue;   // a file, not a folder
        if (c.empty() && !drive_path(f.path)) continue;
        roots_.push_back({c.empty() ? strip_trailing_sep(f.path) : c, f.read_only});
    }
    for (const auto& h : hidden) {
        if (strip_trailing_sep(h).size() <= 3) continue;   // never a whole drive by accident
        const std::wstring c = final_path_of(h);
        if (!c.empty()) hidden_.push_back(c);
        else if (drive_path(h)) hidden_.push_back(strip_trailing_sep(h));
    }
}

ShareAccess SharePolicy::access(const std::wstring& path, std::wstring* resolved) const {
    if (mode_ == ShareMode::Off) return ShareAccess::Denied;
    if (mode_ == ShareMode::AllDrives) {
        if (resolved) *resolved = path;
        return ShareAccess::ReadWrite;
    }
    const std::wstring full = resolve_share_path(path);
    if (full.empty()) return ShareAccess::Denied;
    // The path to work on: the parent resolved, the last name as asked. So foo.txt -> Foo.txt
    // stays a rename, and DELETE of a link deletes the link, not what it points to.
    std::wstring op = full;
    const size_t slash = path.find_last_of(L'\\');
    if (path.size() > 3 && slash != std::wstring::npos) {
        const std::wstring parent = resolve_share_path(slash == 2 ? path.substr(0, 3) : path.substr(0, slash));
        if (!parent.empty()) op = (parent.back() == L'\\' ? parent : parent + L"\\") + path.substr(slash + 1);
    }
    ShareAccess a = classify(full);
    // A link: what it leads to and where it sits must both allow it.
    if (!iequal(op, full)) a = std::min(a, classify(op));
    if (resolved) *resolved = op;
    return a;
}

bool SharePolicy::hidden(const std::wstring& resolved) const {
    for (const auto& h : hidden_) if (path_within(resolved, h)) return true;
    return false;
}

ShareAccess SharePolicy::classify(const std::wstring& canonical) const {
    if (hidden(canonical)) return ShareAccess::Denied;
    const SharedFolder* best = nullptr;
    for (const auto& root : roots_)
        if (path_within(canonical, root.path) && (!best || root.path.size() > best->path.size())) best = &root;
    // A chosen folder that isn't there (yet) shares nothing, so macOS can't create it either.
    if (best) return !is_dir(best->path) ? ShareAccess::Denied : best->read_only ? ShareAccess::ReadOnly : ShareAccess::ReadWrite;
    for (const auto& root : roots_)
        if (path_within(root.path, canonical)) return ShareAccess::Listing;
    return ShareAccess::Denied;
}

std::vector<std::wstring> SharePolicy::listing(const std::wstring& resolved) const {
    std::vector<std::wstring> out;
    auto add = [&](const std::wstring& n) {
        for (auto& o : out) if (iequal(o, n)) return;
        out.push_back(n);
    };
    for (const auto& root : roots_) {
        if (!is_dir(root.path)) continue;   // not there right now
        if (resolved.empty()) { add(root.path.substr(0, 1)); continue; }
        if (root.path.size() <= resolved.size() || !path_within(root.path, resolved)) continue;
        size_t from = resolved.size() + (resolved.back() == L'\\' ? 0 : 1);
        add(root.path.substr(from, root.path.find(L'\\', from) - from));
    }
    return out;
}

bool SharePolicy::holds_protected(const std::wstring& resolved) const {
    for (const auto& root : roots_) if (path_within(root.path, resolved)) return true;
    for (const auto& h : hidden_) if (path_within(h, resolved)) return true;
    return false;
}

std::wstring SharePolicy::shared_path_of(const std::wstring& path) const {
    if (mode_ == ShareMode::Off) return {};
    if (mode_ == ShareMode::AllDrives) return path;
    std::wstring p = path;
    std::replace(p.begin(), p.end(), L'/', L'\\');
    if (p.rfind(L"\\\\?\\", 0) == 0 && p.size() > 6 && p[5] == L':') p.erase(0, 4);
    const std::wstring f = final_path_of(p);
    if (f.empty()) return {};
    const ShareAccess a = access(f);
    return a == ShareAccess::ReadOnly || a == ShareAccess::ReadWrite ? f : std::wstring();
}

// ---------------------------------------------------------------- settings

ShareSettings load_share_settings(const std::string& orchard_root) {
    ShareSettings s;
    std::error_code ec;
    s.mode = fs::exists(config_dir(orchard_root) + "\\share-off", ec) ? ShareMode::Off : saved_on_mode(orchard_root);
    // The lines are UTF-8; orchard_root is an ANSI path like everywhere else in orchardd.
    std::ifstream in(config_dir(orchard_root) + "\\share-folders");
    for (std::string line; std::getline(in, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.size() < 4 || (line.rfind("rw ", 0) != 0 && line.rfind("ro ", 0) != 0)) continue;
        const std::wstring p = widen(line.substr(3));
        if (drive_path(p) && !find_folder(s.folders, p)) s.folders.push_back({p, line[1] == 'o'});
    }
    return s;
}

bool save_share_settings(const std::string& orchard_root, const ShareSettings& s, std::string& error) {
    std::error_code ec;
    const std::string dir = config_dir(orchard_root);
    fs::create_directories(dir, ec);
    {
        std::ofstream out(dir + "\\share-folders", std::ios::binary | std::ios::trunc);
        for (const auto& f : s.folders) out << (f.read_only ? "ro " : "rw ") << narrow(f.path) << "\r\n";
        if (!out) { error = "Orchard couldn't save the shared folders."; return false; }
    }
    if (s.mode == ShareMode::Off) {
        std::ofstream off(dir + "\\share-off");
        off << "off\n";
        if (!off) { error = "Orchard couldn't save the sharing setting."; return false; }
    } else {
        std::ofstream mode(dir + "\\share-mode", std::ios::trunc);
        mode << mode_name(s.mode) << "\n";
        if (!mode) { error = "Orchard couldn't save the sharing setting."; return false; }
        mode.close();
        fs::remove(dir + "\\share-off", ec);
    }
    return true;
}

std::string share_settings_json(const ShareSettings& s) {
    std::ostringstream o;
    o << "{\"enabled\":" << (s.mode != ShareMode::Off ? "true" : "false") << ",\"mode\":\"" << mode_name(s.mode)
      << "\",\"folders\":[";
    for (size_t i = 0; i < s.folders.size(); ++i) {
        const auto& f = s.folders[i];
        o << (i ? "," : "") << "{\"path\":\"" << jesc(narrow(f.path)) << "\",\"read_only\":" << (f.read_only ? "true" : "false")
          << ",\"available\":" << (is_dir(f.path) ? "true" : "false") << "}";
    }
    o << "],\"mac_path\":\"~/Windows\"}";
    return o.str();
}

bool validate_share_folder(const std::wstring& picked, std::wstring& canonical, std::string& error) {
    std::wstring p = picked;
    std::replace(p.begin(), p.end(), L'/', L'\\');
    if (!drive_path(p)) { error = "Choose a folder on one of this PC's drives (network folders can't be shared)."; return false; }
    const wchar_t root[4] = {static_cast<wchar_t>(std::towupper(p[0])), L':', L'\\', 0};
    const UINT type = GetDriveTypeW(root);
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) { error = "Choose a folder on a local or USB drive."; return false; }
    canonical = final_path_of(strip_trailing_sep(p));
    if (canonical.empty() || !is_dir(canonical)) { error = "That folder isn't available."; return false; }
    return true;
}

ShareDefault apply_default_share_settings(const std::string& orchard_root, const std::vector<std::wstring>& folders) {
    std::error_code ec;
    const std::string dir = config_dir(orchard_root);
    // Decided once a mode is saved. share-folders alone doesn't count: it is written first, so a
    // save cut short there must not leave a new installation on the all-drives fallback.
    for (const char* f : {"share-mode", "share-off"})
        if (fs::exists(dir + "\\" + f, ec)) return ShareDefault::None;
    const bool existing = fs::exists(dir + "\\runtime-ready.json", ec) || fs::exists(dir + "\\runtime-ready-before-reset.json", ec);
    ShareSettings s;
    if (existing) {
        s.mode = ShareMode::AllDrives;
    } else {
        s.mode = ShareMode::Folders;
        for (const auto& f : folders) {
            std::wstring canonical;
            std::string error;
            if (!f.empty() && validate_share_folder(f, canonical, error) && !find_folder(s.folders, canonical))
                s.folders.push_back({canonical, false});
        }
    }
    std::string error;
    if (!save_share_settings(orchard_root, s, error)) return ShareDefault::None;
    return existing ? ShareDefault::ExistingAllDrives : ShareDefault::NewInstallFolders;
}

std::vector<std::wstring> default_share_folders() {
    std::vector<std::wstring> out;
    for (REFKNOWNFOLDERID id : {FOLDERID_Desktop, FOLDERID_Documents, FOLDERID_Downloads}) {
        PWSTR p = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) out.emplace_back(p);
        CoTaskMemFree(p);
    }
    return out;
}

bool share_settings_widen(const ShareSettings& prev, const ShareSettings& next) {
    if (next.mode != ShareMode::Off) {
        if (prev.mode == ShareMode::Off) return true;
        if (next.mode == ShareMode::AllDrives && prev.mode != ShareMode::AllDrives) return true;
    }
    for (const auto& f : next.folders) {
        const SharedFolder* was = find_folder(prev.folders, f.path);
        if (!was || (was->read_only && !f.read_only)) return true;
    }
    return false;
}

// ---------------------------------------------------------------- API

namespace {
// Who may be asking: the request can't tell Orchard Manager from a program in macOS.
const char* kAsker = "Orchard, or a program inside macOS, asks to ";

std::string widen_question(const ShareSettings& prev, const ShareSettings& next) {
    if (next.mode == ShareMode::AllDrives && prev.mode != ShareMode::AllDrives)
        return std::string(kAsker) + "let macOS read and change everything on your Windows drives (~/Windows in macOS).\n\nAllow it?";
    if (prev.mode == ShareMode::Off && next.mode != ShareMode::Off)
        return std::string(kAsker) + "let macOS see the folders chosen in Orchard Settings > Files again.\n\nAllow it?";
    std::string list;
    for (const auto& f : next.folders) {
        const SharedFolder* was = find_folder(prev.folders, f.path);
        if (!was || (was->read_only && !f.read_only)) list += "\n  " + narrow(f.path);
    }
    return std::string(kAsker) + "let macOS change the files in:" + list + "\n\nAllow it?";
}

std::wstring path_of_root(const std::string& orchard_root) { return fs::path(orchard_root).wstring(); }   // ANSI, as orchardd keeps it
} // namespace

ShareController::ShareController(std::string orchard_root, Apply apply, std::function<std::wstring()> pick_folder,
                                 std::function<bool(const std::string&)> confirm, std::vector<std::wstring> hidden, bool async)
    : root_(std::move(orchard_root)), apply_(std::move(apply)), pick_(std::move(pick_folder)), confirm_(std::move(confirm)),
      hidden_(std::move(hidden)), async_(async) {
    // Orchard's own folder: its runtime\config holds these settings, its runtime the Mac's disk.
    hidden_.push_back(path_of_root(root_));
    current_ = load_share_settings(root_);
    on_mode_ = saved_on_mode(root_);
    std::lock_guard<std::mutex> l(mu_);
    if (apply_) apply_(SharePolicy(current_, hidden_), current_.mode != ShareMode::Off);
}

ShareController::~ShareController() { wait_idle(); }

void ShareController::wait_idle() {
    std::thread t;
    {
        std::lock_guard<std::mutex> l(mu_);
        t = std::move(worker_);
    }
    if (t.joinable()) t.join();
}

ShareSettings ShareController::settings() const {
    std::lock_guard<std::mutex> l(mu_);
    return current_;
}

bool ShareController::pending() const {
    std::lock_guard<std::mutex> l(mu_);
    return busy_;
}

std::string ShareController::state_json_locked() const {
    const std::string j = share_settings_json(current_);
    return "{\"pending\":" + std::string(busy_ ? "true" : "false") + ",\"message\":\"" + jesc(message_) + "\"," + j.substr(1);
}

bool ShareController::commit_locked(const ShareSettings& next, std::string& error) {
    if (!save_share_settings(root_, next, error)) return false;
    current_ = next;
    if (next.mode != ShareMode::Off) on_mode_ = next.mode;
    if (apply_) apply_(SharePolicy(current_, hidden_), current_.mode != ShareMode::Off);
    return true;
}

void ShareController::run_dialog(std::function<void()> job) {
    // Called with busy_ set. The thread before this one has finished (busy_ was clear).
    if (!async_) { job(); std::lock_guard<std::mutex> l(mu_); busy_ = false; return; }
    std::thread old;
    {
        std::lock_guard<std::mutex> l(mu_);
        old = std::move(worker_);
    }
    if (old.joinable()) old.join();
    std::lock_guard<std::mutex> l(mu_);
    worker_ = std::thread([this, job] {
        job();
        std::lock_guard<std::mutex> l2(mu_);
        busy_ = false;
    });
}

bool ShareController::handle(const std::string& method, const std::string& path, const std::string& request_body, int& status,
                             std::string& body) {
    if (path != "/api/share" && path.rfind("/api/share/", 0) != 0) return false;
    std::string arg = request_body;
    while (!arg.empty() && (arg.back() == '\r' || arg.back() == '\n' || arg.back() == ' ')) arg.pop_back();
    status = 200;
    auto done = [&](int st, const std::string& b) { status = st; body = b; return true; };
    auto busy_reply = [&] {
        return done(409, "{\"ok\":false,\"busy\":true,\"error\":\"Answer Orchard's question on the Windows desktop first.\"}");
    };

    if (method == "GET" && path == "/api/share") {
        std::lock_guard<std::mutex> l(mu_);
        return done(200, state_json_locked());
    }
    if (method != "POST") return done(404, fail("Unknown request."));

    if (path == "/api/share/folders/add") {
        if (arg != "ro" && arg != "rw") return done(400, fail("Say ro or rw."));
        const bool ro = arg == "ro";
        {
            std::lock_guard<std::mutex> l(mu_);
            if (busy_) return busy_reply();
            if (current_.folders.size() >= 64) return done(400, fail("Up to 64 folders can be shared."));
            busy_ = true;
            message_.clear();
        }
        // The folder comes from the Windows picker only, never from the request; picking it is
        // the consent, so no second question.
        run_dialog([this, ro] {
            const std::wstring picked = pick_ ? pick_() : std::wstring();
            std::lock_guard<std::mutex> l(mu_);
            last_status_ = 200;
            if (picked.empty()) { last_body_ = "{\"ok\":false,\"cancelled\":true}"; return; }
            std::wstring canonical;
            std::string error;
            bool ok = validate_share_folder(picked, canonical, error);
            for (const auto& h : hidden_) {
                const std::wstring hc = final_path_of(h);
                if (ok && path_within(canonical, hc.empty() ? h : hc)) { ok = false; error = "Orchard's own folder can't be shared."; }
            }
            ShareSettings next = current_;
            if (ok) {
                bool found = false;
                for (auto& f : next.folders) if (iequal(f.path, canonical)) { f.read_only = ro; found = true; }
                if (!found) next.folders.push_back({canonical, ro});
                ok = commit_locked(next, error);
            }
            message_ = ok ? std::string() : error;
            last_status_ = ok ? 200 : 400;
            last_body_ = ok ? with_ok(state_json_locked()) : fail(error);
        });
        if (!async_) { std::lock_guard<std::mutex> l(mu_); return done(last_status_, last_body_); }
        std::lock_guard<std::mutex> l(mu_);
        return done(202, "{\"ok\":true," + state_json_locked().substr(1));
    }

    // Everything else is a change to the settings, kept as a function so a confirmed change is
    // made to the settings as they are when the answer comes.
    Change change;
    if (path == "/api/share" && (arg == "on" || arg == "off")) {
        change = [this, on = arg == "on"](ShareSettings& s) { s.mode = on ? on_mode_ : ShareMode::Off; return std::string(); };
    } else if (path == "/api/share/mode" && (arg == "all" || arg == "folders" || arg == "off")) {
        const ShareMode m = arg == "all" ? ShareMode::AllDrives : arg == "folders" ? ShareMode::Folders : ShareMode::Off;
        change = [m](ShareSettings& s) { s.mode = m; return std::string(); };
    } else if (path == "/api/share/folders/remove" && !arg.empty()) {
        const std::wstring p = widen(arg);
        change = [p](ShareSettings& s) {
            auto it = std::remove_if(s.folders.begin(), s.folders.end(), [&](const SharedFolder& f) { return iequal(f.path, p); });
            if (it == s.folders.end()) return std::string("That folder isn't shared.");
            s.folders.erase(it, s.folders.end());
            return std::string();
        };
    } else if (path == "/api/share/folders/access" && (arg.rfind("ro ", 0) == 0 || arg.rfind("rw ", 0) == 0)) {
        const bool ro = arg[1] == 'o';
        const std::wstring p = widen(arg.substr(3));
        change = [p, ro](ShareSettings& s) {
            bool found = false;
            for (auto& f : s.folders) if (iequal(f.path, p)) { f.read_only = ro; found = true; }
            return found ? std::string() : std::string("That folder isn't shared.");
        };
    } else {
        return done(path == "/api/share" || path == "/api/share/mode" ? 400 : 404, fail("Unknown request."));
    }

    std::unique_lock<std::mutex> l(mu_);
    ShareSettings next = current_;
    if (const std::string e = change(next); !e.empty()) return done(404, fail(e));
    std::string error;
    if (!share_settings_widen(current_, next)) {
        if (!commit_locked(next, error)) return done(500, fail(error));
        return done(200, with_ok(state_json_locked()));
    }
    // Wider access: asked on the Windows desktop, one question at a time.
    if (busy_) return busy_reply();
    busy_ = true;
    message_.clear();
    const std::string question = widen_question(current_, next);
    l.unlock();
    run_dialog([this, question, change] {
        const bool yes = confirm_ && confirm_(question);
        std::lock_guard<std::mutex> g(mu_);
        std::string err;
        ShareSettings now = current_;
        if (!yes) err = "Not changed.";
        else if (std::string e = change(now); !e.empty()) err = e;
        else if (!commit_locked(now, err) && err.empty()) err = "Orchard couldn't save the setting.";
        message_ = err;
        last_status_ = err.empty() ? 200 : err == "Not changed." ? 403 : 400;
        last_body_ = err.empty() ? with_ok(state_json_locked()) : fail(err);
    });
    if (!async_) { std::lock_guard<std::mutex> g(mu_); return done(last_status_, last_body_); }
    std::lock_guard<std::mutex> g(mu_);
    return done(202, "{\"ok\":true," + state_json_locked().substr(1));
}

// ---------------------------------------------------------------- Windows dialogs

std::wstring pick_share_folder_dialog() {
    std::wstring result;
    // A dialog needs an STA thread of its own (orchardd's threads are MTA).
    std::thread dialog([&] {
        const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        IFileOpenDialog* picker = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker)))) {
            picker->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
            // The request may have come from macOS: say who asks.
            picker->SetTitle(L"Orchard: choose a folder to share with macOS (asked by Orchard or macOS; Cancel if you didn't)");
            HWND owner = manager_window();
            if (owner) SetForegroundWindow(owner);
            if (SUCCEEDED(picker->Show(owner))) {
                IShellItem* item = nullptr;
                if (SUCCEEDED(picker->GetResult(&item))) {
                    PWSTR p = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) { result = p; CoTaskMemFree(p); }
                    item->Release();
                }
            }
            picker->Release();
        }
        if (SUCCEEDED(init)) CoUninitialize();
    });
    dialog.join();
    return result;
}

bool confirm_share_dialog(const std::string& question) {
    HWND owner = manager_window();
    if (owner) SetForegroundWindow(owner);
    return MessageBoxW(owner, widen(question).c_str(), L"Orchard: Windows files in macOS",
                       MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND | MB_TOPMOST) == IDYES;
}

void notify_not_shared(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return;
    std::wstring list;
    for (size_t i = 0; i < paths.size() && i < 5; ++i) list += L"\n  " + fs::path(paths[i]).filename().wstring();
    if (paths.size() > 5) list += L"\n  ...";
    const std::wstring text =
        L"These items aren't in a folder shared with macOS:" + list +
        L"\n\nFiles were copied to Downloads/Orchard in macOS, so changes stay in the copy; folders can't be opened."
        L"\n\nTo open them in place, add their folder in Orchard Settings > Files.";
    std::thread([text] {
        MessageBoxW(manager_window(), text.c_str(), L"Orchard: Windows files in macOS",
                    MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND | MB_TOPMOST);
    }).detach();
}

} // namespace orchard::runtime
