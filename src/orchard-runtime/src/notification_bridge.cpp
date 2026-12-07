#include "orchard/notification_bridge.hpp"
#include "orchard/window_streamer.hpp"

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <fstream>

namespace orchard::runtime {

namespace {

// Runs inside the window reporter (guest_channel.hpp), so it must never block it: sqlite3 runs
// as its own process with its output in a file, and is collected on a later tick (killed after
// 5 s). Polls about once a second, and only when the database or its WAL changed (or every
// 15 s); 30 s after a failure. The first query only notes the newest record: what macOS showed
// before is never replayed. Records over 64 KB are skipped.
const char* const kNotificationJxa = R"JXA(
var orchardNtf = (function () {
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
  function hexBytes(h) {
    if (h.length % 2 || /[^0-9A-Fa-f]/.test(h)) return null;
    var a = [];
    for (var i = 0; i < h.length; i += 2) a.push(parseInt(h.substr(i, 2), 16));
    return a;
  }
  // UTF-8 of at most maxChars code points and maxBytes bytes; lone surrogates become U+FFFD.
  function utf8(s, maxChars, maxBytes) {
    var a = [], chars = 0;
    for (var i = 0; i < s.length && chars < maxChars; i++, chars++) {
      var c = s.charCodeAt(i);
      if (c >= 0xD800 && c <= 0xDBFF && i + 1 < s.length && s.charCodeAt(i + 1) >= 0xDC00 && s.charCodeAt(i + 1) <= 0xDFFF) {
        c = 0x10000 + ((c - 0xD800) << 10) + (s.charCodeAt(i + 1) - 0xDC00); i++;
      } else if (c >= 0xD800 && c <= 0xDFFF) c = 0xFFFD;
      var e = c < 0x80 ? [c] : c < 0x800 ? [0xC0 | c >> 6, 0x80 | c & 63] :
              c < 0x10000 ? [0xE0 | c >> 12, 0x80 | c >> 6 & 63, 0x80 | c & 63] :
              [0xF0 | c >> 18, 0x80 | c >> 12 & 63, 0x80 | c >> 6 & 63, 0x80 | c & 63];
      if (a.length + e.length > maxBytes) break;
      for (var k = 0; k < e.length; k++) a.push(e[k]);
    }
    return a;
  }
  function field(v, maxChars, maxBytes) {
    var a = (typeof v == "string") ? utf8(v, maxChars, maxBytes) : [];
    return a.length ? b64(a) : "-";
  }
  // A decoded record: {app, req: {titl, subt, body}} (the texts also accepted at the top level).
  // Worst case 340 + 720 + 360 + 2320 base64 characters: the line stays under 4 KB.
  function line(rec, p) {
    if (!p || typeof p != "object") return null;
    var r = (p.req && typeof p.req == "object") ? p.req : p;
    if (typeof r.titl != "string" && typeof r.subt != "string" && typeof r.body != "string") return null;
    return "NTF N " + rec + " " + field(p.app, 255, 255) + " " + field(r.titl, 256, 540) + " " +
           field(r.subt, 256, 270) + " " + field(r.body, 1024, 1740);
  }
  var home = null, fm = null, db = "", tmp = "";
  var last = -1, task = null, began = 0, seen = "", checked = 0, retry = 0, state = "";
  function report(s) { if (s != state) { state = s; out("NTF S " + s); } }
  function stamp() {
    var k = "";
    [db, db + "-wal"].forEach(function (f) {
      var a = fm.attributesOfItemAtPathError(f, null);
      k += (a && !a.isNil()) ? a.fileSize + ":" + a.fileModificationDate.timeIntervalSince1970 + ";" : "-;";
    });
    return k;
  }
  function decode(rec, hex) {
    try {
      var bytes = hexBytes(hex);
      if (!bytes) return null;
      var d = $.NSData.alloc.initWithBase64EncodedStringOptions($(b64(bytes)), 0);
      if (!d || d.isNil()) return null;
      var p = $.NSPropertyListSerialization.propertyListWithDataOptionsFormatError(d, 0, null, null);
      if (!p || p.isNil()) return null;
      return line(rec, ObjC.deepUnwrap(p));
    } catch (e) { return null; }
  }
  function start(now) {
    var sql = last < 0 ? "SELECT ifnull(max(rec_id), 0) FROM record;"
      : "SELECT rec_id, CASE WHEN length(data) <= 65536 THEN hex(data) ELSE '' END FROM record WHERE rec_id > " +
        last + " ORDER BY rec_id LIMIT 8;";
    fm.createDirectoryAtPathWithIntermediateDirectoriesAttributesError(home + "/Library/Caches/Orchard", true, $(), null);
    if (!fm.createFileAtPathContentsAttributes(tmp, $.NSData.data, $())) { report("tmpfile"); retry = now + 30000; return; }
    var h = $.NSFileHandle.fileHandleForWritingAtPath(tmp);
    if (!h || h.isNil()) { report("tmpfile"); retry = now + 30000; return; }
    var t = $.NSTask.alloc.init;
    t.launchPath = "/usr/bin/sqlite3";
    t.arguments = $(["-readonly", "-batch", "-cmd", ".timeout 500", db, sql]);
    t.standardOutput = h;
    t.standardError = h;
    try { t.launch; } catch (e) { h.closeFile; report("nosqlite"); retry = now + 30000; return; }
    h.closeFile;
    task = t; began = now;
  }
  function finish(now) {
    var t = task; task = null;
    var status = t.terminationStatus;
    var a = fm.attributesOfItemAtPathError(tmp, null);
    var size = (a && !a.isNil()) ? a.fileSize : 0;
    var text = "";
    if (size > 0 && size <= 2000000)
      text = ObjC.unwrap($.NSString.stringWithContentsOfFileEncodingError(tmp, $.NSUTF8StringEncoding, null)) || "";
    fm.removeItemAtPathError(tmp, null);
    if (status != 0 || size > 2000000) {
      report(/authorization denied|not permitted/i.test(text) ? "denied" :
             /no such (table|column)/i.test(text) ? "schema" :
             /unable to open|not a database|disk i\/o/i.test(text) ? "unreadable" : "failed");
      retry = now + 30000; seen = "";
      return;
    }
    var rows = text.split("\n"), got = 0;
    if (last < 0) {
      if (!/^\d+$/.test(rows[0])) { report("schema"); retry = now + 30000; seen = ""; return; }
      last = parseInt(rows[0], 10);
      report("ok");
      return;
    }
    report("ok");
    for (var i = 0; i < rows.length; i++) {
      var m = /^(\d+)\|([0-9A-Fa-f]*)$/.exec(rows[i]);
      if (!m) continue;
      var rec = parseInt(m[1], 10);
      if (!(rec > last)) continue;
      last = rec; got++;
      if (m[2]) { var l = decode(rec, m[2]); if (l) out(l); }
    }
    if (got >= 8) seen = "";   // a full page: ask again on the next poll
  }
  function tick(n) {
    if (n % 20) return;
    var now = Date.now();
    if (!fm) {
      fm = $.NSFileManager.defaultManager;
      home = ObjC.unwrap($.NSHomeDirectory());
      db = home + "/Library/Group Containers/group.com.apple.usernoted/db2/db";
      tmp = home + "/Library/Caches/Orchard/notifications.out";
    }
    if (task) {
      if (!task.isRunning) finish(now);
      else if (now - began > 5000) { task.terminate; task = null; report("timeout"); retry = now + 30000; seen = ""; }
      return;
    }
    if (now < retry) return;
    var k = stamp();
    if (k == seen && now - checked < 15000) return;
    seen = k; checked = now;
    start(now);
  }
  return { tick: tick, line: line, utf8: utf8, b64: b64, hexBytes: hexBytes };
})();
orchardTick.push(orchardNtf.tick);
)JXA";

int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::wstring utf8_to_wide_lossy(const std::string& s) {
    if (s.empty()) return {};
    // Without MB_ERR_INVALID_CHARS invalid sequences (also encoded surrogates) become U+FFFD.
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

bool dropped_char(char32_t c) {
    if (c < 0x20 || (c >= 0x7F && c <= 0x9F)) return true;            // C0 (handled before), DEL, C1
    if (c == 0x061C || c == 0x200E || c == 0x200F) return true;       // direction marks
    if ((c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069)) return true;   // embeddings, overrides, isolates
    if (c == 0xFEFF || c == 0xFFFE || c == 0xFFFF) return true;
    if (c >= 0xD800 && c <= 0xDFFF) return true;                      // unpaired surrogate (not XML)
    return false;
}

void append_code_point(std::wstring& out, char32_t c) {
    if (c >= 0x10000) {
        c -= 0x10000;
        out.push_back(static_cast<wchar_t>(0xD800 + (c >> 10)));
        out.push_back(static_cast<wchar_t>(0xDC00 + (c & 0x3FF)));
    } else {
        out.push_back(static_cast<wchar_t>(c));
    }
}

} // namespace

bool decode_base64_strict(const std::string& in, std::string& out, size_t max_out) {
    out.clear();
    if (in.size() % 4) return false;
    if (in.size() / 4 * 3 > max_out + 2) return false;
    auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    for (size_t i = 0; i < in.size(); i += 4) {
        const bool final_group = i + 4 == in.size();
        int v[4];
        int pad = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = in[i + k];
            if (c == '=' && final_group && k >= 2) { v[k] = 0; ++pad; continue; }
            if (pad) return false;                      // data after padding
            v[k] = value(c);
            if (v[k] < 0) return false;
        }
        const uint32_t n = (uint32_t(v[0]) << 18) | (uint32_t(v[1]) << 12) | (uint32_t(v[2]) << 6) | uint32_t(v[3]);
        out.push_back(static_cast<char>((n >> 16) & 0xFF));
        if (pad < 2) out.push_back(static_cast<char>((n >> 8) & 0xFF));
        if (pad < 1) out.push_back(static_cast<char>(n & 0xFF));
    }
    return out.size() <= max_out;
}

