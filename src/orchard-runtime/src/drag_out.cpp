#include "orchard/drag_out.hpp"
#include "orchard/child_processes.hpp"
#include "orchard/share_settings.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <system_error>

namespace orchard::runtime {

namespace fs = std::filesystem;

namespace {

int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::wstring wide_of(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string utf8_of(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

bool parse_u64(const std::string& s, uint64_t& v) {
    if (s.empty() || s.size() > 20) return false;
    uint64_t r = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        const uint64_t d = static_cast<uint64_t>(c - '0');
        if (r > (UINT64_MAX - d) / 10) return false;
        r = r * 10 + d;
    }
    v = r;
    return true;
}

bool hex16(const std::wstring& name) {
    if (name.size() != 16) return false;
    for (wchar_t c : name) if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'))) return false;
    return true;
}

bool same_name(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

// Splits "stem.ext" (no extension when the dot is first or absent).
void split_ext(const std::wstring& name, std::wstring& stem, std::wstring& ext) {
    const size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) { stem = name; ext.clear(); return; }
    stem = name.substr(0, dot);
    ext = name.substr(dot);
}

// Cuts `s` to at most `n` UTF-16 units without splitting a surrogate pair.
std::wstring cut(const std::wstring& s, size_t n) {
    if (s.size() <= n) return s;
    size_t k = n;
    if (k > 0 && s[k] >= 0xDC00 && s[k] <= 0xDFFF) --k;
    return s.substr(0, k);
}

} // namespace

bool drag_out_enabled(const std::string& orchard_root) {
    std::error_code ec;
    return fs::exists(orchard_root + "\\runtime\\config\\experimental-drag-out", ec);
}

// ---------------------------------------------------------------- what macOS reports

std::string drag_pasteboard_jxa() {
    // One line, no single quotes (it goes inside '...' in zsh). Paths are percent-encoded, so a
    // line can't be split or forged by a file name, and "__ORCHARD_RC__ " (quick()'s end marker,
    // with its space) can't appear. filePathURL turns Finder's file reference URLs into paths;
    // symlinks are resolved so items reached through "~/Windows Documents" map back.
    return "ObjC.import(\"AppKit\");"
           "var o = [\"ORCHARDDRAG 1\"];"
           "var e = function (s) { try { return encodeURIComponent(s); } catch (x) { return \"\"; } };"
           "var pb = $.NSPasteboard.pasteboardWithName($.NSPasteboardNameDrag || $(\"Apple CFPasteboard drag\"));"
           "o.push(\"C \" + pb.changeCount);"
           "o.push(\"H \" + e(ObjC.unwrap($.NSHomeDirectory())));"
           "var u = pb.readObjectsForClassesOptions($([$.NSURL]), $({\"NSPasteboardURLReadingFileURLsOnlyKey\": true}));"
           "var fm = $.NSFileManager.defaultManager;"
           "var n = (u && !u.isNil()) ? u.count : 0;"
           "for (var i = 0; i < n && i < 256; i++) {"
           " var f = u.objectAtIndex(i).filePathURL;"
           " if (!f || f.isNil()) continue;"
           " var p = f.URLByResolvingSymlinksInPath.path;"
           " var a = fm.attributesOfItemAtPathError(p, null);"
           " var t = \"o\", s = 0;"
           " if (a && !a.isNil()) {"
           "  var y = ObjC.unwrap(a.objectForKey(\"NSFileType\"));"
           "  t = y === \"NSFileTypeRegular\" ? \"f\" : (y === \"NSFileTypeDirectory\" ? \"d\" : \"o\");"
           "  s = ObjC.unwrap(a.objectForKey(\"NSFileSize\")) || 0;"
           " }"
           " o.push(\"F \" + t + \" \" + Math.max(0, Math.floor(s)) + \" \" + e(ObjC.unwrap(p)));"
           "}"
           "if (n > 256) o.push(\"T \" + (n - 256));"
           "o.push(\"END\");"
           "o.join(\"\\n\");";
}

std::string drag_pasteboard_command() {
    return "osascript -l JavaScript -e '" + drag_pasteboard_jxa() + "'";
}

bool percent_decode(const std::string& in, std::string& out) {
    out.clear();
    auto hex = [](char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] != '%') { out.push_back(in[i]); continue; }
        if (i + 2 >= in.size()) return false;
        const int h = hex(in[i + 1]), l = hex(in[i + 2]);
        if (h < 0 || l < 0) return false;
        out.push_back(static_cast<char>(h * 16 + l));
        i += 2;
    }
    return true;
}

