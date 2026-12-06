#include "wsm/share_settings.hpp"

#include <windows.h>
#include <shobjidl.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

namespace wsm::runtime {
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

HWND manager_window() { return FindWindowW(L"WsmNativeManagerWindow", nullptr); }

} // namespace

// ---------------------------------------------------------------- paths

bool share_segment_ok(const std::string& s) {
    if (s.empty() || s == "." || s == ".." || s.size() > 255) return false;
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

SharePolicy::SharePolicy(const ShareSettings& s) : mode_(s.mode) {
    if (mode_ != ShareMode::Folders) return;
    for (const auto& f : s.folders) {
        std::wstring c = final_path_of(f.path);
        if (c.empty() || !is_dir(c)) continue;
        roots_.push_back({c, f.read_only});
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

ShareAccess SharePolicy::classify(const std::wstring& canonical) const {
    const SharedFolder* best = nullptr;
    for (const auto& root : roots_)
        if (path_within(canonical, root.path) && (!best || root.path.size() > best->path.size())) best = &root;
    if (best) return best->read_only ? ShareAccess::ReadOnly : ShareAccess::ReadWrite;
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
        if (resolved.empty()) { add(root.path.substr(0, 1)); continue; }
        if (root.path.size() <= resolved.size() || !path_within(root.path, resolved)) continue;
        size_t from = resolved.size() + (resolved.back() == L'\\' ? 0 : 1);
        add(root.path.substr(from, root.path.find(L'\\', from) - from));
    }
    return out;
}

bool SharePolicy::holds_chosen_folder(const std::wstring& resolved) const {
    for (const auto& root : roots_) if (path_within(root.path, resolved)) return true;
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

ShareSettings load_share_settings(const std::string& wsm_root) {
    ShareSettings s;
    std::error_code ec;
    s.mode = fs::exists(config_dir(wsm_root) + "\\share-off", ec) ? ShareMode::Off : saved_on_mode(wsm_root);
    // The lines are UTF-8; wsm_root is an ANSI path like everywhere else in wsmd.
    std::ifstream in(config_dir(wsm_root) + "\\share-folders");
    for (std::string line; std::getline(in, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.size() < 4 || (line.rfind("rw ", 0) != 0 && line.rfind("ro ", 0) != 0)) continue;
        const std::wstring p = widen(line.substr(3));
        if (drive_path(p) && !find_folder(s.folders, p)) s.folders.push_back({p, line[1] == 'o'});
    }
    return s;
}

bool save_share_settings(const std::string& wsm_root, const ShareSettings& s, std::string& error) {
    std::error_code ec;
    const std::string dir = config_dir(wsm_root);
    fs::create_directories(dir, ec);
    {
        std::ofstream out(dir + "\\share-folders", std::ios::binary | std::ios::trunc);
        for (const auto& f : s.folders) out << (f.read_only ? "ro " : "rw ") << narrow(f.path) << "\r\n";
        if (!out) { error = "WSM couldn't save the shared folders."; return false; }
    }
    if (s.mode == ShareMode::Off) {
        std::ofstream(dir + "\\share-off") << "off\n";
    } else {
        std::ofstream(dir + "\\share-mode", std::ios::trunc) << mode_name(s.mode) << "\n";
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

bool share_settings_widen(const ShareSettings& prev, const ShareSettings& next) {
    if (next.mode == ShareMode::Off) return false;
    if (prev.mode == ShareMode::Off) return true;
    if (next.mode == ShareMode::AllDrives) return prev.mode != ShareMode::AllDrives;
    if (prev.mode == ShareMode::AllDrives) return false;
    for (const auto& f : next.folders) {
        const SharedFolder* was = find_folder(prev.folders, f.path);
        if (!was || (was->read_only && !f.read_only)) return true;
    }
    return false;
}

// ---------------------------------------------------------------- API

bool handle_share_api(const ShareApi& api, const std::string& method, const std::string& path,
                      const std::string& request_body, int& status, std::string& body) {
    if (path != "/api/share" && path.rfind("/api/share/", 0) != 0) return false;
    std::string arg = request_body;
    while (!arg.empty() && (arg.back() == '\r' || arg.back() == '\n' || arg.back() == ' ')) arg.pop_back();
    const ShareSettings prev = load_share_settings(api.wsm_root);
    ShareSettings next = prev;
    std::string question;
    status = 200;

    if (method == "GET" && path == "/api/share") {
        body = share_settings_json(prev);
        return true;
    } else if (method == "POST" && (path == "/api/share" || path == "/api/share/mode")) {
        if (path == "/api/share" && (arg == "on" || arg == "off")) next.mode = arg == "on" ? saved_on_mode(api.wsm_root) : ShareMode::Off;
        else if (path == "/api/share/mode" && (arg == "all" || arg == "folders" || arg == "off"))
            next.mode = arg == "all" ? ShareMode::AllDrives : arg == "folders" ? ShareMode::Folders : ShareMode::Off;
        else { status = 400; body = fail("Unknown sharing mode."); return true; }
        question = next.mode == ShareMode::AllDrives
                       ? "Let macOS read and change everything on your Windows drives?\n\nMac apps will see all of this PC's drives in ~/Windows."
                       : "Let macOS see the folders chosen in WSM Settings > Files?";
    } else if (method == "POST" && path == "/api/share/folders/add") {
        if (arg != "ro" && arg != "rw") { status = 400; body = fail("Say ro or rw."); return true; }
        if (next.folders.size() >= 64) { status = 400; body = fail("Up to 64 folders can be shared."); return true; }
        // The folder comes from the Windows picker only, never from the request.
        const std::wstring picked = api.pick_folder ? api.pick_folder() : std::wstring();
        if (picked.empty()) { body = "{\"ok\":false,\"cancelled\":true}"; return true; }
        std::wstring canonical;
        std::string error;
        if (!validate_share_folder(picked, canonical, error)) { status = 400; body = fail(error); return true; }
        bool found = false;
        for (auto& f : next.folders)
            if (iequal(f.path, canonical)) { f.read_only = arg == "ro"; found = true; }
        if (!found) next.folders.push_back({canonical, arg == "ro"});
    } else if (method == "POST" && path == "/api/share/folders/remove") {
        const std::wstring p = widen(arg);
        auto it = std::remove_if(next.folders.begin(), next.folders.end(), [&](const SharedFolder& f) { return iequal(f.path, p); });
        if (it == next.folders.end()) { status = 404; body = fail("That folder isn't shared."); return true; }
        next.folders.erase(it, next.folders.end());
    } else if (method == "POST" && path == "/api/share/folders/access") {
        const bool ro = arg.rfind("ro ", 0) == 0;
        if (!ro && arg.rfind("rw ", 0) != 0) { status = 400; body = fail("Say ro or rw and the folder."); return true; }
        const std::wstring p = widen(arg.substr(3));
        bool found = false;
        for (auto& f : next.folders) if (iequal(f.path, p)) { f.read_only = ro; found = true; }
        if (!found) { status = 404; body = fail("That folder isn't shared."); return true; }
        question = "Let macOS change the files in " + arg.substr(3) + "?";
    } else {
        status = 404;
        body = fail("Unknown request.");
        return true;
    }

    // The runtime (and any web page) can send these requests too: whatever widens access is
    // confirmed by the person at the PC.
    if (share_settings_widen(prev, next) && !question.empty() && !(api.confirm && api.confirm(question))) {
        status = 403;
        body = fail("Not changed.");
        return true;
    }
    std::string error;
    if (!save_share_settings(api.wsm_root, next, error)) { status = 500; body = fail(error); return true; }
    if (api.apply) api.apply(next);
    body = with_ok(share_settings_json(next));
    return true;
}

// ---------------------------------------------------------------- Windows dialogs

std::wstring pick_share_folder_dialog() {
    std::wstring result;
    // A dialog needs an STA thread of its own (wsmd's threads are MTA).
    std::thread dialog([&] {
        const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        IFileOpenDialog* picker = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker)))) {
            picker->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
            picker->SetTitle(L"Choose a folder to share with macOS");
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
    return MessageBoxW(owner, widen(question).c_str(), L"WSM: Windows files in macOS",
                       MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND | MB_TOPMOST) == IDYES;
}

void notify_not_shared(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return;
    std::wstring list;
    for (size_t i = 0; i < paths.size() && i < 5; ++i) list += L"\n  " + fs::path(paths[i]).filename().wstring();
    if (paths.size() > 5) list += L"\n  ...";
    const std::wstring text =
        L"These items aren't in a folder shared with macOS:" + list +
        L"\n\nFiles were copied to Downloads/WSM in macOS, so changes stay in the copy; folders can't be opened."
        L"\n\nTo open them in place, add their folder in WSM Settings > Files.";
    std::thread([text] {
        MessageBoxW(manager_window(), text.c_str(), L"WSM: Windows files in macOS",
                    MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND | MB_TOPMOST);
    }).detach();
}

} // namespace wsm::runtime
