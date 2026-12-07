#pragma once
// What macOS sees of Windows through WebDavServer (~/Windows in the runtime).
//
//   All drives      every fixed/removable drive, read-write (the original behaviour);
//   Chosen folders  only the folders picked in Settings > Files, each read-write or read-only;
//   Off             nothing (runtime\config\share-off, as before).
//
// The share keeps the drive layout in every mode (~/Windows/C/Users/me/Documents), so dropped
// files and the Desktop/Documents/Downloads links map the same way. In "chosen folders" mode the
// folders above a chosen one are listing-only: they show just the way down to it.
//
// Access is decided on the canonical path (junctions, symlinks, 8.3 names and \\?\ forms
// resolved by opening the file), never on the URL, and the most specific chosen folder wins, so a
// junction can't lead out of a folder or from a read-write folder into a read-only one.
//
// Saved in runtime\config: share-mode ("all" | "folders") and share-folders (UTF-8 lines
// "rw C:\path" / "ro C:\path"); share-off still switches sharing off.
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace orchard::runtime {

enum class ShareMode { AllDrives, Folders, Off };

struct SharedFolder {
    std::wstring path;        // X:\... ; canonical once it went through SharePolicy / the API
    bool read_only = false;
};

struct ShareSettings {
    ShareMode mode = ShareMode::AllDrives;
    std::vector<SharedFolder> folders;
};

enum class ShareAccess {   // in increasing order
    Denied,      // not shared
    Listing,     // a folder above a chosen one: listed (only the way down), never read or written
    ReadOnly,
    ReadWrite,
};

// One %-decoded URL path segment that is a plain Windows file name: not "." / "..", no
// separators, ':' (alternate data streams), wildcards or control characters, no trailing dot or
// space (Windows drops them, so "a." would name "a"), no device names (NUL, CON, COM1 ...).
bool share_segment_ok(const std::string& segment);

// Case-insensitive "path is root or inside it", on a component boundary (C:\Share2 is not in
// C:\Share). Both sides X:\... without a trailing separator, except a drive root (X:\).
bool path_within(const std::wstring& path, const std::wstring& root);

// The final path of an existing file or folder, opened by handle: junctions, symlinks and
// short names resolved, as X:\... . Empty when it doesn't exist or isn't on a local drive letter.
std::wstring final_path_of(const std::wstring& path);
// Like final_path_of, for a name that may not exist yet: the deepest existing folder's final
// path plus the remaining (already validated) names.
std::wstring resolve_share_path(const std::wstring& path);

class SharePolicy {
public:
    SharePolicy() = default;                        // all drives, read-write
    // `hidden`: never shared in "chosen folders" mode, even inside a chosen folder (Orchard's own
    // folder, whose runtime\config holds these very settings).
    explicit SharePolicy(const ShareSettings& s, const std::vector<std::wstring>& hidden = {});

    ShareMode mode() const { return mode_; }
    // Access to `path` (X:\... built from validated URL segments). `resolved` receives the path
    // to work on: in "chosen folders" mode its folder canonical and its last name as given (a
    // link stays the link), for all drives `path` itself.
    ShareAccess access(const std::wstring& path, std::wstring* resolved = nullptr) const;
    // Names shown in a Listing folder (`resolved` from access()); L"" = the share root, which
    // lists drive letters. Folders that aren't there right now (a USB drive) aren't listed.
    std::vector<std::wstring> listing(const std::wstring& resolved) const;
    // A chosen or hidden folder is `resolved` itself or inside it: it can't be deleted, moved
    // away or replaced by a MOVE/COPY onto it.
    bool holds_protected(const std::wstring& resolved) const;
    // `resolved` is inside a hidden folder (Orchard's own): no lookups, cheap enough for listings.
    bool hidden(const std::wstring& resolved) const;
    // For drag and drop: the Windows path the share serves `path` at, empty when it isn't shared.
    std::wstring shared_path_of(const std::wstring& path) const;
    // Folder trees are copied without following junctions/symlinks in "chosen folders" mode: a
    // link inside a chosen folder must not copy what lies outside it into the share.
    bool follow_links() const { return mode_ == ShareMode::AllDrives; }

private:
    ShareAccess classify(const std::wstring& canonical) const;   // by the most specific chosen folder

    ShareMode mode_ = ShareMode::AllDrives;
    // Canonical when they existed at construction, else as saved (also canonical, from when
    // they were added): a USB drive plugged in later matches again without a rebuild.
    std::vector<SharedFolder> roots_;
    std::vector<std::wstring> hidden_;
};

// ---------------------------------------------------------------- settings

ShareSettings load_share_settings(const std::string& orchard_root);
bool save_share_settings(const std::string& orchard_root, const ShareSettings& s, std::string& error);
// {"enabled":..,"mode":"all|folders|off","folders":[{"path":..,"read_only":..,"available":..}],"mac_path":"~/Windows"}
std::string share_settings_json(const ShareSettings& s);
// A folder the user picked: must be on a local fixed/removable drive. Returns its canonical path.
bool validate_share_folder(const std::wstring& picked, std::wstring& canonical, std::string& error);

// The first-run choice, made once: when no sharing mode was ever saved, a new installation
// (macOS never set up: no runtime-ready.json, nor the copy a storage reset keeps) starts in
// "chosen folders" mode with `folders` (each validated; one that isn't available is skipped), and
// an existing one is pinned to all drives, as it always had. Either way share-mode is written, so
// this never runs again. Returns the mode chosen, or nothing when settings already existed.
enum class ShareDefault { None, NewInstallFolders, ExistingAllDrives };
ShareDefault apply_default_share_settings(const std::string& orchard_root, const std::vector<std::wstring>& folders);
// This user's Desktop, Documents and Downloads, where Windows keeps them (OneDrive included):
// the folders the Finder sidebar links in macOS point to.
std::vector<std::wstring> default_share_folders();
// True when `next` lets macOS see or change something `prev` didn't: a wider mode, or a folder
// that is new or no longer read-only, whatever the mode (the list takes effect once the mode
// is "chosen folders", so it must not change unnoticed meanwhile).
bool share_settings_widen(const ShareSettings& prev, const ShareSettings& next);

// ---------------------------------------------------------------- Orchard Manager API
//
// The runtime reaches the host's loopback (10.0.2.2), so these requests may come from macOS.
// Nothing here takes a folder path from the request to add, anything that widens access asks on
// the Windows desktop first, and the settings in memory (not the files, which a share could
// expose) are what a request is compared with.
//   GET  /api/share                    settings JSON, plus "pending" and "message"
//   POST /api/share                    "on" | "off" (kept for older clients)
//   POST /api/share/mode               "all" | "folders" | "off"
//   POST /api/share/folders/add        "ro" | "rw": opens the Windows folder picker
//   POST /api/share/folders/remove     the folder's path
//   POST /api/share/folders/access     "ro <path>" | "rw <path>"
// Requests that need a Windows dialog answer 202 {"pending":true} at once (the HTTP loop never
// waits on a person); the outcome shows in GET's "pending"/"message". One dialog at a time:
// another such request meanwhile gets 409 {"busy":true}.
class ShareController {
public:
    using Apply = std::function<void(const SharePolicy&, bool on)>;
    // Loads the saved settings and applies them. `hidden` adds to Orchard's own folder (orchard_root).
    // `async` = false runs dialogs inline (tests).
    ShareController(std::string orchard_root, Apply apply, std::function<std::wstring()> pick_folder,
                    std::function<bool(const std::string&)> confirm, std::vector<std::wstring> hidden = {},
                    bool async = true);
    ~ShareController();
    ShareController(const ShareController&) = delete;
    ShareController& operator=(const ShareController&) = delete;

    // True when `path` is one of the requests above; fills `status` and the JSON `body`.
    bool handle(const std::string& method, const std::string& path, const std::string& request_body, int& status,
                std::string& body);
    ShareSettings settings() const;
    bool pending() const;
    void wait_idle();   // until no dialog is open (tests, shutdown)

private:
    using Change = std::function<std::string(ShareSettings&)>;   // "" or an error
    std::string state_json_locked() const;
    bool commit_locked(const ShareSettings& next, std::string& error);
    void run_dialog(std::function<void()> job);

    std::string root_;
    Apply apply_;
    std::function<std::wstring()> pick_;
    std::function<bool(const std::string&)> confirm_;
    std::vector<std::wstring> hidden_;
    bool async_;
    mutable std::mutex mu_;
    ShareSettings current_;               // the last applied settings: the baseline
    ShareMode on_mode_ = ShareMode::AllDrives;   // what "on" brings back
    bool busy_ = false;
    std::string message_;                 // outcome of the last dialog ("" = done as asked)
    int last_status_ = 200;               // for inline dialogs
    std::string last_body_;
    std::thread worker_;
};

// The Windows dialogs behind ShareController (owned by Orchard Manager's window).
std::wstring pick_share_folder_dialog();
bool confirm_share_dialog(const std::string& question);
// Told when files dropped on a Mac app aren't in a chosen folder (they're copied instead).
void notify_not_shared(const std::vector<std::wstring>& paths);

} // namespace orchard::runtime