std::string sh_single_quote(const std::string& s) {
    std::string o = "'";
    for (char c : s) {
        if (c == '\'') o += "'\\''";
        else o.push_back(c);
    }
    return o + "'";
}

DragReply parse_drag_reply(const std::string& out) {
    DragReply r;
    bool in = false;
    size_t pos = 0;
    while (pos < out.size()) {
        size_t nl = out.find('\n', pos);
        if (nl == std::string::npos) nl = out.size();
        std::string line = out.substr(pos, nl - pos);
        pos = nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() > kMaxDragReplyLine) { if (in) ++r.truncated; continue; }
        if (!in) {
            if (line == "ORCHARDDRAG 1") in = true;
            continue;
        }
        if (line == "END") { r.complete = r.change_count >= 0; break; }
        if (line.size() < 2 || line[1] != ' ') continue;
        const std::string rest = line.substr(2);
        switch (line[0]) {
            case 'C': {
                uint64_t v = 0;
                if (parse_u64(rest, v) && v <= static_cast<uint64_t>(INT64_MAX)) r.change_count = static_cast<int64_t>(v);
                break;
            }
            case 'H': {
                std::string h;
                if (percent_decode(rest, h) && h.size() > 1 && h[0] == '/' && h.find('\0') == std::string::npos) {
                    while (h.size() > 1 && h.back() == '/') h.pop_back();
                    r.home = h;
                }
                break;
            }
            case 'F': {
                // F <kind> <size> <path>
                if (r.items.size() >= kMaxDragReplyItems) { ++r.truncated; break; }
                const size_t sp1 = rest.find(' ');
                if (sp1 != 1) { ++r.truncated; break; }
                const size_t sp2 = rest.find(' ', 2);
                if (sp2 == std::string::npos) { ++r.truncated; break; }
                DragItem it;
                it.kind = (rest[0] == 'f' || rest[0] == 'd') ? rest[0] : 'o';
                std::string p;
                if (!parse_u64(rest.substr(2, sp2 - 2), it.size) || !percent_decode(rest.substr(sp2 + 1), p) || p.empty() ||
                    p[0] != '/' || p.find('\0') != std::string::npos) {
                    ++r.truncated;
                    break;
                }
                it.path = p;
                r.items.push_back(std::move(it));
                break;
            }
            case 'T': {
                uint64_t v = 0;
                if (parse_u64(rest, v)) r.truncated += static_cast<size_t>(std::min<uint64_t>(v, 1u << 30));
                break;
            }
            default: break;
        }
    }
    if (!r.complete) { r.items.clear(); r.change_count = -1; }
    return r;
}

// ---------------------------------------------------------------- names and paths

std::wstring windows_path_of_guest(const std::string& guest_path, const std::string& home) {
    if (home.size() < 2 || home[0] != '/' || home.back() == '/') return {};
    const std::string prefix = home + "/Windows/";
    if (guest_path.size() <= prefix.size() || guest_path.compare(0, prefix.size(), prefix) != 0) return {};
    const std::string rest = guest_path.substr(prefix.size());
    std::vector<std::string> segs;
    size_t at = 0;
    for (;;) {
        const size_t sl = rest.find('/', at);
        segs.push_back(rest.substr(at, sl == std::string::npos ? std::string::npos : sl - at));
        if (sl == std::string::npos) break;
        at = sl + 1;
    }
    if (segs.size() < 2 || segs[0].size() != 1) return {};
    char drive = segs[0][0];
    if (drive >= 'a' && drive <= 'z') drive = static_cast<char>(drive - 'a' + 'A');
    if (drive < 'A' || drive > 'Z') return {};
    std::wstring out = std::wstring(1, static_cast<wchar_t>(drive)) + L":";
    for (size_t i = 1; i < segs.size(); ++i) {
        if (!share_segment_ok(segs[i])) return {};
        out += L"\\" + wide_of(segs[i]);
    }
    return out;
}

