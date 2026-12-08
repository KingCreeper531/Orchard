#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace orchard::runtime {
// Select storage before any VM or download exists. Existing data is never moved or deleted.
// available_bytes replaces the destination drive's free space (tests; the real check needs ~60 GB).
bool select_runtime_storage(const std::filesystem::path& root,
                            const std::filesystem::path& destination, std::string& error,
                            std::optional<std::uintmax_t> available_bytes = std::nullopt);
std::filesystem::path runtime_storage_path(const std::filesystem::path& root);

// The folders select_runtime_storage may turn into junctions, relative to the Orchard root.
inline constexpr const char* kStorageLinks[] = {"runtime/reims-ctl/vms", "runtime/reims-ctl/installers", "cache/tmp"};
inline constexpr const char* kStorageTargets[] = {"vms", "installers", "tmp"};

// A storage location on a drive that was removed, reformatted or renamed leaves junctions that
// point nowhere; every write through them fails, and orchardd used to crash at start (#148).
// Why a storage folder can't be opened. Only NotFound means the folders are really gone: a
// BitLocker-locked, not-yet-mounted or permission-denied drive still holds an intact runtime, and
// resetting would cut Orchard off from it.
enum class StorageTarget {
    Found,             // opens (the link itself is what's broken)
    NotFound,          // the drive is readable and the folder isn't there
    Unreadable,        // the folder is there but can't be opened (e.g. access denied)
    DriveUnavailable,  // the drive letter exists but can't be read: locked, not ready, offline share
    DriveMissing,      // no such drive letter
};
StorageTarget probe_storage_target(const std::filesystem::path& target);

// LinksBlocked: the storage is fine, but this process may not follow its links. Windows'
// RedirectionGuard (error 448, ERROR_UNTRUSTED_MOUNT_POINT) refuses junctions a non-elevated
// process made, and a process inherits it from whatever started it, such as an installer. A reset
// would cut Orchard off from an intact runtime; restarting Orchard normally is the fix.
enum class StorageProblem { None, DriveMissing, DriveUnavailable, FoldersMissing, LinksBlocked };
// "", "drive_missing", "drive_unavailable", "folders_missing", "links_blocked"
const char* storage_problem_id(StorageProblem problem);

struct RuntimeStorageHealth {
    bool ok = true;
    StorageProblem problem = StorageProblem::None;
    bool drive_missing = false;                       // problem == DriveMissing
    bool retry_first = false;                         // the drive may come back: suggest Check again before a reset
    std::filesystem::path location;                   // the chosen storage folder, or the default
    std::vector<std::filesystem::path> unreachable;   // links (or the chosen folder) that can't be opened
    std::string message;                              // for the user; empty when ok
};
// probe replaces probe_storage_target (tests inject drive states).
RuntimeStorageHealth check_runtime_storage(const std::filesystem::path& root,
    const std::function<StorageTarget(const std::filesystem::path&)>& probe = {});

// Replaces unreachable storage links with empty local folders, so Orchard can set macOS up again.
// Removes only the links themselves: their targets, reachable links and real folders are never
// touched. Refuses while the storage is healthy, and while this process can't follow its links.
bool reset_runtime_storage(const std::filesystem::path& root, std::string& error);

// The folder a junction points to (false for anything else, e.g. a symbolic link).
bool read_junction_target(const std::filesystem::path& link, std::filesystem::path& target);

// Deletes a file or folder tree without ever following a junction or symbolic link inside it:
// a link is removed as a link. True when nothing is left.
bool remove_tree_no_follow(const std::filesystem::path& path);

// Uninstall: deletes everything Orchard keeps for this root (runtime, cache, logs, fs), including the
// vms/installers/tmp folders that its storage junctions point to - but only when a junction
// points exactly at <chosen storage folder>\<that name>; any other link is removed as a link and
// its target listed in kept. The chosen storage folder itself goes only if it ends up empty.
bool remove_runtime_data(const std::filesystem::path& root, std::vector<std::filesystem::path>& kept,
                         std::string& error);

// A path from GetFinalPathNameByHandle without its "\\?\" prefix: "\\?\D:\x" -> "D:\x" and
// "\\?\UNC\server\share" -> "\\server\share". Anything else is returned as it is.
std::string strip_extended_path_prefix(const std::string& path);
}
