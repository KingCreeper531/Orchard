#pragma once
// Automated, invisible macOS provisioning for Orchard.
//
// Apple offers no unattended install for non-Apple hardware, so the provisioner drives macOS
// Recovery itself over QMP (keyboard + screendump) inside a runtime whose window is parked
// off-screen. The user only ever sees the setup wizard's progress.
//
// Install target selection is by device identity, never by path guessing: the system disk is
// erased by identifier with a fixed volume name, and `installer`/`startosinstall` only run
// after `diskutil info` confirms that name is a mounted, writable volume. (Guessing
// /Volumes/Untitled is what made the old script install "at base path /" and fail with
// "can't create the folder //Install.XXXX".)
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace orchard::runtime {

enum class ProvState {
    Idle, Preparing, Downloading, CreatingRuntime, BootingRecovery, PreparingDisk,
    CopyingInstaller, Installing, FirstBoot, Finishing, Ready, Failed
};

struct ProvSnapshot {
    ProvState state = ProvState::Idle;
    double percent = 0;
    std::string title, detail, error;
};

struct ProvPlan {
    bool reuse_installer = false;
    bool whpx_ready = false;
    std::string whpx_problem;                // what to tell the user when !whpx_ready
    bool emulated = false;                   // arm64 PC (or REIMS_ACCEL=tcg): macOS runs emulated, slower
    std::string installer_path, macos_name = "macOS Tahoe";
    uint64_t download_bytes = 0, disk_needed_bytes = 0, free_bytes = 0;
    std::string drive;
    std::string drive_kind;                  // "nvme", "ssd", "hdd", "usb" or "" (unknown)
    std::string fast_drive, fast_drive_kind;  // a faster drive with room for setup, if the chosen one is slow
    uint64_t fast_drive_free = 0;
    int minutes = 45;
};

class Provisioner {
public:
    explicit Provisioner(std::string orchard_root);
    ~Provisioner();

    ProvPlan plan() const;                        // discovery: reusable installers, space, sizes
    // Every check setup makes before downloading, as a JSON array for the wizard (setup_checks.hpp).
    // Slower than plan(): it also probes the GPU, so it isn't part of plan().
    std::string checks_json(const ProvPlan& plan) const;
    bool begin(bool license_accepted, std::string& err);
    ProvSnapshot snapshot() const;
    std::string to_json() const;
    bool busy() const { return running_.load(); }
    // Runs only the first-boot setup (Orchard's user, SSH key, auto-login, sudo) against an installed
    // runtime, in the background: repairs a runtime Orchard can't log in to, and tests the step on a
    // copy (vm/ssh_port of that copy). Progress and result come through snapshot().
    bool repair_first_boot(const std::string& vm, int ssh_port, std::string& err);

private:
    void run();
    void set(ProvState s, double pct, const std::string& title, const std::string& detail = {});
    void fail(const std::string& why);
    bool step_create_runtime();
    bool step_boot_recovery(bool* setup_detected = nullptr);
    bool step_install();
    bool step_wait_first_boot();
    bool step_first_boot_setup();   // user, SSH, auto-login, sudo: from the disk's own Recovery
    bool step_finish();

    // first-boot setup helpers
    bool make_payload(std::string& dir, std::string& err);
    bool boot_into_recovery();      // OpenCore Cmd+R hotkey, then Terminal (Shift+Cmd+T)
    bool restart_vm();              // power off, wait for QEMU to be gone, start (retried)
    struct SetupLock {              // runtime\config\setup-running while setup drives the VM
        explicit SetupLock(const std::string& root);
        ~SetupLock();
        std::string path_;
    };
    bool ssh_ok(uint32_t timeout_ms, bool require_desktop = true) const;
    bool ssh_signin_status(uint32_t timeout_ms, std::string& summary) const;
    bool request_guest_restart() const;
    bool skip_setup_assistant_via_ssh() const;
    void apply_install_io_profile();
    // Compatibility graphics: this PC's graphics card is below Vulkan 1.3, which reims-vgpu needs.
    // With software Metal (software_metal.hpp) macOS keeps reims-vgpu on Mesa's lavapipe: Metal
    // drawn by the processor. Without its files, or if the translator refuses lavapipe, macOS
    // runs on QEMU's VMware SVGA instead (no GPU acceleration: slower, no Metal apps).
    bool compat_graphics_ = false;
    bool software_metal_ = false;
    bool fall_back_from_software_metal(const std::string& why);
    std::string display_args() const;   // " -display none" on VMware SVGA (QEMU's own window otherwise)
    bool wait_for_first_sign_in();
    bool click_blue_button(int* clicked_step = nullptr); // Apple's first-run "Get Started"/"Continue", if on screen

    // helpers
    int reims(const std::string& args, std::string* out = nullptr) const;
    bool vm_running() const;
    uint64_t runtime_free_bytes() const;
    bool out_of_space(uint64_t reserve_bytes);
    bool recover_paused_setup_vm();
    bool screen_dump(std::vector<uint8_t>& rgb, int& w, int& h) const;
    double screen_fraction_nonblack() const;
    bool open_recovery_terminal();
    bool terminal_visible() const;                // Terminal's window is on the guest screen
    bool guest_shell(const std::string& cmd, const std::string& failure_log = {}); // types into Recovery Terminal
    bool wait_for_marker(const std::string& marker_file, int timeout_s, const std::function<void(int)>& tick);
    uint64_t disk_bytes() const;
public:
    const std::string& vm_dir() const { return vm_dir_; }
    void log(const std::string& line) const;
private:

    std::string root_, vm_dir_, reims_ctl_, qemu_img_, share_dir_;
    std::string vm_ = "wsm-default";
    int ssh_port_ = 2222;
    int setup_crash_restarts_ = 0;
    // How many times longer setup's waits are: 4 where the runtime is emulated (arm64 PCs, TCG),
    // which boots and installs macOS several times slower than WHPX; 1 otherwise.
    int slow_ = 1;
    mutable std::mutex mu_;
    mutable ProvSnapshot snap_;
    std::atomic<bool> running_{false};
    std::thread worker_;
};

const char* prov_state_name(ProvState s);

} // namespace orchard::runtime