std::wstring truncate_notification_text(const std::wstring& text, size_t max_units) {
    if (text.size() <= max_units) return text;
    if (max_units == 0) return {};
    size_t cut = max_units - 1;                         // room for the ellipsis
    if (cut > 0 && text[cut - 1] >= 0xD800 && text[cut - 1] <= 0xDBFF) --cut;   // don't split a pair
    std::wstring out = text.substr(0, cut);
    while (!out.empty() && (out.back() == L' ' || out.back() == L'\n')) out.pop_back();
    out.push_back(L'\x2026');
    return out;
}

std::wstring sanitize_notification_text(const std::string& utf8, size_t max_chars, bool multiline) {
    const std::wstring in = utf8_to_wide_lossy(utf8);
    std::wstring out;
    size_t chars = 0;
    bool truncated = false;
    int newlines = 0;
    for (size_t i = 0; i < in.size(); ++i) {
        char32_t c = in[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < in.size() && in[i + 1] >= 0xDC00 && in[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (in[i + 1] - 0xDC00);
            ++i;
        }
        if (c == U'\r') {
            if (i + 1 < in.size() && in[i + 1] == L'\n') continue;      // CRLF: the LF counts
            c = U'\n';
        }
        if (c == U'\n' && !multiline) c = U' ';
        if (c == U'\t' || c == 0x2028 || c == 0x2029) c = multiline && c != U'\t' ? U'\n' : U' ';
        if (c != U'\n' && c != U' ' && dropped_char(c)) continue;
        if (c == U'\n') {
            while (!out.empty() && out.back() == L' ') { out.pop_back(); --chars; }
            if (out.empty() || ++newlines > 2) continue;
        } else if (c == U' ') {
            if (out.empty() || out.back() == L' ' || out.back() == L'\n') continue;
        } else {
            newlines = 0;
        }
        if (chars == max_chars) {
            if (c == U' ' || c == U'\n') continue;          // maybe only trailing space is left
            truncated = true;
            break;
        }
        append_code_point(out, c);
        ++chars;
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'\n')) { out.pop_back(); --chars; }
    if (truncated && max_chars > 0) {
        // Replace the last code point with "…".
        if (out.size() >= 2 && out[out.size() - 1] >= 0xDC00 && out[out.size() - 1] <= 0xDFFF) out.pop_back();
        if (!out.empty()) out.pop_back();
        while (!out.empty() && (out.back() == L' ' || out.back() == L'\n')) out.pop_back();
        out.push_back(L'\x2026');
    }
    return out;
}

