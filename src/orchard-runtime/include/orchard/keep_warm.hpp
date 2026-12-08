#pragma once
// Settings > "Keep apps warm": up to three Mac apps the user picked are kept running, hidden,
// inside macOS (runtime\config\keep-warm, one bundle id per line). Opening one then only has to
// show a window instead of starting the app. macOS can't be saved to disk and restored (see
// orchardd's idle loop), so this and the idle pause are what make the second open fast.
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include "orchard/runtime_desktop.hpp"

namespace orchard::runtime {

inline constexpr size_t kKeepWarmMax = 3;
// After a hidden start, windows of that app stay off the Windows desktop this long. A hidden app
// has no on-screen windows in macOS anyway; this only catches one that shows a window while it
// starts. It expires so a window can never stay masked (a Dock click, a dropped file).
inline constexpr int64_t kKeepWarmHideMs = 60 * 1000;
// Checked again this often, so an app the user quit is started again (hidden).
inline constexpr int64_t kKeepWarmRecheckMs = 5 * 60 * 1000;
// macOS's desktop must be up this long first: prewarm, cleanup and the user's first app go first.
inline constexpr int64_t kKeepWarmAfterReadyMs = 30 * 1000;
// Nothing sent to macOS for this long, so a start never queues behind (or in front of) a click.
inline constexpr int64_t kKeepWarmQuietMs = 30 * 1000;

// A macOS bundle id: letters, digits, '.', '-', '_' with at least one '.', no path.
// Xcode is left out: its first start asks for an administrator password in a dialog that a
// hidden start would leave where nobody sees it.
inline bool keep_warm_id_ok(std::string_view id) {
    if (id.empty() || id.size() >= 200 || id.find('.') == std::string_view::npos) return false;
    if (id.front() == '.' || id.front() == '-') return false;
    for (char c : id)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')) return false;
    return id != "com.apple.dt.Xcode";
}

// The list as stored or posted: ids separated by new lines, commas or spaces. Invalid ids and
// repeats are skipped; at most kKeepWarmMax. *rejected (optional) says whether anything was.
inline std::vector<std::string> keep_warm_parse(std::string_view text, bool* rejected = nullptr) {
    std::vector<std::string> ids;
    bool bad = false;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && (text[i] == '\n' || text[i] == '\r' || text[i] == ',' || text[i] == ' ' || text[i] == '\t')) ++i;
        size_t j = i;
        while (j < text.size() && !(text[j] == '\n' || text[j] == '\r' || text[j] == ',' || text[j] == ' ' || text[j] == '\t')) ++j;
        if (j > i) {
            const std::string id(text.substr(i, j - i));
            bool repeat = false;
            for (const auto& have : ids) repeat = repeat || have == id;
            if (!keep_warm_id_ok(id) || ids.size() >= kKeepWarmMax) bad = true;
            else if (!repeat) ids.push_back(id);
        }
        i = j;
    }
    if (rejected) *rejected = bad;
    return ids;
}

inline std::string keep_warm_format(const std::vector<std::string>& ids) {
    std::string s;
    for (const auto& id : ids) s += id + "\n";
    return s;
}

inline std::string keep_warm_json(const std::vector<std::string>& ids) {
    std::string s = "[";
    for (size_t i = 0; i < ids.size(); ++i) s += (i ? ",\"" : "\"") + ids[i] + "\"";   // ids are validated: no escaping needed
    return s + "]";
}

// Whether the idle loop starts a round now. first_for_boot: no round yet for this QEMU process.
inline bool keep_warm_due(bool running, bool desktop_ready, bool busy, int64_t since_ready_ms,
                          int64_t quiet_ms, bool first_for_boot, int64_t since_last_ms, bool kicked) {
    if (!running || !desktop_ready || busy) return false;
    if (since_ready_ms < kKeepWarmAfterReadyMs || quiet_ms < kKeepWarmQuietMs) return false;
    return first_for_boot || kicked || since_last_ms >= kKeepWarmRecheckMs;
}

// One app per command: prints "M id" (not installed in macOS), "R id" (already running: the user
// may be looking at it, so it is left alone), "L id" (started hidden) or "F id" (open failed).
// The running check compares each process's command line with the app's own MacOS folder as a
// string (pgrep -f would read the path as a regular expression).
inline std::string keep_warm_command(const std::string& id) {
    return "( p=$(osascript -l JavaScript -e \"ObjC.import('AppKit'); "
           "\\$.NSWorkspace.sharedWorkspace.URLForApplicationWithBundleIdentifier('" + id + "').path.js\" 2>/dev/null); "
           "if [[ -z $p || ! -d $p/Contents/MacOS ]]; then echo 'M " + id + "'; "
           "elif [[ $(ps -axo command=) == *\"$p/Contents/MacOS/\"* ]]; then echo 'R " + id + "'; "
           "elif " + gui_open_command(id, true) + " </dev/null >/dev/null 2>&1; then echo 'L " + id + "'; "
           "else echo 'F " + id + "'; fi )";
}

// The letter keep_warm_command printed for id, or 0.
inline char keep_warm_result(std::string_view out, std::string_view id) {
    size_t i = 0;
    while (i < out.size()) {
        size_t e = out.find('\n', i);
        if (e == std::string_view::npos) e = out.size();
        std::string_view line = out.substr(i, e - i);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
        if (line.size() == id.size() + 2 && line[1] == ' ' && line.substr(2) == id &&
            (line[0] == 'M' || line[0] == 'R' || line[0] == 'L' || line[0] == 'F'))
            return line[0];
        i = e + 1;
    }
    return 0;
}

}  // namespace orchard::runtime
