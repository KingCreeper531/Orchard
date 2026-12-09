#include "orchard/windows_handoff.hpp"
#include "orchard/drag_out.hpp"              // mark_from_internet
#include "orchard/notification_bridge.hpp"   // decode_base64_strict
#include "orchard/window_streamer.hpp"

#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>

#include <cwctype>
#include <filesystem>
#include <fstream>

namespace orchard::runtime {

namespace {

const char* const kHandoffJxa = R"JXA(
var orchardHandoff = (function () {
  var B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  function b64(a) {
    var s = "", i = 0, n;
    for (; i + 2 < a.length; i += 3) {
      n = (a[i] << 16) | (a[i + 1] << 8) | a[i + 2];
      s += B64[n >> 18 & 63] + B64[n >> 12 & 63] + B64[n >> 6 & 63] + B64[n & 63];
    }
    if (a.length - i == 1) { n = a[i] << 16; s += B64[n >> 18 & 63] + B64[n >> 12 & 63] + "=="; }
    else if (a.length - i == 2) { n = (a[i] << 16) | (a[i + 1] << 8); s += B64[n >> 18 & 63] + B64[n >> 12 & 63] + B64[n >> 6 & 63] + "="; }
    return s;
  }
  // UTF-8 of at most 200 code points and 600 bytes; lone surrogates become U+FFFD.
  function utf8(s) {
    var a = [], chars = 0;
    for (var i = 0; i < s.length && chars < 200; i++, chars++) {
      var c = s.charCodeAt(i);
      if (c >= 0xD800 && c <= 0xDBFF && i + 1 < s.length && s.charCodeAt(i + 1) >= 0xDC00 && s.charCodeAt(i + 1) <= 0xDFFF) {
        c = 0x10000 + ((c - 0xD800) << 10) + (s.charCodeAt(i + 1) - 0xDC00); i++;
      } else if (c >= 0xD800 && c <= 0xDFFF) c = 0xFFFD;
      var e = c < 0x80 ? [c] : c < 0x800 ? [0xC0 | c >> 6, 0x80 | c & 63] :
              c < 0x10000 ? [0xE0 | c >> 12, 0x80 | c >> 6 & 63, 0x80 | c & 63] :
              [0xF0 | c >> 18, 0x80 | c >> 12 & 63, 0x80 | c >> 6 & 63, 0x80 | c & 63];
      if (a.length + e.length > 600) break;
      for (var k = 0; k < e.length; k++) a.push(e[k]);
    }
    return a;
  }
  var fm = $.NSFileManager.defaultManager;
  var dir = ObjC.unwrap($.NSHomeDirectory()) + "/Library/Caches/Orchard/handoff";
  var sent = {};
  // About once a second: each request (<id>.name beside <id>.bin) once per reporter session.
  return function (tick) {
    if (tick % 20) return;
    var items = fm.contentsOfDirectoryAtPathError(dir, null);
    if (!items || items.isNil()) return;
    items = ObjC.deepUnwrap(items) || [];
    for (var i = 0; i < items.length; i++) {
      var m = /^([0-9a-f]{8,64})\.name$/.exec(items[i]);
      if (!m || sent[m[1]]) continue;
      var id = m[1];
      var attrs = fm.attributesOfItemAtPathError(dir + "/" + id + ".bin", null);
      if (!attrs || attrs.isNil()) continue;
      var size = ObjC.unwrap(attrs.objectForKey("NSFileSize"));
      var name = $.NSString.stringWithContentsOfFileEncodingError(dir + "/" + items[i], 4, null);
      if (!name || name.isNil()) continue;
      name = ObjC.unwrap(name).replace(/[\r\n]+$/, "");
      sent[id] = 1;
      out("WINX " + id + " " + Math.floor(size) + " " + b64(utf8(name)));
    }
  };
})();
orchardTick.push(orchardHandoff);
)JXA";

bool utf8_to_wide(const std::string& in, std::wstring& out) {
    out.clear();
    if (in.empty()) return true;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, in.data(), static_cast<int>(in.size()), nullptr, 0);
    if (n <= 0) return false;
    out.resize(static_cast<size_t>(n));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, in.data(), static_cast<int>(in.size()), out.data(), n) == n;
}