bool valid_bundle_id(const std::string& id) {
    if (id.empty() || id.size() > 255) return false;
    const auto alnum = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    if (!alnum(id[0])) return false;
    for (char c : id)
        if (!alnum(c) && c != '.' && c != '-' && c != '_') return false;
    return true;
}

std::wstring notification_aumid(const std::string& bundle) {
    return L"WSM.App." + utf8_to_wide_lossy(bundle);
}

std::optional<NotificationLine> parse_notification_line(const std::string& payload) {
    if (payload.size() > kNotificationLineMax) return std::nullopt;
    std::vector<std::string> parts;
    size_t start = 0;
    for (;;) {
        const size_t sp = payload.find(' ', start);
        parts.push_back(payload.substr(start, sp == std::string::npos ? std::string::npos : sp - start));
        if (sp == std::string::npos || parts.size() > 6) break;
        start = sp + 1;
    }
    NotificationLine line;
    if (parts.size() == 2 && parts[0] == "S") {
        const std::string& s = parts[1];
        if (s.empty() || s.size() > 16) return std::nullopt;
        for (char c : s) if (c < 'a' || c > 'z') return std::nullopt;
        line.kind = NotificationLine::Kind::State;
        line.state = s;
        return line;
    }
    if (parts.size() != 6 || parts[0] != "N") return std::nullopt;
    const std::string& rec = parts[1];
    if (rec.empty() || rec.size() > 19) return std::nullopt;
    for (char c : rec) if (c < '0' || c > '9') return std::nullopt;
    std::string f[4];
    const size_t max_bytes[4] = {255, kNotificationTitleMax * 4, kNotificationTitleMax * 4, kNotificationBodyMax * 4};
    for (int i = 0; i < 4; ++i) {
        const std::string& enc = parts[2 + i];
        if (enc == "-") continue;
        if (enc.empty() || !decode_base64_strict(enc, f[i], max_bytes[i])) return std::nullopt;
    }
    GuestNotification& n = line.notification;
    line.kind = NotificationLine::Kind::Notification;
    n.rec_id = std::stoull(rec);
    if (valid_bundle_id(f[0])) n.bundle = f[0];
    n.title = sanitize_notification_text(f[1], kNotificationTitleMax, false);
    n.subtitle = sanitize_notification_text(f[2], kNotificationTitleMax, false);
    n.body = sanitize_notification_text(f[3], kNotificationBodyMax, true);
    if (n.title.empty() && n.subtitle.empty() && n.body.empty()) return std::nullopt;
    return line;
}

