#pragma once
#include <filesystem>
#include <system_error>

namespace orchard::runtime {
// Legacy installations use reims-ctl's shared registry. New installations get a registry
// under their own root, persisted by the directory so it survives the VM being created.
inline bool should_isolate_reims_registry(const std::filesystem::path& root) {
    std::error_code ec;
    const auto registry = root / "runtime" / "config" / "reims-ctl";
    if (std::filesystem::is_directory(registry, ec)) return true;
    // A runtime behind a storage junction to a missing drive is unknown, not absent (#148):
    // isolating now would hide it from its legacy registry once the drive is back.
    const auto vms = root / "runtime" / "reims-ctl" / "vms";
    const auto link = std::filesystem::symlink_status(vms, ec);
    if (!ec && std::filesystem::exists(link) && !std::filesystem::is_directory(link) &&
        !std::filesystem::is_directory(vms, ec)) return false;
    ec.clear();
    return !std::filesystem::exists(root / "runtime" / "reims-ctl" / "vms" / "wsm-default" / "vm.toml", ec) && !ec;
}
}