std::string wide_to_utf8(const std::wstring& in) {
    if (in.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, in.data(), static_cast<int>(in.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, in.data(), static_cast<int>(in.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

} // namespace

bool handoff_name_ok(const std::wstring& name) {
    if (name.empty() || name.size() > 200) return false;
    for (wchar_t c : name) {
        if (c < 0x20 || c == 0x7f) return false;
        if (wcschr(L"<>:\"/\\|?*", c)) return false;
        if (c >= 0xD800 && c <= 0xDFFF) return false;   // only whole characters (MultiByteToWideChar pairs them)
    }
    if (name.back() == L' ' || name.back() == L'.' || name.front() == L' ') return false;
    const std::wstring l = lower(name);
    const size_t dot = l.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0) return false;
    const std::wstring ext = l.substr(dot + 1), stem = l.substr(0, l.find(L'.'));
    if (ext != L"exe" && ext != L"msi") return false;
    static const wchar_t* const reserved[] = {L"con", L"prn", L"aux", L"nul", L"com1", L"com2", L"com3", L"com4", L"com5",
                                              L"com6", L"com7", L"com8", L"com9", L"lpt1", L"lpt2", L"lpt3", L"lpt4",
                                              L"lpt5", L"lpt6", L"lpt7", L"lpt8", L"lpt9", L"conin$", L"conout$"};
    for (const wchar_t* r : reserved)
        if (stem == r) return false;
    return true;
}

bool parse_handoff_line(const std::string& payload, HandoffRequest& out) {
    if (payload.size() > kHandoffLineMax) return false;
    const size_t a = payload.find(' ');
    if (a == std::string::npos) return false;
    const size_t b = payload.find(' ', a + 1);
    if (b == std::string::npos || payload.find(' ', b + 1) != std::string::npos) return false;
    const std::string id = payload.substr(0, a), size = payload.substr(a + 1, b - a - 1), name64 = payload.substr(b + 1);
    if (id.size() < 8 || id.size() > 64) return false;
    for (char c : id)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    if (size.empty() || size.size() > 12 || (size.size() > 1 && size[0] == '0')) return false;
    uint64_t n = 0;
    for (char c : size) {
        if (c < '0' || c > '9') return false;
        n = n * 10 + static_cast<uint64_t>(c - '0');
    }
    if (n == 0 || n > kHandoffMaxSize) return false;
    std::string name8;
    if (!decode_base64_strict(name64, name8, 600)) return false;
    std::wstring name;
    if (!utf8_to_wide(name8, name) || !handoff_name_ok(name)) return false;
    out.id = id;
    out.size = n;
    out.name = std::move(name);
    return true;
}

std::wstring handoff_size_text(uint64_t size) {
    wchar_t buf[64];
    if (size < 1024 * 1024) swprintf(buf, 64, L"%llu KB", (unsigned long long)((size + 1023) / 1024));
    else if (size < 1024ull * 1024 * 1024) swprintf(buf, 64, L"%.1f MB", size / 1048576.0);
    else swprintf(buf, 64, L"%.2f GB", size / 1073741824.0);
    return buf;
}

std::wstring handoff_question(const HandoffRequest& r) {
    return L"A Windows program was sent from macOS with \u201COpen on Windows\u201D:\n\n    " + r.name + L"   (" +
           handoff_size_text(r.size) +
           L")\n\nRun it on Windows? It runs as an ordinary Windows program, with access to your PC and your files. "
           L"Run it only if you trust where it came from.";
}

const std::string& handoff_reporter_jxa() {
    static const std::string script = kHandoffJxa;
    return script;
}

WindowsHandoff::WindowsHandoff(std::wstring dir, Hooks hooks) : dir_(std::move(dir)), hooks_(std::move(hooks)) {}

WindowsHandoff::~WindowsHandoff() { stop(); }

std::wstring WindowsHandoff::default_dir() {
    PWSTR p = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)) && p) dir = std::wstring(p) + L"\\Orchard\\From macOS";
    CoTaskMemFree(p);
    return dir;
}