bool NotificationRateLimiter::slot_free(int64_t now_ms) {
    while (!shown_.empty() && now_ms - shown_.front() >= window_ms_) shown_.pop_front();
    return static_cast<int>(shown_.size()) < burst_;
}

bool NotificationRateLimiter::admit(int64_t now_ms) {
    if (suppressed_ == 0 && slot_free(now_ms)) {
        shown_.push_back(now_ms);
        return true;
    }
    ++suppressed_;
    return false;
}

int NotificationRateLimiter::take_summary(int64_t now_ms) {
    if (suppressed_ == 0 || !slot_free(now_ms)) return 0;
    shown_.push_back(now_ms);
    const int n = suppressed_;
    suppressed_ = 0;
    return n;
}

const std::string& notification_reporter_jxa() {
    static const std::string script = kNotificationJxa;
    return script;
}

bool NotificationBridge::enabled(const std::string& orchard_root) {
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::path(orchard_root) / "runtime" / "config" / "experimental-notifications", ec);
}

bool NotificationBridge::attach(WindowStreamer& streamer, AppName app_name, Activate activate) {
    if (!enabled(inbox_->root) || worker_.joinable()) return false;
    if (!streamer.add_guest_line_handler("NTF", kNotificationLineMax,
                                         [inbox = inbox_](const std::string& p) { inbox->on_line(p); })) {
        inbox_->log("Mac notifications: could not register the NTF reporter tag");
        return false;
    }
    streamer.add_reporter_extension(notification_reporter_jxa());
    app_name_ = std::move(app_name);
    click_ = std::make_shared<ClickTarget>();
    activator_ = std::thread([this, a = std::move(activate)]() mutable { activate_loop(std::move(a)); });
    worker_ = std::thread([this] { run(); });
    inbox_->log("Mac notifications (experimental) are on: runtime\\config\\experimental-notifications exists");
    return true;
}

