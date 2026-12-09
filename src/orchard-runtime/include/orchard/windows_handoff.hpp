#pragma once
// "Open on Windows": a Windows program opened in macOS with Orchard's "Open on Windows" app (or
// sent there by "Windows Programs" for a game whose anti-cheat only real Windows runs) is run on
// Windows instead, after the user says yes here.
//
// In macOS, orchard-wine-run --windows <file> puts the file in ~/Library/Caches/Orchard/handoff as
// <id>.bin, then its name as <id>.name. The reporter extension (handoff_reporter_jxa) sends
//   WINX <id> <size> <base64 UTF-8 name>
// once per request. Everything in that line came from inside macOS: the id, size and name are
// checked here (parse_handoff_line), only files in that folder are fetched, by id, and nothing runs
// without the user's yes in a Windows dialog that shows the name and size. A fetched file is
// marked as downloaded from the internet (Zone.Identifier), so SmartScreen and Windows' own
// warnings treat it as they would a download.
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace orchard::runtime {

class WindowStreamer;

inline constexpr size_t kHandoffLineMax = 1024;              // after "WINX "
inline constexpr uint64_t kHandoffMaxSize = 16ull << 30;     // 16 GB: an installer, not a disk image
inline constexpr size_t kHandoffMaxPending = 8;

struct HandoffRequest {
    std::string id;          // 8-64 lowercase hex digits
    uint64_t size = 0;
    std::wstring name;       // a plain Windows file name ending .exe or .msi
};

// "<id> <size> <base64 name>". False for anything else (and `out` is then unspecified).
bool parse_handoff_line(const std::string& payload, HandoffRequest& out);
// A name Windows can hold as one file in a folder, that Windows runs as a program: no path, no
// reserved device name, no characters Windows forbids, at most 200 characters, .exe or .msi.
bool handoff_name_ok(const std::wstring& name);
// "12.3 MB" and the like.
std::wstring handoff_size_text(uint64_t size);
// The question the dialog asks.
std::wstring handoff_question(const HandoffRequest& r);
// The reporter extension (JXA): pending requests in macOS as WINX lines.
const std::string& handoff_reporter_jxa();

class WindowsHandoff {
public:
    struct Hooks {
        // Copies <id>.bin out of macOS's handoff folder to `local`.
        std::function<bool(const std::string& id, const std::wstring& local)> fetch;
        // Removes the request (both files) in macOS: done, declined or failed.
        std::function<void(const std::string& id)> forget;
        // The user's yes.
        std::function<bool(const HandoffRequest& r)> ask;
        // Runs the fetched file.
        std::function<bool(const std::wstring& path)> launch;
        std::function<void(const std::string& line)> log;
    };
    // `dir`: where fetched programs go, one folder per request.
    WindowsHandoff(std::wstring dir, Hooks hooks);
    ~WindowsHandoff();
    WindowsHandoff(const WindowsHandoff&) = delete;
    WindowsHandoff& operator=(const WindowsHandoff&) = delete;

    // Registers the WINX tag and the reporter extension, and starts the worker. Before
    // streamer.start().
    bool attach(WindowStreamer& streamer);
    // Starts the worker without a streamer (tests).
    void start();
    // A WINX payload: queued for the worker (at most kHandoffMaxPending; repeats of an id dropped).
    void on_line(const std::string& payload);
    // Waits until everything queued so far is done (tests).
    void drain();
    void stop();

    // Default `dir`: %LOCALAPPDATA%\Orchard\From macOS.
    static std::wstring default_dir();

private:
    void run();
    void handle(const HandoffRequest& r);
    void log(const std::string& line) const { if (hooks_.log) hooks_.log(line); }

    // What the reporter's line handler reaches: shared, so a line arriving while this object is
    // being destroyed (the streamer outlives it) finds it stopped instead of freed.
    struct State {
        std::mutex mu;
        std::condition_variable cv;
        std::deque<HandoffRequest> queue;
        std::set<std::string> seen;
        bool busy = false, stopping = false;
        unsigned invalid = 0;   // lines that weren't valid requests, logged by the worker
    };
    static void enqueue(State& s, const std::string& payload);

    std::wstring dir_;
    Hooks hooks_;
    std::shared_ptr<State> state_ = std::make_shared<State>();
    std::thread worker_;
};

} // namespace orchard::runtime
