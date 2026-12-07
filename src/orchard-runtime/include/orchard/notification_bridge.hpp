#pragma once
// Mac notifications as Windows notifications. EXPERIMENTAL and off unless
// <orchard_root>\runtime\config\experimental-notifications exists when orchardd starts.
//
// macOS's Notification Center UI stays off in the runtime (orchard-trim.sh; turning it on again
// brought back #137's broken popups), but usernoted, which records every notification an app
// posts, keeps running. A window reporter extension (guest_channel.hpp) reads usernoted's
// database read-only about once a second while it changes, decodes each new record (a binary
// plist) and prints one line per notification:
//     NTF N <rec_id> <bundle> <title> <subtitle> <body>   (each base64 UTF-8, "-" when empty)
//     NTF S <state>                                      (reading works again / failed, and why)
// Nothing else is read, nothing in macOS is changed, and no port or listener is added.
//
// On Windows every field is untrusted: decoded strictly, cut to kNotificationTitleMax /
// kNotificationBodyMax characters, stripped of control and direction-override characters and
// shown as plain text only (no actions, links or images). At most kNotificationBurst show per
// kNotificationWindowMs; the rest become one "N more Mac notifications". A notification from a
// Mac app with a Start menu shortcut (shell_integration.hpp: AppUserModelID "WSM.App.<bundle>")
// is a toast from that app, and clicking it brings the app forward; any other is shown by
// Orchard's tray icon.
#include <cstddef>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace orchard::runtime {

class WindowStreamer;

inline constexpr size_t kNotificationTitleMax = 256;    // characters (code points), also subtitle
inline constexpr size_t kNotificationBodyMax = 1024;
inline constexpr size_t kNotificationLineMax = 4096;    // bytes after "NTF "
inline constexpr int kNotificationBurst = 5;
inline constexpr int64_t kNotificationWindowMs = 10000;

struct GuestNotification {
    uint64_t rec_id = 0;
    std::string bundle;     // a valid bundle identifier, or empty
    std::wstring title, subtitle, body;
};

struct NotificationLine {
    enum class Kind { Notification, State } kind = Kind::State;
    GuestNotification notification;
    std::string state;      // Kind::State: "ok", "denied", "schema", "unreadable", ... ([a-z]{1,16})
};

// Parses a payload after "NTF ". nullopt for anything malformed or empty.
std::optional<NotificationLine> parse_notification_line(const std::string& payload);

// RFC 4648 base64 with padding, nothing else accepted. False when invalid or longer than max_out.
bool decode_base64_strict(const std::string& in, std::string& out, size_t max_out);

// Untrusted UTF-8 to plain display text: invalid bytes become U+FFFD; control, direction and
// XML-illegal characters go; tabs and (unless multiline) line breaks become spaces; runs of
// spaces and of more than two line breaks shrink; ends trimmed; at most max_chars code points
// (the last one "…" when cut).
std::wstring sanitize_notification_text(const std::string& utf8, size_t max_chars, bool multiline);

// At most max_units UTF-16 units, never splitting a surrogate pair, ending in "…" when cut.
std::wstring truncate_notification_text(const std::wstring& text, size_t max_units);

// A plausible CFBundleIdentifier: 1-255 of A-Z a-z 0-9 . - _, starting with a letter or digit.
bool valid_bundle_id(const std::string& id);

// The AppUserModelID of a Mac app's Start menu shortcut (shell_integration.cpp).
std::wstring notification_aumid(const std::string& bundle);

// At most `burst` admitted per `window_ms`. Once one is refused, the following ones are refused
// too until take_summary() reports how many there were, which it does (using a slot) as soon as
// a slot is free.
class NotificationRateLimiter {
public:
    explicit NotificationRateLimiter(int burst = kNotificationBurst, int64_t window_ms = kNotificationWindowMs)
        : burst_(burst), window_ms_(window_ms) {}
    bool admit(int64_t now_ms);
    void add_suppressed(int n) { suppressed_ += n; }
    int take_summary(int64_t now_ms);
    int suppressed() const { return suppressed_; }
private:
    bool slot_free(int64_t now_ms);
    int burst_;
    int64_t window_ms_;
    std::deque<int64_t> shown_;
    int suppressed_ = 0;
};