std::wstring drag_out_file_name(const std::string& guest_path) {
    std::string p = guest_path;
    while (!p.empty() && p.back() == '/') p.pop_back();
    const size_t sl = p.find_last_of('/');
    const std::string last = sl == std::string::npos ? p : p.substr(sl + 1);
    if (last.empty() || last == "." || last == "..") return {};
    std::wstring w = wide_of(last);   // invalid UTF-8 becomes U+FFFD
    for (auto& c : w)
        if (c < 0x20 || c == 0x7f || c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' || c == L'"' ||
            c == L'<' || c == L'>' || c == L'|')
            c = L'_';
    while (!w.empty() && (w.back() == L'.' || w.back() == L' ')) w.pop_back();
    while (!w.empty() && w.front() == L' ') w.erase(w.begin());
    if (w.empty()) return {};
    constexpr size_t kMax = 180;   // the staging folder's path comes in front of it
    if (w.size() > kMax) {
        std::wstring stem, ext;
        split_ext(w, stem, ext);
        if (ext.size() > 16) { stem = w; ext.clear(); }
        w = cut(stem, kMax - ext.size()) + ext;
        while (!w.empty() && (w.back() == L'.' || w.back() == L' ')) w.pop_back();
    }
    if (!share_segment_ok(utf8_of(w))) w = L"_" + w;     // device names: CON.txt -> _CON.txt
    if (w.empty() || !share_segment_ok(utf8_of(w))) return {};
    return w;
}

// ---------------------------------------------------------------- the plan

DragPlan plan_drag_out(const DragReply& reply, const std::function<std::wstring(const std::wstring&)>& shared_path,
                       const DragLimits& limits) {
    DragPlan plan;
    if (!reply.complete) return plan;
    for (size_t i = 0; i < reply.truncated; ++i) plan.skipped.push_back("over the item limit");
    for (const auto& it : reply.items) {
        if (plan.files.size() >= limits.max_files) { plan.skipped.push_back("over " + std::to_string(limits.max_files) + " files"); continue; }
        if (it.kind == 'd') { plan.skipped.push_back("folder"); continue; }
        if (it.kind != 'f') { plan.skipped.push_back("not a regular file"); continue; }
        const std::wstring mapped = windows_path_of_guest(it.path, reply.home);
        if (!mapped.empty()) {
            // On the Windows share: offered in place, only if the share serves it right now.
            const std::wstring served = shared_path ? shared_path(mapped) : std::wstring();
            if (served.empty()) { plan.skipped.push_back("on ~/Windows but not shared"); continue; }
            const DWORD a = GetFileAttributesW(served.c_str());
            if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY)) { plan.skipped.push_back("shared path is not a file"); continue; }
            DragFile f;
            f.direct = true;
            f.windows_path = served;
            f.size = it.size;
            plan.files.push_back(std::move(f));
            continue;
        }
        if (it.path.find_first_of("\r\n") != std::string::npos) { plan.skipped.push_back("line break in path"); continue; }
        std::wstring name = drag_out_file_name(it.path);
        if (name.empty()) { plan.skipped.push_back("no usable name"); continue; }
        if (it.size > limits.max_copy_bytes || plan.copy_bytes + it.size > limits.max_copy_bytes) {
            plan.skipped.push_back("over the copy size limit");
            continue;
        }
        // Unique in the staging folder, ignoring case: "a.txt", "a (2).txt", ...
        std::wstring stem, ext;
        split_ext(name, stem, ext);
        for (int n = 2;; ++n) {
            bool clash = false;
            for (const auto& f : plan.files) if (!f.direct && same_name(f.name, name)) { clash = true; break; }
            if (!clash) break;
            name = stem + L" (" + std::to_wstring(n) + L")" + ext;
        }
        DragFile f;
        f.guest_path = it.path;
        f.name = name;
        f.size = it.size;
        plan.copy_bytes += it.size;
        plan.files.push_back(std::move(f));
    }
    return plan;
}

// ---------------------------------------------------------------- staging on Windows

std::string drag_out_staging_root(const std::string& orchard_root) { return orchard_root + "\\cache\\dragout"; }

std::string random_hex16() {
    std::random_device rd;   // MSVC: rand_s, a CSPRNG
    static const char* hex = "0123456789abcdef";
    std::string s;
    for (int i = 0; i < 16; ++i) s.push_back(hex[rd() % 16]);
    return s;
}

size_t clean_drag_out_staging(const std::string& orchard_root, std::chrono::seconds max_age) {
    std::error_code ec;
    const fs::path root(drag_out_staging_root(orchard_root));
    if (!fs::is_directory(root, ec)) return 0;
    const auto now = fs::file_time_type::clock::now();
    std::vector<fs::path> old;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path p = it->path();
        if (!hex16(p.filename().wstring())) continue;
        std::error_code e2;
        const auto st = fs::symlink_status(p, e2);
        if (e2 || st.type() != fs::file_type::directory) continue;   // never follow a link out
        const auto t = fs::last_write_time(p, e2);
        if (e2 || now - t < max_age) continue;
        old.push_back(p);
    }
    size_t removed = 0;
    for (const auto& p : old) {
        std::error_code e2;
        if (fs::remove_all(p, e2) != static_cast<std::uintmax_t>(-1) && !e2) ++removed;
    }
    return removed;
}