bool WindowsHandoff::attach(WindowStreamer& streamer) {
    if (worker_.joinable() || dir_.empty()) return false;
    if (!streamer.add_guest_line_handler("WINX", kHandoffLineMax, [s = state_](const std::string& p) { enqueue(*s, p); })) {
        log("Open on Windows: could not register the WINX reporter tag");
        return false;
    }
    streamer.add_reporter_extension(handoff_reporter_jxa());
    start();
    return true;
}

void WindowsHandoff::start() {
    if (!worker_.joinable()) worker_ = std::thread([this] { run(); });
}

void WindowsHandoff::enqueue(State& s, const std::string& payload) {
    HandoffRequest r;
    const bool valid = parse_handoff_line(payload, r);
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (s.stopping) return;
        if (!valid) ++s.invalid;
        else if (!s.seen.count(r.id) && s.queue.size() < kHandoffMaxPending) {
            s.seen.insert(r.id);
            s.queue.push_back(std::move(r));
        }
    }
    s.cv.notify_all();
}

void WindowsHandoff::on_line(const std::string& payload) { enqueue(*state_, payload); }

void WindowsHandoff::drain() {
    State& s = *state_;
    std::unique_lock<std::mutex> lk(s.mu);
    s.cv.wait(lk, [&] { return s.stopping || (s.queue.empty() && !s.busy && !s.invalid); });
}

void WindowsHandoff::stop() {
    State& s = *state_;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        s.stopping = true;
        s.queue.clear();
    }
    s.cv.notify_all();
    if (worker_.joinable()) worker_.join();
}

void WindowsHandoff::run() {
    State& s = *state_;
    std::unique_lock<std::mutex> lk(s.mu);
    for (;;) {
        s.cv.wait(lk, [&] { return s.stopping || !s.queue.empty() || s.invalid; });
        if (s.stopping) return;
        if (s.invalid) {
            const unsigned n = s.invalid;
            s.invalid = 0;
            lk.unlock();
            log("Open on Windows: ignored " + std::to_string(n) + " request line(s) from macOS that weren't valid");
            lk.lock();
            s.cv.notify_all();
            continue;
        }
        HandoffRequest r = std::move(s.queue.front());
        s.queue.pop_front();
        s.busy = true;
        lk.unlock();
        try { handle(r); } catch (...) { log("Open on Windows: handling a request failed"); }
        lk.lock();
        s.busy = false;
        s.cv.notify_all();
    }
}

void WindowsHandoff::handle(const HandoffRequest& r) {
    const std::string what = wide_to_utf8(r.name) + " (" + r.id + ")";
    auto forget = [&] { if (hooks_.forget) hooks_.forget(r.id); };
    if (!hooks_.ask || !hooks_.ask(r)) {
        log("Open on Windows: declined " + what);
        forget();
        return;
    }
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path folder = fs::path(dir_) / r.id;
    fs::create_directories(folder, ec);
    const fs::path part = folder / (r.id + ".download"), final_path = folder / r.name;
    fs::remove(part, ec);
    if (!hooks_.fetch || !hooks_.fetch(r.id, part.wstring()) || fs::file_size(part, ec) != r.size || ec) {
        log("Open on Windows: couldn't copy " + what + " from macOS");
        fs::remove(part, ec);
        forget();
        return;
    }
    fs::remove(final_path, ec);
    fs::rename(part, final_path, ec);
    if (ec) {
        log("Open on Windows: couldn't name " + what);
        fs::remove(part, ec);
        forget();
        return;
    }
    // Like a file dragged out of macOS: without the mark it isn't run (Windows wouldn't warn about it).
    if (!mark_from_internet(final_path.wstring())) {
        log("Open on Windows: couldn't mark " + what + " as downloaded; not running it");
        fs::remove(final_path, ec);
        forget();
        return;
    }
    forget();
    const bool ok = hooks_.launch && hooks_.launch(final_path.wstring());
    log(std::string("Open on Windows: ") + (ok ? "started " : "couldn't start ") + what);
}

} // namespace orchard::runtime
