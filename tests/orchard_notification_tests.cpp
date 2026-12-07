#include "orchard/notification_bridge.hpp"
#include "orchard/guest_channel.hpp"
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

using namespace orchard::runtime;

#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; return __LINE__; } } while (0)

namespace {
std::string b64(const std::string& in) {
    const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out; int val = 0, bits = -6;
    for (unsigned char c : in) {
        val = (val << 8) + c; bits += 8;
        while (bits >= 0) { out.push_back(a[(val >> bits) & 0x3F]); bits -= 6; }
    }
    if (bits > -6) out.push_back(a[((val << 8) >> (bits + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}
std::string f(const std::string& s) { return s.empty() ? "-" : b64(s); }
std::string n_line(const std::string& rec, const std::string& bundle, const std::string& t, const std::string& s, const std::string& b) {
    return "N " + rec + " " + f(bundle) + " " + f(t) + " " + f(s) + " " + f(b);
}
}

int main() {
    // Strict base64.
    {
        std::string out;
        CHECK(decode_base64_strict("", out, 10) && out.empty());
        CHECK(decode_base64_strict("aGk=", out, 10) && out == "hi");
        CHECK(decode_base64_strict("aGVsbG8h", out, 10) && out == "hello!");
        CHECK(decode_base64_strict("YQ==", out, 10) && out == "a");
        CHECK(!decode_base64_strict("aGk", out, 10));          // unpadded
        CHECK(!decode_base64_strict("aG=k", out, 10));         // data after padding
        CHECK(!decode_base64_strict("a===", out, 10));
        CHECK(!decode_base64_strict("YQ==YQ==", out, 10));     // padding mid-string
        CHECK(!decode_base64_strict("aG k", out, 10) && !decode_base64_strict("aG\nk", out, 10));
        CHECK(!decode_base64_strict("aGVsbG8h", out, 5));      // longer than allowed
        CHECK(decode_base64_strict(b64(std::string(300, 'x')), out, 300) && out.size() == 300);
        CHECK(!decode_base64_strict(b64(std::string(301, 'x')), out, 300));
    }
    // Text: controls, direction overrides, whitespace, limits, invalid UTF-8.
    {
        CHECK(sanitize_notification_text("Hello", 10, false) == L"Hello");
        CHECK(sanitize_notification_text("  a \t b\x01\x1b[31m  ", 10, false) == L"a b[31m");
        CHECK(sanitize_notification_text("line1\r\nline2\n\n\n\nline3", 50, true) == L"line1\nline2\n\nline3");
        CHECK(sanitize_notification_text("line1\r\nline2", 50, false) == L"line1 line2");
        CHECK(sanitize_notification_text("evil\xE2\x80\xAEtxt.exe", 50, false) == L"eviltxt.exe");    // U+202E
        CHECK(sanitize_notification_text("a\xE2\x81\xA6" "b\xE2\x80\x8F" "c\xEF\xBB\xBF" "d\xC2\x85" "e", 50, false) == L"abcde");
        CHECK(sanitize_notification_text("bad \xFF\xFE bytes", 50, false) == L"bad \xFFFD\xFFFD bytes");
        {   // an encoded surrogate: replacement characters, never a lone surrogate
            const auto w = sanitize_notification_text("\xED\xA0\x80", 50, false);
            CHECK(!w.empty() && w.find_first_not_of(L'\xFFFD') == std::wstring::npos);
        }
        CHECK(sanitize_notification_text("abcdefghij", 10, false) == L"abcdefghij");
        CHECK(sanitize_notification_text("abcdefghijk", 10, false) == L"abcdefghi\x2026");
        CHECK(sanitize_notification_text("abcdefghij   ", 10, false) == L"abcdefghij");      // only spaces cut
        CHECK(sanitize_notification_text("\xF0\x9F\x98\x80\xF0\x9F\x98\x80\xF0\x9F\x98\x80", 2, false) == L"\xD83D\xDE00\x2026");
        CHECK(sanitize_notification_text(std::string(5000, 'x'), kNotificationBodyMax, true).size() == kNotificationBodyMax);
        CHECK(sanitize_notification_text("\n\n  \n", 10, true).empty());
        CHECK(sanitize_notification_text("<b>&amp;</b>", 50, false) == L"<b>&amp;</b>");   // plain text, untouched
    }
    {
        CHECK(truncate_notification_text(L"short", 63) == L"short");
        CHECK(truncate_notification_text(L"abcdef", 4) == L"abc\x2026");
        CHECK(truncate_notification_text(L"ab\xD83D\xDE00z", 4) == L"ab\x2026");          // pair not split
        CHECK(truncate_notification_text(std::wstring(300, L'x'), 255).size() == 255);
    }
    // Bundle identifiers.
    {
        CHECK(valid_bundle_id("com.apple.Safari") && valid_bundle_id("org.mozilla.firefox") && valid_bundle_id("a-b_c.9"));
        CHECK(!valid_bundle_id("") && !valid_bundle_id(".hidden") && !valid_bundle_id("-x"));
        CHECK(!valid_bundle_id("com.evil\"; rm -rf ~") && !valid_bundle_id("a b") && !valid_bundle_id("a/b") && !valid_bundle_id("a\\b"));
        CHECK(!valid_bundle_id(std::string(256, 'a')) && valid_bundle_id(std::string(255, 'a')));
        CHECK(notification_aumid("com.apple.Safari") == L"WSM.App.com.apple.Safari");
    }
    // Lines.
    {
        auto l = parse_notification_line(n_line("42", "com.apple.mail", "New mail", "Alice", "Hi there\nSecond line"));
        CHECK(l && l->kind == NotificationLine::Kind::Notification);
        CHECK(l->notification.rec_id == 42 && l->notification.bundle == "com.apple.mail");
        CHECK(l->notification.title == L"New mail" && l->notification.subtitle == L"Alice");
        CHECK(l->notification.body == L"Hi there\nSecond line");
        l = parse_notification_line(n_line("7", "", "", "", "Only a body"));
        CHECK(l && l->notification.bundle.empty() && l->notification.title.empty() && l->notification.body == L"Only a body");
        l = parse_notification_line(n_line("7", "bad bundle!", "T", "", ""));
        CHECK(l && l->notification.bundle.empty() && l->notification.title == L"T");   // shown, not attributed
        l = parse_notification_line(n_line("8", "com.x", "T\r\nwith break", "", ""));
        CHECK(l && l->notification.title == L"T with break");
        l = parse_notification_line(n_line("9", "com.x", std::string(1000, 't'), "", std::string(1500, 'b')));
        CHECK(l && l->notification.title.size() == kNotificationTitleMax && l->notification.body.size() == kNotificationBodyMax);
        CHECK(!parse_notification_line(n_line("9", "com.x", "", "", "")));          // nothing to show
        CHECK(!parse_notification_line(n_line("9", "com.x", "\x01\x02", "", " ")));  // nothing left
        CHECK(!parse_notification_line(n_line("-1", "com.x", "T", "", "")));
        CHECK(!parse_notification_line(n_line("12345678901234567890", "com.x", "T", "", "")));
        CHECK(!parse_notification_line(n_line("1x", "com.x", "T", "", "")));
        CHECK(!parse_notification_line("N 1 - VA== - -  "));                         // extra field
        CHECK(!parse_notification_line("N 1 - VA== -"));                             // missing field
        CHECK(!parse_notification_line("N 1 - VA== - !!!!"));                       // not base64
        CHECK(!parse_notification_line("N 1 -  - VA=="));                           // empty field
        CHECK(!parse_notification_line("X 1 - VA== - -"));
        CHECK(!parse_notification_line("N 1 - " + b64(std::string(kNotificationTitleMax * 4 + 1, 'x')) + " - -"));
        CHECK(!parse_notification_line("N 1 - VA== - " + std::string(kNotificationLineMax, 'A')));
        l = parse_notification_line("S denied");
        CHECK(l && l->kind == NotificationLine::Kind::State && l->state == "denied");
        CHECK(!parse_notification_line("S") && !parse_notification_line("S Denied") && !parse_notification_line("S a b"));
        CHECK(!parse_notification_line("S " + std::string(17, 'a')) && !parse_notification_line(""));
    }
    // Rate limit: 5 per 10 s, then one summary for the rest as soon as a slot is free.
    {
        NotificationRateLimiter r(5, 10000);
        for (int i = 0; i < 5; ++i) CHECK(r.admit(1000 + i));
        CHECK(!r.admit(1010) && !r.admit(1020) && !r.admit(5000));
        CHECK(r.take_summary(5000) == 0 && r.suppressed() == 3);
        CHECK(!r.admit(10999));                                   // the summary goes first
        CHECK(r.take_summary(11000) == 4 && r.suppressed() == 0);  // the 1000 slot expired
        CHECK(r.take_summary(11000) == 0);
        CHECK(r.admit(11001));                                     // 1001 expired
        CHECK(!r.admit(11001));                                    // 1002-1004, 11000, 11001 in the window
        r.add_suppressed(10);
        CHECK(r.take_summary(11004) == 11);
        CHECK(r.admit(40000) && r.admit(40000));
    }
    // The reporter extension: off by default, and within the reporter's limits when on.
    {
        const std::string& js = notification_reporter_jxa();
        CHECK(js.find("orchardTick.push(orchardNtf.tick)") != std::string::npos);
        CHECK(js.find("\"NTF N \"") != std::string::npos && js.find("\"NTF S \"") != std::string::npos);
        CHECK(js.find("-readonly") != std::string::npos);
        CHECK(js.find("group.com.apple.usernoted/db2/db") != std::string::npos);
        // Nothing that writes to the database or touches Notification Center.
        for (const char* bad : {"INSERT", "UPDATE", "DELETE", "DROP", "launchctl", "killall", "NotificationCenter"})
            CHECK(js.find(bad) == std::string::npos);
        const auto composed = compose_reporter_script("var orchardTick = [];\n/*ORCHARD_EXTENSIONS*/\n", {js});
        CHECK(composed.find("try {\n\nvar orchardNtf") != std::string::npos);

        const auto root = std::filesystem::current_path() / ("orchard-ntf-test-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::create_directories(root / "runtime" / "config");
        CHECK(!NotificationBridge::enabled(root.string()));
        std::ofstream(root / "runtime" / "config" / "experimental-notifications").put('\n');
        CHECK(NotificationBridge::enabled(root.string()));
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
    // Windows knows a Start menu app's AppUserModelID and not an invented one.
    {
        toast_thread_init();
        CHECK(!toast_app_registered(L"WSM.App.com.example.not-installed-anywhere"));
    }
    std::cout << "PASS: notification lines parsed strictly, text sanitised, bursts coalesced\n";
    return 0;
}
