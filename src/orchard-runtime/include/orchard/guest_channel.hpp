#pragma once
// The one way macOS reports to Windows: lines on the window reporter's stdout.
//
// orchardd starts the reporter (a JXA script, kWindowScript) over its own key-authenticated SSH
// session and reads what it prints. The guest never connects to Windows and gets no listener or
// port: features that need something from macOS either print a tagged line from the reporter
// (a JXA extension, see compose_reporter_script) or are asked for it over SSH (quick/scp).
//
// Lines are "<TAG> <payload>". Built into WindowStreamer: S (screen size), W (window list),
// K (keepalive), C (clipboard text), A (Setup Assistant). Other features register a tag here.
//
// Everything a line carries came from inside macOS and is untrusted: every tag has a payload
// size limit enforced on this side, a line longer than kMaxReporterLine ends the session, and
// handlers must validate what they decode (names, paths, sizes) before using it. Nothing read
// here may reach orchardd's local API.
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace orchard::runtime {

// No line, of any tag, is longer: a reporter that sends more is broken or hostile.
inline constexpr size_t kMaxReporterLine = 16u * 1024 * 1024;

// Splits the reporter's byte stream into lines ("\n", a trailing "\r" dropped).
class ReporterLineSplitter {
public:
    explicit ReporterLineSplitter(size_t max_line = kMaxReporterLine) : max_line_(max_line) {}
    // Appends `n` bytes and moves complete lines to `lines`. False when a line grew past the
    // limit: the caller drops the session (the partial line is discarded).
    bool feed(const char* data, size_t n, std::vector<std::string>& lines);
private:
    std::string acc_;
    size_t max_line_;
};

class GuestLineRouter {
public:
    using Handler = std::function<void(const std::string& payload)>;
    enum class Result { Handled, Unknown, TooLong };
    // `tag`: 1-8 characters A-Z/a-z/0-9, not one of the built-in tags. `max_payload` bytes after
    // "<TAG> ". Returns false for an invalid or already registered tag.
    bool add(const std::string& tag, size_t max_payload, Handler handler);
    // Runs the handler for the line's tag. A handler that throws is contained (counted as handled).
    Result dispatch(const std::string& line) const;
    bool empty() const { return routes_.empty(); }
private:
    struct Route { size_t max_payload; Handler handler; };
    std::map<std::string, Route> routes_;
};

// The tags WindowStreamer handles itself.
bool reporter_builtin_tag(const std::string& tag);

// The reporter script with each extension inserted where kWindowScript marks it
// ("/*ORCHARD_EXTENSIONS*/"). An extension is JXA that may define helpers and push functions onto
// `orchardTick`; each is called once per reporter loop (about 20 times a second) as fn(tick), inside
// try/catch, and prints with out("TAG payload"). Extensions are Orchard's own code, never from the guest.
std::string compose_reporter_script(const std::string& base, const std::vector<std::string>& extensions);

} // namespace orchard::runtime
