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
inline bool maintenance_can_shutdown(uint64_t started, uint64_t current, bool desktop_ready,
                                     size_t windows, bool busy) {
    return started == current && desktop_ready && windows == 0 && !busy;
}
}