void NotificationBridge::set_balloon(Balloon balloon) {
    std::lock_guard<std::mutex> lk(balloon_mu_);
    balloon_ = std::move(balloon);
}

void NotificationBridge::stop() {
    {
        std::lock_guard<std::mutex> lk(inbox_->mu);
        inbox_->stopping = true;   // lines arriving from now on are dropped
        inbox_->queue.clear();
    }
    inbox_->cv.notify_all();
    if (worker_.joinable()) worker_.join();
    set_balloon({});
    if (click_) {
        {
            std::lock_guard<std::mutex> lk(click_->mu);
            click_->stopping = true;   // clicks from now on are ignored
            click_->pending.clear();
        }
        click_->cv.notify_all();
    }
    // An activation in progress (launch_app: bounded by its own timeout) finishes first.
    if (activator_.joinable()) activator_.join();
    forget_app_toasts();
}

void NotificationBridge::ClickTarget::click(const std::string& bundle) {
    {
        std::lock_guard<std::mutex> lk(mu);
        if (stopping) return;
        pending = bundle;
    }
    cv.notify_all();
}

void NotificationBridge::activate_loop(Activate activate) {
    ClickTarget& t = *click_;
    std::unique_lock<std::mutex> lk(t.mu);
    for (;;) {
        t.cv.wait(lk, [&] { return t.stopping || !t.pending.empty(); });
        if (t.stopping) return;
        const std::string bundle = std::move(t.pending);
        t.pending.clear();
        lk.unlock();
        try { if (activate) activate(bundle); } catch (...) {}
        lk.lock();
    }
}

void NotificationBridge::Inbox::log(const std::string& line) {
    std::lock_guard<std::mutex> lk(log_mu);
    std::ofstream(root + "\\logs\\notifications.log", std::ios::app) << line << "\n";
}

void NotificationBridge::Inbox::on_line(const std::string& payload) {
    auto parsed = parse_notification_line(payload);
    if (!parsed) return;
    if (parsed->kind == NotificationLine::Kind::State) {
        {
            std::lock_guard<std::mutex> lk(mu);
            if (stopping || state == parsed->state) return;
            state = parsed->state;
        }
        const std::string& s = parsed->state;
        if (s == "ok") log("Mac notifications: reading macOS's notification database");
        else if (s == "denied")
            log("Mac notifications: macOS denied access to its notification database (give Remote Login / sshd "
                "Full Disk Access in macOS's Privacy & Security settings); retrying every 30 s");
        else if (s == "schema")
            log("Mac notifications: macOS's notification database is not laid out as expected; retrying every 30 s");
        else
            // macOS's privacy protection can also look like a missing or unopenable file.
            log("Mac notifications: cannot read macOS's notification database (" + s + "); if it exists, Remote "
                "Login / sshd probably needs Full Disk Access in macOS's Privacy & Security settings; retrying every 30 s");
        return;
    }
    {
        std::lock_guard<std::mutex> lk(mu);
        if (stopping) return;
        if (queue.size() >= 32) ++overflow;
        else queue.push_back(std::move(parsed->notification));
    }
    cv.notify_all();
}

