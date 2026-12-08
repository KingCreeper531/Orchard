#pragma once
#include <cstdint>
#include <string>
#include <vector>

// A restore point of macOS taken before Orchard updates itself, so Settings can offer
// "Restore macOS to before the last update".
//
// The disk is kept as an internal qcow2 snapshot of disk.qcow2 (qemu-img snapshot), which is
// instant and costs almost nothing at first. From then on every block macOS rewrites is stored
// twice, so the disk grows as macOS changes until the snapshot is removed or restored. Only one
// Orchard snapshot is kept: taking a new one deletes the previous one.
//
// Next to it, <vm dir>\pre-update\ holds copies of vm.toml, opencore.qcow2 (rebuilt whenever the
// graphics change, so it has to come back together with vm.toml), OVMF_VARS.fd and orchard-profile
// (the disk-controller trial state that pairs with vm.toml), plus snapshot.json with the versions.
//
// Compacting the disk (qemu-img convert) drops internal snapshots, and while a snapshot exists the
// old blocks stay allocated, so call remove_update_snapshot before compacting. If that is skipped,
// update_snapshot_info notices the snapshot is gone and reports none.
//
// Every call that changes something requires macOS to be stopped and refuses otherwise (qemu.pid
// naming a live qemu-system, or setup running). That check is not a lock: the caller must also
// make sure nothing starts the VM while one of these runs. They can take a while on a large
// disk and must not be interrupted (Quit Orchard terminates child processes, qemu-img included).
namespace orchard::runtime {

inline constexpr const char* kUpdateSnapshotName = "orchard-pre-update";

struct UpdateSnapshot {
    bool exists = false;
    std::string name;
    std::string from_version;
    std::string to_version;
    int64_t created_unix = 0;
};

// Where things are. update_snapshot_paths fills it from an Orchard root; tests point it elsewhere.
struct UpdateSnapshotPaths {
    std::string vm_dir;        // ...\runtime\reims-ctl\vms\wsm-default
    std::string qemu_img;      // the bundled qemu-img.exe
    std::string qemu_system;   // the qemu-system-x86_64.exe a live qemu.pid must name
    std::string setup_marker;  // runtime\config\setup-running; empty: not checked
    std::string log;           // runtime.log to append qemu-img's output to; empty: none
};
UpdateSnapshotPaths update_snapshot_paths(const std::string& root, const std::string& vm = "wsm-default");

// Reads snapshot.json, then confirms with qemu-img that the disk still has the snapshot (read
// only and with shared access, so it works while macOS runs). If qemu-img can't be run the
// metadata is trusted; restore checks again. It starts a process: don't call it on every poll.
UpdateSnapshot update_snapshot_info(const std::string& root);
UpdateSnapshot update_snapshot_info(const UpdateSnapshotPaths& paths);

// Deletes any previous Orchard snapshot, then takes a new one. macOS must be stopped.
bool create_update_snapshot(const std::string& root, const std::string& from_version,
                            const std::string& to_version, std::string& err);
bool create_update_snapshot(const UpdateSnapshotPaths& paths, const std::string& from_version,
                            const std::string& to_version, std::string& err);

// Puts the disk and the saved files back as they were when the snapshot was taken, discarding
// everything macOS changed since. macOS must be stopped. After a full success the snapshot and
// its folder are deleted, so the space they hold can be reused (the file itself only shrinks
// when compacted). Orchard itself is not downgraded.
bool restore_update_snapshot(const std::string& root, std::string& err);
bool restore_update_snapshot(const UpdateSnapshotPaths& paths, std::string& err);

// Deletes every Orchard snapshot (names orchard-... or wsm-...) and the saved files. Snapshots Orchard
// didn't make are never touched. Succeeds when there is nothing to remove. macOS must be stopped.
bool remove_update_snapshot(const std::string& root, std::string& err);
bool remove_update_snapshot(const UpdateSnapshotPaths& paths, std::string& err);

// Snapshot names in `qemu-img info --output=json` output, in order; false if it isn't that output.
bool parse_qcow2_snapshot_names(const std::string& info_json, std::vector<std::string>& names);
// orchard- (or wsm-, from before the rename) followed only by lowercase letters, digits and
// dashes: Orchard's own, and safe to put on a command line.
bool is_orchard_snapshot_name(const std::string& name);

} // namespace orchard::runtime
