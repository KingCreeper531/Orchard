#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace wsm::runtime {
// Select storage before any VM or download exists. Existing data is never moved or deleted.
// available_bytes replaces the destination drive's free space (tests; the real check needs ~60 GB).
bool select_runtime_storage(const std::filesystem::path& root,
                            const std::filesystem::path& destination, std::string& error,
                            std::optional<std::uintmax_t> available_bytes = std::nullopt);
std::filesystem::path runtime_storage_path(const std::filesystem::path& root);

// The folders select_runtime_storage may turn into junctions, relative to the WSM root.
inline constexpr const char* kStorageLinks[] = {"runtime/reims-ctl/vms", "runtime/reims-ctl/installers", "cache/tmp"};
inline constexpr const char* kStorageTargets[] = {"vms", "installers", "tmp"};

// A storage location on a drive that was removed, reformatted or renamed leaves junctions that
// point nowhere; every write through them fails, and wsmd used to crash at start (#148).
struct RuntimeStorageHealth {
    bool ok = true;
    bool drive_missing = false;                       // the target's drive isn't connected
    std::filesystem::path location;                   // the chosen storage folder, or the default
    std::vector<std::filesystem::path> unreachable;   // links (or the chosen folder) that can't be opened
    std::string message;                              // for the user; empty when ok
};
RuntimeStorageHealth check_runtime_storage(const std::filesystem::path& root);

// Replaces unreachable storage links with empty local folders, so WSM can set macOS up again.
// Removes only the links themselves: their targets, reachable links and real folders are never
// touched. Refuses while the storage is healthy.
bool reset_runtime_storage(const std::filesystem::path& root, std::string& error);

// The folder a junction points to (false for anything else, e.g. a symbolic link).
bool read_junction_target(const std::filesystem::path& link, std::filesystem::path& target);

// Deletes a file or folder tree without ever following a junction or symbolic link inside it:
// a link is removed as a link. True when nothing is left.
bool remove_tree_no_follow(const std::filesystem::path& path);

// Uninstall: deletes everything WSM keeps for this root (runtime, cache, logs, fs), including the
// vms/installers/tmp folders that its storage junctions point to - but only when a junction
// points exactly at <chosen storage folder>\<that name>; any other link is removed as a link and
// its target listed in kept. The chosen storage folder itself goes only if it ends up empty.
bool remove_runtime_data(const std::filesystem::path& root, std::vector<std::filesystem::path>& kept,
                         std::string& error);
}