void NotificationBridge::run() {
    toast_thread_init();
    Inbox& in = *inbox_;
    std::unique_lock<std::mutex> lk(in.mu);
    for (;;) {
        in.cv.wait_for(lk, std::chrono::milliseconds(500), [&] { return in.stopping || !in.queue.empty() || in.overflow; });
        if (in.stopping) return;
        std::deque<GuestNotification> batch;
        batch.swap(in.queue);
        const int overflow = in.overflow;
        in.overflow = 0;
        lk.unlock();
        const int64_t now = steady_ms();
        for (const auto& n : batch)
            if (limiter_.admit(now)) present(n);
        limiter_.add_suppressed(overflow);
        if (const int more = limiter_.take_summary(now)) present_summary(more);
        lk.lock();
    }
}

bool NotificationBridge::app_toast_ready(const std::string& bundle) {
    const int64_t now = steady_ms();
    auto it = registered_.find(bundle);
    if (it != registered_.end() && now - it->second.second < 60000) return it->second.first;
    if (registered_.size() > 256) registered_.clear();
    const bool ok = toast_app_registered(notification_aumid(bundle));
    registered_[bundle] = {ok, now};
    return ok;
}

bool NotificationBridge::balloon(const std::wstring& title, const std::wstring& text) {
    std::lock_guard<std::mutex> lk(balloon_mu_);
    if (!balloon_) return false;
    try {
        // NOTIFYICONDATA's szInfoTitle and szInfo hold 63 and 255 characters.
        return balloon_(truncate_notification_text(title, 63), truncate_notification_text(text, 255));
    } catch (...) {
        return false;
    }
}

void NotificationBridge::present(const GuestNotification& n) {
    std::string name;
    if (!n.bundle.empty() && app_name_) {
        try { name = app_name_(n.bundle); } catch (...) { name.clear(); }
    }
    // A registered Mac app with its Start menu shortcut: a toast from that app.
    if (!name.empty() && app_toast_ready(n.bundle)) {
        // Holds only the shared target: safe even if Windows reports a click after stop().
        auto on_click = [target = click_, bundle = n.bundle] { target->click(bundle); };
        if (show_app_toast(notification_aumid(n.bundle), n.title, n.subtitle, n.body, on_click)) return;
        if (!logged_toast_failed_) {
            logged_toast_failed_ = true;
            inbox_->log("Mac notifications: Windows refused a toast for " + n.bundle + "; showing it from Orchard's tray icon");
        }
    }
    // Anything else: from Orchard, saying which Mac app it came from when that's known.
    std::wstring title = n.title.empty() ? n.subtitle : n.title;
    std::wstring text = n.title.empty() || n.subtitle.empty() ? n.body
                      : (n.body.empty() ? n.subtitle : n.subtitle + L"\n" + n.body);
    if (title.empty()) { title = text; text.clear(); }
    if (!name.empty()) title = utf8_to_wide_lossy(name) + L": " + title;
    if (!balloon(title, text) && !logged_no_tray_) {
        logged_no_tray_ = true;
        inbox_->log("Mac notifications: one could not be shown (no tray icon yet)");
    }
}

void NotificationBridge::present_summary(int count) {
    const std::wstring text = std::to_wstring(count) + (count == 1 ? L" more Mac notification" : L" more Mac notifications");
    balloon(L"macOS", text);
}

} // namespace orchard::runtime
