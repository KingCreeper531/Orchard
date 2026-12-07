#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace wsm::runtime {
inline bool runtime_idle_ready(bool running, bool desktop_ready, size_t windows, bool busy,
                               int64_t quiet_ms) {
    return running && desktop_ready && windows == 0 && !busy && quiet_ms > 180000;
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
inline bool idle_trim_helped(const IdleMemory& before, const IdleMemory& after) {
    return idle_has_page_file(after) && after.avail_phys >= before.avail_phys + (256ull << 20);
}
inline bool idle_should_shut_down(int64_t paused_ms, bool trim_helped, const IdleMemory& now) {
    if (paused_ms <= 7 * 60 * 1000) return false;
    if (!trim_helped) return true;
    return now.avail_page_file < (1536ull << 20);
}
inline bool maintenance_can_shutdown(uint64_t started, uint64_t current, bool desktop_ready,
                                     size_t windows, bool busy) {
    return started == current && desktop_ready && windows == 0 && !busy;
}
}
