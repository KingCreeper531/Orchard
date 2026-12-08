// Settings > Keep apps warm: the stored list, when a round runs, and the command sent to macOS.
#include "orchard/keep_warm.hpp"

#include <iostream>
#include <string>
#include <vector>

using namespace orchard::runtime;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "Keep warm test failed at " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

static bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

int main() {
    // Bundle ids only.
    CHECK(keep_warm_id_ok("com.apple.Safari"));
    CHECK(keep_warm_id_ok("org.mozilla.firefox"));
    CHECK(keep_warm_id_ok("com.microsoft.VSCode-Insiders_2"));
    CHECK(!keep_warm_id_ok(""));
    CHECK(!keep_warm_id_ok("Safari"));                         // an app name, not an id
    CHECK(!keep_warm_id_ok("/Applications/Safari.app"));
    CHECK(!keep_warm_id_ok("com.apple.Safari; rm -rf ~"));
    CHECK(!keep_warm_id_ok("com.apple.Safari'"));
    CHECK(!keep_warm_id_ok("com.apple.$(id)"));
    CHECK(!keep_warm_id_ok("-g.evil"));                         // would read as an option to open
    CHECK(!keep_warm_id_ok(".hidden"));
    CHECK(!keep_warm_id_ok(std::string(200, 'a') + ".b"));
    CHECK(!keep_warm_id_ok("com.apple.dt.Xcode"));              // its first start asks for a password

    // The stored list: separators, repeats, bad ids, the maximum.
    bool rejected = true;
    auto ids = keep_warm_parse("com.apple.Safari\r\ncom.apple.TextEdit\n", &rejected);
    CHECK(ids.size() == 2 && ids[0] == "com.apple.Safari" && ids[1] == "com.apple.TextEdit");
    CHECK(!rejected);
    ids = keep_warm_parse("com.apple.Safari, com.apple.Safari,com.apple.Notes", &rejected);
    CHECK(ids.size() == 2 && ids[1] == "com.apple.Notes");
    CHECK(!rejected);                                           // a repeat is harmless
    ids = keep_warm_parse("com.apple.Safari\nnot an id\n", &rejected);
    CHECK(ids.size() == 1);
    CHECK(rejected);
    ids = keep_warm_parse("a.one\nb.two\nc.three\nd.four\n", &rejected);
    CHECK(ids.size() == kKeepWarmMax);
    CHECK(rejected);
    CHECK(keep_warm_parse("", &rejected).empty() && !rejected);
    CHECK(keep_warm_parse("\n\n  \n").empty());
    CHECK(keep_warm_format({"a.one", "b.two"}) == "a.one\nb.two\n");
    CHECK(keep_warm_parse(keep_warm_format({"a.one", "b.two"})) == std::vector<std::string>({"a.one", "b.two"}));
    CHECK(keep_warm_json({}) == "[]");
    CHECK(keep_warm_json({"a.one", "b.two"}) == "[\"a.one\",\"b.two\"]");

    // When a round runs.
    const int64_t ready = kKeepWarmAfterReadyMs, quiet = kKeepWarmQuietMs;
    CHECK(keep_warm_due(true, true, false, ready, quiet, true, 0, false));
    CHECK(!keep_warm_due(false, true, false, ready, quiet, true, 0, false));   // paused or stopped
    CHECK(!keep_warm_due(true, false, false, ready, quiet, true, 0, false));   // desktop not up
    CHECK(!keep_warm_due(true, true, true, ready, quiet, true, 0, false));     // a launch or install
    CHECK(!keep_warm_due(true, true, false, ready - 1, quiet, true, 0, false));
    CHECK(!keep_warm_due(true, true, false, ready, quiet - 1, true, 0, false));
    CHECK(!keep_warm_due(true, true, false, ready, quiet, false, kKeepWarmRecheckMs - 1, false));
    CHECK(keep_warm_due(true, true, false, ready, quiet, false, kKeepWarmRecheckMs, false));
    CHECK(keep_warm_due(true, true, false, ready, quiet, false, 0, true));      // the setting changed

    // The command: the hidden open through the user's GUI session, the string-based running check.
    const std::string cmd = keep_warm_command("com.apple.TextEdit");
    CHECK(contains(cmd, "/usr/bin/open -g -j -b 'com.apple.TextEdit'"));
    CHECK(contains(cmd, "launchctl asuser"));
    CHECK(contains(cmd, "URLForApplicationWithBundleIdentifier('com.apple.TextEdit')"));
    CHECK(contains(cmd, "ps -axo command="));
    CHECK(!contains(cmd, "pgrep"));
    CHECK(!contains(cmd, "System Events"));
    CHECK(contains(cmd, "echo 'L com.apple.TextEdit'"));
    CHECK(gui_open_command("com.apple.TextEdit") == gui_open_command("com.apple.TextEdit", false));
    CHECK(!contains(gui_open_command("com.apple.TextEdit"), "-g -j"));

    // Reading its answer.
    CHECK(keep_warm_result("L com.apple.TextEdit\n", "com.apple.TextEdit") == 'L');
    CHECK(keep_warm_result("noise\r\nR com.apple.TextEdit\r\n", "com.apple.TextEdit") == 'R');
    CHECK(keep_warm_result("M com.apple.TextEdit", "com.apple.TextEdit") == 'M');
    CHECK(keep_warm_result("L com.apple.TextEditor\n", "com.apple.TextEdit") == 0);
    CHECK(keep_warm_result("X com.apple.TextEdit\n", "com.apple.TextEdit") == 0);
    CHECK(keep_warm_result("", "com.apple.TextEdit") == 0);

    if (failures) { std::cerr << failures << " keep warm test(s) failed\n"; return 1; }
    std::cout << "keep warm tests passed\n";
    return 0;
}
