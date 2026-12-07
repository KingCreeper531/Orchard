#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace orchard::runtime {
inline bool runtime_idle_ready(bool running, bool desktop_ready, size_t windows, bool busy,
                               int64_t quiet_ms, int64_t needed_quiet_ms = 180000) {
    return running && desktop_ready && windows == 0 && !busy && quiet_ms > needed_quiet_ms;
}
// How long macOS has to be quiet, then idle, before it pauses: 3 + 3 minutes by default (a pause
// alone frees no memory, it only spares the processor, and waking is instant). With "Free memory
// when idle" on, the pause gives macOS's memory back to Windows, which is the point: 1 + 1 minutes.
inline int64_t idle_quiet_needed_ms(bool free_memory) { return free_memory ? 60000 : 180000; }
inline int64_t idle_wait_ms(bool free_memory) { return free_memory ? 60000 : 180000; }
// Why macOS isn't pausing yet, for the diagnostic report and /api/vm/status.
inline const char* idle_blocker(bool running, bool desktop_ready, size_t windows, bool busy,
                                int64_t quiet_ms, int64_t needed_quiet_ms, bool switched_off) {
    if (!running) return "not running";
    if (switched_off) return "setup or no-autopause";
    if (!desktop_ready) return "desktop not ready or window list reconnecting";
    if (windows) return "Mac app window open";
    if (busy) return "install, setup or app launch in progress";
    if (quiet_ms <= needed_quiet_ms) return "recent activity";
    return "";
}
// The 3-minute idle count before a pause. The background check for new Mac apps runs every 20 s
// and takes seconds (longer on a PC short of memory): it holds the count without restarting it,
// or a pause came minutes late (measured: 8+ minutes after the last app closed instead of 6).
enum class IdleStep { Reset, Hold, Count };
inline IdleStep idle_step(bool idle_apart_from_app_scan, bool app_scan_busy) {
    if (!idle_apart_from_app_scan) return IdleStep::Reset;
    return app_scan_busy ? IdleStep::Hold : IdleStep::Count;
}
// A Mac desktop (#109) asked for while macOS sleeps or boots opens once it is up, but not after
// longer than a boot ever takes (emulated runtimes: several minutes): a forgotten request made it
// pop up, hiding every app window, whenever an app next woke macOS, hours later.
constexpr int64_t kDesktopRequestTimeoutMs = 10 * 60 * 1000;
inline bool desktop_request_expired(bool wanted, bool open, int64_t asked_ms, int64_t now_ms) {
    return wanted && !open && now_ms - asked_ms > kDesktopRequestTimeoutMs;
}
inline bool compact_requested(std::string_view marker) {
    return marker == "asked\n" || marker == "asked\r\n" || marker == "asked";
}
// Settings > "Free memory when idle", for a runtime the idle rule paused paused_ms ago:
// whether its memory has helped Windows by being trimmed, or it has to shut down after all.
//  - The trim works when Windows can page QEMU out: a page file exists and the first trim raised
//    Windows' available memory. Without one (or if nothing was freed) the trim is useless, and
//    the old rule applies: shut down 7 minutes after the pause (10 after macOS went idle).
//  - With a working trim the paused QEMU holds almost no RAM (measured: 4429 MB -> 2 MB), so low
//    available RAM is someone else's and shutting macOS down wouldn't give any back. What it still
//    holds is commit (its memory lives on in the page file): shut down only when Windows has under
//    1.5 GB of commit left, where programs start failing to get memory.
struct IdleMemory {
    uint64_t total_phys = 0, avail_phys = 0, total_page_file = 0, avail_page_file = 0;
};
inline bool idle_has_page_file(const IdleMemory& m) {
    // ullTotalPageFile is the commit limit: RAM plus page files. Within 256 MB of RAM: none.
    return m.total_page_file > m.total_phys + (256ull << 20);
}
// Whether a trim gave QEMU's memory back: Windows' available memory rose, or QEMU's working set
// shrank to a quarter or less (its pages can still be on their way to the page file, not yet
// counted as available), or it held little to start with (its start-up memory was already given
// back: measured 1045 MB -> 12 MB with only 234 MB more available 2 s later).
inline bool idle_trim_helped(const IdleMemory& before, const IdleMemory& after,
                             uint64_t working_set_before_mb, uint64_t working_set_after_mb) {
    if (!idle_has_page_file(after)) return false;
    return after.avail_phys >= before.avail_phys + (256ull << 20) ||
           working_set_after_mb * 4 <= working_set_before_mb || working_set_before_mb < 512;
}
inline bool idle_should_shut_down(int64_t paused_ms, bool trim_helped, const IdleMemory& now) {
    if (paused_ms <= 7 * 60 * 1000) return false;
    if (!trim_helped) return true;
    return now.avail_page_file < (1536ull << 20);
}
// "Free memory when idle", once per start of macOS: booting fills all of its memory (5.4 GB of
// 5 GB plus overhead on a 16 GB test PC), which macOS then leaves alone. Give it back once macOS
// has been up for 90 s and nothing was sent to it for 30 s, app windows open or not: what it does
// use comes back in as it touches it (measured: 1.6 GB after 3 minutes with no app, Console
// opened in 1.7 s). Only while it still holds over half its memory: else there's little to gain.
inline bool start_trim_due(bool free_memory, bool running, bool desktop_ready, bool done,
                           int64_t up_ms, int64_t quiet_ms, uint64_t working_set_mb, uint64_t memory_mib) {
    return free_memory && running && desktop_ready && !done && up_ms > 90000 && quiet_ms > 30000 &&
           working_set_mb > memory_mib / 2;
}
inline bool maintenance_can_shutdown(uint64_t started, uint64_t current, bool desktop_ready,
                                     size_t windows, bool busy) {
    return started == current && desktop_ready && windows == 0 && !busy;
}
}