std::string new_drag_out_staging(const std::string& orchard_root) {
    std::error_code ec;
    const std::string dir = drag_out_staging_root(orchard_root) + "\\" + random_hex16();
    fs::create_directories(dir, ec);
    if (ec || !fs::is_directory(dir, ec)) return {};
    return dir;
}

int64_t drag_out_steady_ms() { return steady_ms(); }

bool mark_from_internet(const std::wstring& path) {
    HANDLE h = CreateFileW((path + L":Zone.Identifier").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    static const char zone[] = "[ZoneTransfer]\r\nZoneId=3\r\n";
    DWORD wr = 0;
    const bool ok = WriteFile(h, zone, sizeof(zone) - 1, &wr, nullptr) && wr == sizeof(zone) - 1;
    CloseHandle(h);
    return ok;
}

CopyResult run_capped_copy(const std::string& cmdline, const std::wstring& local, uint64_t max_bytes, int64_t deadline_ms,
                           const std::function<bool()>& cancelled) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE out_r = nullptr, out_w = nullptr;
    if (!CreatePipe(&out_r, &out_w, &sa, 1 << 16)) return CopyResult::Failed;
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    // stdin and stderr go nowhere: only the file's bytes come through the pipe.
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    HANDLE file = CreateFileW(local.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nul;
    si.hStdOutput = out_w;
    si.hStdError = nul;
    PROCESS_INFORMATION pi{};
    std::string cl = cmdline;
    const bool started = nul != INVALID_HANDLE_VALUE && file != INVALID_HANDLE_VALUE &&
                         create_owned_process_a(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(out_w);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    CopyResult result = CopyResult::Failed;
    if (started) {
        CloseHandle(pi.hThread);
        uint64_t total = 0;
        bool exited = false;
        std::vector<char> buf(1 << 16);
        for (;;) {
            if (cancelled && cancelled()) { result = CopyResult::Cancelled; break; }
            if (steady_ms() > deadline_ms) { result = CopyResult::TimedOut; break; }
            DWORD avail = 0, n = 0;
            if (PeekNamedPipe(out_r, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                if (!ReadFile(out_r, buf.data(), static_cast<DWORD>(std::min<size_t>(avail, buf.size())), &n, nullptr) || n == 0) {
                    result = CopyResult::Failed;
                    break;
                }
                // Never more than the budget on disk, whatever size macOS claimed.
                if (total + n > max_bytes) { result = CopyResult::TooBig; break; }
                DWORD wr = 0;
                if (!WriteFile(file, buf.data(), n, &wr, nullptr) || wr != n) { result = CopyResult::Failed; break; }
                total += n;
                continue;
            }
            if (exited) {   // exited and the pipe is drained
                DWORD code = 1;
                GetExitCodeProcess(pi.hProcess, &code);
                result = code == 0 ? CopyResult::Ok : CopyResult::Failed;
                break;
            }
            if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) exited = true;
        }
        if (result != CopyResult::Ok) {
            TerminateProcess(pi.hProcess, 255);
            WaitForSingleObject(pi.hProcess, 2000);
        }
        CloseHandle(pi.hProcess);
    }
    CloseHandle(out_r);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (result != CopyResult::Ok) DeleteFileW(local.c_str());
    return result;
}

// ---------------------------------------------------------------- the controller

DragOutController::DragOutController(std::string orchard_root, Hooks hooks, DragLimits limits)
    : root_(std::move(orchard_root)), hooks_(std::move(hooks)), limits_(limits) {
    clean_drag_out_staging(root_, std::chrono::hours(24));
    std::lock_guard<std::mutex> lk(mu_);
    request_baseline_locked();
}

DragOutController::~DragOutController() { shutdown(); }

void DragOutController::shutdown() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stopping_ = true;
    }
    // A copy in progress sees stopping_ within ~20 ms and kills its ssh.
    if (worker_.joinable()) worker_.join();
}

bool DragOutController::stopping() const {
    std::lock_guard<std::mutex> lk(mu_);
    return stopping_;
}

