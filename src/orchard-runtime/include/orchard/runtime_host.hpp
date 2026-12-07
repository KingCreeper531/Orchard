#pragma once
// RuntimeHost — the single owner of the macOS runtime's lifecycle.
//
// Every start and stop goes through reims-ctl, so there is exactly one definition of the
// runtime (vm.toml) and one QEMU command line. (The older VmManager built a second, different
// command line; two launch paths let a second runtime start on the same disk.)
//
// Fast app start. A full RAM snapshot (QMP savevm/loadvm) is not available: the GPU device,
// reims-graphics-pci, registers a migration blocker because its state lives in the host GPU.
// So Orchard keeps the runtime warm instead:
//   - Running: an app is open.
//   - Paused (QMP "stop"): no app open; vCPUs stop, so no CPU is used. Resume is instant.
//   - Off: after a longer idle period, the runtime shuts down cleanly and its memory is freed.
//     The next app start boots macOS (cold start).
#include <cstdint>
#include <mutex>
#include <string>

namespace orchard::runtime {

enum class RtState { NotInstalled, Off, Starting, Running, Paused, Stopping };

struct RtStatus {
    RtState state = RtState::Off;
    uint32_t pid = 0;
    uint64_t working_set_mb = 0;
    bool qmp_reachable = false;
};

class RuntimeHost {
public:
    explicit RuntimeHost(std::string orchard_root, std::string vm = "wsm-default");

    RtStatus status() const;
    // Running afterwards (resumes a paused runtime or boots one). Returns ms taken.
    bool ensure_running(std::string& err, uint64_t* took_ms = nullptr);
    bool pause(std::string& err);
    bool resume(std::string& err);
    bool shutdown(std::string& err);           // graceful, falls back to power-off after timeout
    // Runtime stopped: rewrites its disk image without the free space (and compressed), which
    // takes a 128 GB-sized image of ~25 GB of data down to roughly 10 GB. Minutes; keeps the
    // old file until the new one is complete and checked.
    bool compact(std::string& err, uint64_t* before_bytes = nullptr, uint64_t* after_bytes = nullptr);
    // Orchard's QEMU profile for this runtime ("1", "2-trial", "2", "2-ahci"; see apply_profile).
    std::string profile_state() const;
    // After a boot on a trial profile: keep it when macOS came up, else go back to SATA.
    void confirm_disk_profile(bool came_up);
    bool qmp(const std::string& json, std::string& resp, uint32_t timeout_ms = 3000) const;
    std::string vm_dir() const { return vm_dir_; }
    // Settings > Resources: CPU cores and memory for the runtime, from vm.toml.
    void resources(int& cpus, uint64_t& memory_mib) const;
    // Saves new values; they apply at the runtime's next start.
    bool set_resources(int cpus, uint64_t memory_mib, std::string& err);
    std::string qmp_socket() const { return vm_dir_ + "\\qmp.sock"; }
    // Paused runtime only: asks Windows to take QEMU's memory back (EmptyWorkingSet). macOS's
    // pages go to the page file and come back as it resumes, in seconds rather than a cold boot.
    bool trim_memory(uint64_t* before_mb = nullptr, uint64_t* after_mb = nullptr, bool paused_only = true);

private:
    int reims(const std::string& args, std::string* out = nullptr) const;
    void apply_profile();          // once per runtime: Orchard's QEMU options (VNC frames, zero detection)
    bool apply_graphics(const std::string& toml);          // software Metal on cards below Vulkan 1.3
    bool fall_back_to_svga(const std::string& start_output); // ... and VMware SVGA if it is refused
    void keep_update_snapshot();   // restore point at the first boot after an Orchard update
    // Moves the SSH forward to a free port when another program holds the configured one.
    void ensure_free_ssh_port();
    uint32_t pid() const;

    std::string root_, vm_, vm_dir_, reims_ctl_;
    mutable std::mutex mu_;
};

const char* rt_state_name(RtState s);

} // namespace orchard::runtime
