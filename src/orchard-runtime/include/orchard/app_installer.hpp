#pragma once
// AppInstaller — "drop a Mac app on Orchard and it's installed".
//
// Takes any .dmg, .pkg/.mpkg, .zip, .tar(.gz) or .app on Windows and:
//   1. wakes the macOS runtime (boot, or resume when paused),
//   2. copies the file into it over SSH,
//   3. installs it *inside* macOS (orchard-install.sh: hdiutil/ditto/installer), which keeps code
//      signatures, symlinks and extended attributes intact,
//   4. fetches each installed app's icon as Finder renders it and converts it to .ico,
//   5. records the app, puts it on the Start menu and Desktop, and opens it.
// One job runs at a time; status() reports its stage for the UI and the Explorer handler.
#include "orchard/app_registry.hpp"
#include "orchard/runtime_host.hpp"
#include "orchard/window_streamer.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace orchard::runtime {

struct InstallStatus {
    uint64_t job = 0;
    bool running = false;
    bool done = false;
    bool ok = false;
    bool opens = true;               // the app is opened afterwards (false: added quietly)
    int percent = 0;
    std::string stage;               // user-facing, e.g. "Installing CotEditor"
    std::string error;               // user-facing on failure
    std::string file;                // what is being installed
    std::string warning;             // user-facing: added, but can't run in the runtime (#62)
    std::vector<std::string> app_ids, app_names;
};

// What can be told about a Mac app on Windows, before installing it (#62). Only an .app folder
// is readable here; disk images and packages are checked inside macOS after installing.
struct AppPreflight {
    bool inspected = false;          // an .app bundle was found and read
    std::string name, min_macos;
    BinaryArch arch = BinaryArch::Unknown;
    AppVerdict verdict = AppVerdict::Ok;
    std::string message;             // empty when it can run (or Orchard can't tell)
};
AppPreflight preflight_app(const std::string& utf8_path);
// Only plain paths on a local drive are read (no UNC, device or mapped network paths): the check
// runs on orchardd's HTTP thread, and reaching a share opens an SMB connection that stalls it.
bool preflight_path_allowed(const std::string& utf8_path);
std::string preflight_json(const AppPreflight& p);

class AppInstaller {
public:
    AppInstaller(std::string orchard_root, RuntimeHost& runtime, WindowStreamer& streamer,
                 AppRegistry& registry, std::mutex& registry_mu);
    ~AppInstaller();

    // Starts installing `path`. Returns the job id, or 0 when another install is running.
    uint64_t start(const std::string& path, bool open_after = true);
    // Adds an app that ships with macOS (e.g. "/Applications/Safari.app") to the library:
    // nothing is copied, only its icon, Start menu entry and Desktop shortcut are made.
    uint64_t start_builtin(const std::string& guest_app_path, bool open_after = true);
    InstallStatus status() const;
    bool busy() const { return busy_.load(); }
    std::string status_json() const;

private:
    void run(uint64_t job, std::string path, bool open_after, bool builtin);
    void set(int percent, const std::string& stage);
    void fail(const std::string& error);

    std::string root_;
    RuntimeHost& runtime_;
    WindowStreamer& streamer_;
    AppRegistry& registry_;
    std::mutex& registry_mu_;

    mutable std::mutex mu_;
    InstallStatus st_;
    std::atomic<bool> busy_{false};
    std::atomic<uint64_t> next_job_{1};
    std::thread worker_;
};

// Writes a Windows .ico holding one 256x256 PNG (the format Explorer uses for large icons).
bool png_to_ico(const std::string& png_path, const std::string& ico_path);

} // namespace orchard::runtime