// The reporter extension (JXA) that reads usernoted's database.
const std::string& notification_reporter_jxa();

class NotificationBridge {
public:
    // The registered Mac app's name for a bundle id ("" when it isn't one).
    using AppName = std::function<std::string(const std::string& bundle)>;
    // Bring that (registered) app forward: the user clicked its notification. Runs on the
    // bridge's own thread, one at a time, and may block (stop() waits for it to return).
    using Activate = std::function<void(const std::string& bundle)>;
    // Orchard's own notification (the tray icon's balloon). False when it couldn't be shown.
    using Balloon = std::function<bool(const std::wstring& title, const std::wstring& text)>;

    explicit NotificationBridge(std::string orchard_root) : inbox_(std::make_shared<Inbox>()) { inbox_->root = std::move(orchard_root); }
    ~NotificationBridge() { stop(); }
    NotificationBridge(const NotificationBridge&) = delete;
    NotificationBridge& operator=(const NotificationBridge&) = delete;

    static bool enabled(const std::string& orchard_root);
    // Before streamer.start(). Does nothing and returns false unless enabled(): then the reporter
    // script, its tags and orchardd's threads are exactly as without this feature.
    bool attach(WindowStreamer& streamer, AppName app_name, Activate activate);
    // Any time (the tray is created after the streamer starts); {} to clear it.
    void set_balloon(Balloon balloon);
    // Stops the worker, waits for a click's activation still running, starts no more, and
    // detaches every toast's click handler: nothing the bridge started outlives this call.
    void stop();

private:
    // What the reporter's thread reaches: shared, because the streamer can outlive the bridge.
    struct Inbox {
        std::string root;
        std::mutex mu;
        std::condition_variable cv;
        std::deque<GuestNotification> queue;
        int overflow = 0;
        bool stopping = false;
        std::string state;
        std::mutex log_mu;
        void on_line(const std::string& payload);
        void log(const std::string& line);
    };
    void run();
    void present(const GuestNotification& n);
    void present_summary(int count);
    bool balloon(const std::wstring& title, const std::wstring& text);
    bool app_toast_ready(const std::string& bundle);

    std::shared_ptr<Inbox> inbox_;
    AppName app_name_;
    // Clicks on toasts (WinRT threads) only leave the bundle here; activator_ acts on it.
    struct ClickTarget {
        std::mutex mu;
        std::condition_variable cv;
        std::string pending;   // the latest click not yet acted on
        bool stopping = false;
        void click(const std::string& bundle);
    };
    void activate_loop(Activate activate);
    std::shared_ptr<ClickTarget> click_;   // shared with toasts still on screen
    std::thread activator_;
    std::mutex balloon_mu_;
    Balloon balloon_;
    std::thread worker_;
    // Worker thread only.
    NotificationRateLimiter limiter_;
    std::map<std::string, std::pair<bool, int64_t>> registered_;   // bundle -> (has shortcut, checked at)
    bool logged_no_tray_ = false, logged_toast_failed_ = false;
};

// notification_toast.cpp (WinRT). Call toast_thread_init() once on the thread that shows toasts.
void toast_thread_init();
// Whether Windows knows this AppUserModelID (a Start menu shortcut carries it).
bool toast_app_registered(const std::wstring& aumid);
// One plain-text toast from that app. False when Windows refused it.
bool show_app_toast(const std::wstring& aumid, const std::wstring& title, const std::wstring& subtitle,
                    const std::wstring& body, std::function<void()> on_click);
// Revokes the click handlers of the toasts shown so far and lets go of them.
void forget_app_toasts();

} // namespace orchard::runtime