int64_t DragOutController::baseline() const {
    std::lock_guard<std::mutex> lk(mu_);
    return baseline_;
}

bool DragOutController::swallow_input() const {
    std::lock_guard<std::mutex> lk(mu_);
    return committed_;
}

bool DragOutController::on_move(int x, int y) {
    std::lock_guard<std::mutex> lk(mu_);
    if (press_.down && std::abs(x - press_.x) + std::abs(y - press_.y) > 2) press_.moved = true;
    return committed_;
}

void DragOutController::request_baseline_locked() {
    want_baseline_ = true;
    baseline_ = -1;
    run_worker_locked();
}

void DragOutController::run_worker_locked() {
    if (busy_ || stopping_) return;            // the running worker picks the request up
    if (worker_.joinable()) worker_.join();    // finished: it cleared busy_ as its last step
    busy_ = true;
    worker_ = std::thread(&DragOutController::worker_main, this);
}

void DragOutController::worker_main() {
    for (;;) {
        std::unique_lock<std::mutex> lk(mu_);
        if (stopping_) { busy_ = false; return; }
        if (job_pending_) {
            job_pending_ = false;
            const uint64_t gen = job_gen_, window = job_window_;
            const int64_t base = job_baseline_;
            lk.unlock();
            drag_job(gen, window, base);
            continue;
        }
        // Read while no button is down: a drag can't start meanwhile.
        if (want_baseline_ && !press_.down) {
            want_baseline_ = false;
            reading_ = true;
            lk.unlock();
            read_baseline();
            continue;
        }
        busy_ = false;
        return;
    }
}

void DragOutController::read_baseline() {
    std::string out;
    int64_t count = -1;
    if (hooks_.quick && hooks_.quick(drag_pasteboard_command(), &out, 5000) == 0) {
        const DragReply r = parse_drag_reply(out);
        if (r.complete) count = r.change_count;
    }
    std::lock_guard<std::mutex> lk(mu_);
    reading_ = false;
    if (!want_baseline_) baseline_ = count;   // a newer request: read again
}

bool DragOutController::on_left_button(uint64_t window_id, bool pressed, int x, int y) {
    std::lock_guard<std::mutex> lk(mu_);
    if (committed_) return true;
    if (pressed) {
        // The last press never reported its release (its window closed, capture was taken): it
        // may have been a drag, so what the pasteboard holds is unknown until read again.
        if (press_.down) { want_baseline_ = true; baseline_ = -1; }
        ++gen_;
        press_ = Press{};
        press_.window = window_id;
        press_.x = x;
        press_.y = y;
        // Unknown while a read is pending or running: it may see this very drag.
        press_.baseline = (reading_ || want_baseline_) ? -1 : baseline_;
        press_.down = true;
        press_.gen = gen_;
        return false;
    }
    const bool was_down = press_.down;
    press_.down = false;
    const bool moved = press_.moved || std::abs(x - press_.x) + std::abs(y - press_.y) > 2;
    // After anything that could have been a drag, the drag pasteboard's count is read again.
    if ((was_down && moved) || (baseline_ < 0 && !want_baseline_ && !reading_)) request_baseline_locked();
    else if (want_baseline_) run_worker_locked();   // was waiting for the button to come up
    return false;
}

void DragOutController::on_pointer_left(uint64_t window_id) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!press_.down || press_.window != window_id || press_.asked || stopping_) return;
    press_.asked = true;
    if (press_.baseline < 0) {
        log("drag-out: pasteboard baseline not known yet, not asking");
        return;
    }
    job_pending_ = true;
    job_gen_ = press_.gen;
    job_window_ = window_id;
    job_baseline_ = press_.baseline;
    run_worker_locked();
}

bool DragOutController::still_down(uint64_t gen) const {
    std::lock_guard<std::mutex> lk(mu_);
    return gen_ == gen && press_.down && !stopping_;
}

