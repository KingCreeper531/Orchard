#pragma once
// Drag out (experimental, off by default): files dragged from Finder or a Mac app out of a Orchard
// window and dropped in File Explorer or on the Windows desktop.
//
// Switched on by the file <orchard_root>\runtime\config\experimental-drag-out (read when orchardd
// starts). Without it nothing here runs and behaviour is unchanged.
//
// How it goes (everything from macOS is untrusted):
//  1. The left button goes down in a Orchard window. The compositor reports, once per press, when
//     the pointer is over a Windows window that is not Orchard's (on_pointer_left).
//  2. A worker asks macOS over the existing SSH shell (quick()) for the drag pasteboard: its
//     changeCount, $HOME, and each file URL with its type and size (one osascript, no listener).
//     Only a changeCount different from the one read after the previous drag counts: the drag
//     pasteboard keeps the last drag's files after it ends, and a text selection or slider drag
//     leaving the window must not pick those up.
//  3. Files under ~/Windows/<drive>/ map back to their Windows path and are offered in place,
//     but only when the share policy serves that path (SharePolicy::shared_path_of) and it is an
//     existing file; anything else from the Mac disk is copied (ssh cat, through a link with a
//     name chosen here) before the drag starts into <orchard_root>\cache\dragout\<random>\ under
//     a sanitised name, with Mark of the Web (Zone.Identifier, ZoneId=3). Folders are skipped.
//     Limits: 64 files, 512 MiB, 30 s, enforced while bytes arrive (the transfer is killed past
//     them), whatever sizes macOS claimed. Releasing the button or orchardd stopping kills it too.
//  4. Right before the Windows drag starts (on the window thread, button still down, pointer
//     still outside every Orchard window) the Mac drag is called off: the pointer goes back to where
//     the button went down, Escape is pressed and the button released there. Escape cancels an
//     NSDraggingSession; should it not, the release at the starting point drops the items where
//     they came from, which Finder and most apps treat as no change. Then an OLE drag offering
//     CF_HDROP with copy as the only effect runs (a real Windows file is never moved).
//  Staging folders older than a day are deleted when orchardd starts and before each new drag.
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace orchard::runtime {

bool drag_out_enabled(const std::string& orchard_root);

// ---------------------------------------------------------------- what macOS reports

struct DragItem {
    std::string path;        // absolute guest path, symlinks resolved, decoded
    char kind = 'o';         // 'f' regular file, 'd' folder, 'o' anything else / unreadable
    uint64_t size = 0;       // bytes, as macOS claims
};

struct DragReply {
    bool complete = false;        // header and END seen
    int64_t change_count = -1;    // the drag pasteboard's changeCount
    std::string home;             // $HOME in macOS
    std::vector<DragItem> items;
    size_t truncated = 0;         // items macOS or the parser left out (over the caps)
};

inline constexpr size_t kMaxDragReplyItems = 256;
inline constexpr size_t kMaxDragReplyLine = 8192;

// The JXA (one line, no single quotes) and the shell command that runs it.
std::string drag_pasteboard_jxa();
std::string drag_pasteboard_command();
// Parses the command's output (stderr is mixed in; unknown lines are ignored).
DragReply parse_drag_reply(const std::string& out);

// %XX decoding (encodeURIComponent's output); false on a malformed escape.
bool percent_decode(const std::string& in, std::string& out);
// A zsh single-quoted word.
std::string sh_single_quote(const std::string& s);

// ---------------------------------------------------------------- names and paths

// <home>/Windows/C/Users/me/a.txt -> C:\Users\me\a.txt (the reverse of how the WebDAV share is
// mounted). Empty unless the path is a file below a drive letter there and every name is a plain
// Windows file name (share_segment_ok: no "..", separators, ':' streams, device names).
// The caller still has to ask the share policy whether that path is served.
std::wstring windows_path_of_guest(const std::string& guest_path, const std::string& home);

// The last name of a guest path as a Windows file name: characters Windows can't hold become
// '_', trailing dots and spaces go, device names get a '_' in front, long names are shortened
// keeping the extension. Empty when nothing usable is left.
std::wstring drag_out_file_name(const std::string& guest_path);

// ---------------------------------------------------------------- the plan

struct DragLimits {
    size_t max_files = 64;
    uint64_t max_copy_bytes = 512ull * 1024 * 1024;
    int64_t max_copy_ms = 30000;
};

struct DragFile {
    bool direct = false;          // offered in place (served by the share)
    std::wstring windows_path;    // direct: the Windows file
    std::string guest_path;       // copied: the guest file
    std::wstring name;            // copied: file name in the staging folder (unique)
    uint64_t size = 0;
};

struct DragPlan {
    std::vector<DragFile> files;
    uint64_t copy_bytes = 0;
    std::vector<std::string> skipped;   // "<reason>" per item left out (diagnostics)
};

// `shared_path`: the Windows path the share serves a path at, empty when not shared (the
// streamer passes WebDavServer::shared_path_of while sharing is on; empty function = off).
DragPlan plan_drag_out(const DragReply& reply, const std::function<std::wstring(const std::wstring&)>& shared_path,
                       const DragLimits& limits = {});

// ---------------------------------------------------------------- staging on Windows

std::string drag_out_staging_root(const std::string& orchard_root);   // <root>\cache\dragout
// Removes staging folders (16 hex digits) last written more than `max_age` ago. Returns how many.
size_t clean_drag_out_staging(const std::string& orchard_root, std::chrono::seconds max_age);
// Creates <root>\cache\dragout\<16 random hex digits>; empty on failure.
std::string new_drag_out_staging(const std::string& orchard_root);
std::string random_hex16();

// Writes <path>:Zone.Identifier as a download from the Internet (ZoneId=3). False when it can't
// (not NTFS).
bool mark_from_internet(const std::wstring& path);

enum class CopyResult { Ok, TooBig, TimedOut, Cancelled, Failed };
// Runs `cmdline` (its stdout = the file's bytes; stdin and stderr go to NUL) into `local`. It is
// killed and `local` deleted as soon as more than `max_bytes` arrive, steady-clock ms passes
// `deadline_ms`, or `cancelled()` says so (checked every ~20 ms). Ok only on exit code 0.
CopyResult run_capped_copy(const std::string& cmdline, const std::wstring& local, uint64_t max_bytes, int64_t deadline_ms,
                           const std::function<bool()>& cancelled);
int64_t drag_out_steady_ms();

// ---------------------------------------------------------------- the controller

class DragOutController {
public:
    struct Hooks {
        std::function<int(const std::string& command, std::string* out, uint32_t timeout_ms)> quick;
        // The command line (ssh) whose stdout is the guest file at $HOME/<remote_rel>.
        std::function<std::string(const std::string& remote_rel)> fetch_command;
        std::function<std::wstring(const std::wstring&)> shared_path;
        // Calls off the Mac drag at runtime point (x, y) where the button went down.
        std::function<void(int x, int y)> cancel_guest_drag;
        // Runs the Windows drag on the window thread: start() right before it (false: don't),
        // done(started, dropped) afterwards. False when it couldn't even be queued.
        std::function<bool(uint64_t window_id, std::vector<std::wstring> files, std::function<bool()> start,
                           std::function<void(bool started, bool dropped)> done)> host_drag;
        std::function<void(const std::string&)> log;
    };

    DragOutController(std::string orchard_root, Hooks hooks, DragLimits limits = {});
    ~DragOutController();
    DragOutController(const DragOutController&) = delete;
    DragOutController& operator=(const DragOutController&) = delete;

    // Every left button press/release on a Orchard window, at runtime point (x, y). True: swallow it
    // (the Mac drag was called off and Windows owns the gesture).
    bool on_left_button(uint64_t window_id, bool pressed, int x, int y);
    // Every pointer move on a Orchard window (runtime point): how far a press wandered counts, not
    // only where it ended. True: don't forward it (Windows owns the gesture).
    bool on_move(int x, int y);
    bool swallow_input() const;
    // The compositor: the left button is down in `window_id` and the pointer is over a window
    // that isn't Orchard's. Returns at once; the work is on a worker thread.
    void on_pointer_left(uint64_t window_id);

    // Stops for good: no new guest commands, a copy in progress is killed, the worker joined.
    void shutdown();

    // Diagnostics/tests.
    int64_t baseline() const;

private:
    struct Press {
        uint64_t window = 0;
        int x = 0, y = 0;
        int64_t baseline = -1;   // the changeCount known before this press (-1: unknown)
        bool down = false;
        bool moved = false;      // went more than 2 points from (x, y) at some point
        bool asked = false;
        uint64_t gen = 0;
    };
    void request_baseline_locked();
    void run_worker_locked();
    void worker_main();
    void read_baseline();
    void drag_job(uint64_t gen, uint64_t window, int64_t baseline);
    bool still_down(uint64_t gen) const;
    bool stopping() const;
    void log(const std::string& s) const { if (hooks_.log) hooks_.log(s); }

    std::string root_;
    Hooks hooks_;
    DragLimits limits_;
    mutable std::mutex mu_;
    Press press_;
    uint64_t gen_ = 0;
    int64_t baseline_ = -1;
    bool want_baseline_ = false;
    bool reading_ = false;
    bool committed_ = false;          // Mac drag called off; Windows drag running
    bool job_pending_ = false;
    uint64_t job_gen_ = 0, job_window_ = 0;
    int64_t job_baseline_ = -1;
    bool busy_ = false;
    bool stopping_ = false;
    std::thread worker_;
};

} // namespace orchard::runtime