void DragOutController::drag_job(uint64_t gen, uint64_t window, int64_t baseline) {
    if (!still_down(gen) || !hooks_.quick) return;
    std::string out;
    if (hooks_.quick(drag_pasteboard_command(), &out, 5000) != 0) { log("drag-out: pasteboard query failed"); return; }
    const DragReply reply = parse_drag_reply(out);
    if (!reply.complete) { log("drag-out: no usable pasteboard reply"); return; }
    if (reply.change_count == baseline) return;   // no drag started with this press: not ours to take
    if (reply.items.empty() || !still_down(gen)) return;
    const DragPlan plan = plan_drag_out(reply, hooks_.shared_path, limits_);
    for (const auto& s : plan.skipped) log("drag-out: skipped (" + s + ")");
    if (plan.files.empty()) return;

    std::vector<std::wstring> paths;
    std::vector<const DragFile*> copies;
    for (const auto& f : plan.files) {
        if (f.direct) paths.push_back(f.windows_path);
        else copies.push_back(&f);
    }
    std::string staging;
    if (!copies.empty() && hooks_.fetch_command) {
        clean_drag_out_staging(root_, std::chrono::hours(24));
        staging = new_drag_out_staging(root_);
    }
    if (!staging.empty()) {
        // Each guest file gets a link with a name chosen here, so no guest path is ever part of
        // the command that fetches it.
        const std::string rel = "Library/Caches/Orchard/dragout/" + random_hex16();
        std::string cmd = "d=\"$HOME/" + rel + "\"; mkdir -p \"$d\"";
        for (size_t i = 0; i < copies.size(); ++i)
            cmd += " && ln -s " + sh_single_quote(copies[i]->guest_path) + " \"$d/" + std::to_string(i) + "\"";
        cmd += " && echo ORCHARD_LINKED";
        std::string linked;
        const bool ok = !stopping() && hooks_.quick(cmd, &linked, 10000) == 0 && linked.find("ORCHARD_LINKED") != std::string::npos;
        const int64_t deadline = steady_ms() + limits_.max_copy_ms;
        uint64_t budget = limits_.max_copy_bytes;
        bool abort = false;
        for (size_t i = 0; ok && !abort && i < copies.size(); ++i) {
            if (!still_down(gen) || steady_ms() > deadline) break;
            const fs::path part = fs::path(staging) / (std::to_string(i) + ".part");
            // The budget and the deadline hold during the transfer too: a guest that claims a
            // small size and sends more (or never stops) is cut off there.
            const CopyResult r = run_capped_copy(hooks_.fetch_command(rel + "/" + std::to_string(i)), part.wstring(), budget,
                                                 deadline, [this, gen] { return !still_down(gen); });
            std::error_code ec;
            if (r == CopyResult::Cancelled || r == CopyResult::TimedOut) { abort = true; log("drag-out: copy stopped"); break; }
            if (r == CopyResult::TooBig) { log("drag-out: file from macOS over the size limit"); continue; }
            if (r != CopyResult::Ok) { log("drag-out: copy from macOS failed"); continue; }
            const uint64_t got = fs::file_size(part, ec);
            if (ec || got > budget) { fs::remove(part, ec); continue; }
            budget -= got;
            const fs::path final_path = fs::path(staging) / copies[i]->name;
            fs::rename(part, final_path, ec);
            if (ec) { fs::remove(part, ec); continue; }
            // Mark of the Web, as a download gets: SmartScreen and Office Protected View still
            // apply to what came from macOS. Without it (not NTFS) the file isn't offered.
            if (!mark_from_internet(final_path.wstring())) { fs::remove(final_path, ec); log("drag-out: no Zone.Identifier, file dropped"); continue; }
            paths.push_back(final_path.wstring());
        }
        if (!stopping()) hooks_.quick("rm -rf \"$HOME/" + rel + "\"", nullptr, 5000);
    }
    if (!still_down(gen)) {
        std::error_code ec;
        if (!staging.empty()) fs::remove_all(staging, ec);
        return;
    }
    if (paths.empty() || !hooks_.host_drag) return;
    const size_t n = paths.size();
    auto start = [this, gen]() {
        int x = 0, y = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (gen_ != gen || !press_.down || stopping_) return false;
            committed_ = true;
            x = press_.x;
            y = press_.y;
        }
        if (hooks_.cancel_guest_drag) hooks_.cancel_guest_drag(x, y);
        return true;
    };
    auto done = [this, gen, n](bool started, bool dropped) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (started) {
                committed_ = false;
                // OLE took the button release: the press is over.
                if (gen_ == gen) press_.down = false;
                request_baseline_locked();
            }
        }
        log(std::string("drag-out: ") + (!started ? "not started (button up or pointer back on Orchard)" : dropped ? "dropped " : "cancelled ") +
            (started ? std::to_string(n) + " file(s)" : ""));
    };
    if (!hooks_.host_drag(window, std::move(paths), std::move(start), std::move(done))) log("drag-out: Windows drag not queued");
}

} // namespace orchard::runtime
