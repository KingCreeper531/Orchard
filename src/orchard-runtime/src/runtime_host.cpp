#include "orchard/child_processes.hpp"
#include "orchard/runtime_host.hpp"
#include "orchard/qmp_unix.hpp"
#include "orchard/qemu_extra_args.hpp"
#include "orchard/process_identity.hpp"
#include "orchard/vm_health.hpp"
#include "orchard/ssh_port.hpp"
#include "orchard/software_metal.hpp"
#include "orchard/host_probe.hpp"
#include "orchard/update_snapshot.hpp"
#include "orchard/version.hpp"

#include <windows.h>
#include <psapi.h>

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace fs = std::filesystem;

namespace orchard::runtime {

const char* rt_state_name(RtState s) {
    switch (s) {
        case RtState::NotInstalled: return "not_installed";
        case RtState::Off: return "stopped";
        case RtState::Starting: return "starting";
        case RtState::Running: return "ready";
        case RtState::Paused: return "paused";
        case RtState::Stopping: return "stopping";
    }
    return "unknown";
}

RuntimeHost::RuntimeHost(std::string root, std::string vm) : root_(std::move(root)), vm_(std::move(vm)) {
    vm_dir_ = root_ + "\\runtime\\reims-ctl\\vms\\" + vm_;
    reims_ctl_ = root_ + "\\cache\\cargo\\bin\\reims-ctl.exe";
}

int RuntimeHost::reims(const std::string& args, std::string* out) const {
    SetEnvironmentVariableA("XDG_DATA_HOME", (root_ + "\\runtime").c_str());
    SetEnvironmentVariableA("XDG_CACHE_HOME", (root_ + "\\cache").c_str());
    std::string cmd = "\"" + reims_ctl_ + "\" " + args;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    CreatePipe(&rd, &wr, &sa, 0);
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    HANDLE nul = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = nul;   // never wait on an input nobody gives
    PROCESS_INFORMATION pi{};
    std::vector<char> buf(cmd.begin(), cmd.end()); buf.push_back(0);
    BOOL started = orchard::runtime::create_owned_process_a(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, root_.c_str(), &si, &pi);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!started) {
        CloseHandle(rd); CloseHandle(wr); return -1;
    }
    CloseHandle(wr);
    std::string acc; char chunk[2048]; DWORD n = 0;
    while (ReadFile(rd, chunk, sizeof(chunk), &n, nullptr) && n) acc.append(chunk, n);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    std::ofstream(root_ + "\\logs\\runtime.log", std::ios::app) << "reims-ctl " << args << " -> " << code << "\n" << acc << "\n";
    if (out) *out = acc;
    return static_cast<int>(code);
}

uint32_t RuntimeHost::pid() const {
    std::ifstream f(vm_dir_ + "\\qemu.pid");
    uint32_t p = 0;
    if (!(f >> p) || !p) return 0;
    return process_runs_executable(p, root_ + "\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-system-x86_64.exe") ? p : 0;
}

bool RuntimeHost::qmp(const std::string& json, std::string& resp, uint32_t timeout_ms) const {
    return orchard::core::QmpUnixClient(qmp_socket()).execute(json, resp, timeout_ms);
}

RtStatus RuntimeHost::status() const {
    RtStatus s;
    // vms may be a junction to a drive that is gone or locked: unreachable reads as not installed,
    // rather than an exception that ends orchardd (#148).
    std::error_code ec;
    if (!fs::exists(vm_dir_ + "\\vm.toml", ec)) { s.state = RtState::NotInstalled; return s; }
    s.pid = pid();
    if (!s.pid) { s.state = RtState::Off; return s; }
    std::string r;
    s.qmp_reachable = qmp("{\"execute\":\"query-status\"}", r, 1500);
    if (!s.qmp_reachable) s.state = RtState::Starting;
    else if (r.find("\"running\": true") != std::string::npos || r.find("\"running\":true") != std::string::npos) s.state = RtState::Running;
    else if (r.find("\"paused\"") != std::string::npos) s.state = RtState::Paused;
    else if (r.find("shutdown") != std::string::npos) s.state = RtState::Stopping;
    else s.state = RtState::Starting;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, s.pid);
    if (h) {
        PROCESS_MEMORY_COUNTERS pmc{}; pmc.cb = sizeof(pmc);
        if (GetProcessMemoryInfo(h, &pmc, sizeof(pmc))) s.working_set_mb = pmc.WorkingSetSize >> 20;
        CloseHandle(h);
    }
    return s;
}

bool RuntimeHost::pause(std::string& err) {
    std::lock_guard<std::mutex> l(mu_);
    std::string r;
    if (!qmp("{\"execute\":\"stop\"}", r)) { err = "The runtime isn't running."; return false; }
    return true;
}

bool RuntimeHost::resume(std::string& err) {
    std::lock_guard<std::mutex> l(mu_);
    std::string r;
    if (!qmp("{\"execute\":\"cont\"}", r)) { err = "The runtime isn't running."; return false; }
    return true;
}

bool RuntimeHost::ensure_running(std::string& err, uint64_t* took_ms) {
    auto t0 = std::chrono::steady_clock::now();
    auto done = [&] {
        if (took_ms) *took_ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
        return true;
    };
    auto st = status();
    if (st.state == RtState::NotInstalled) { err = "The macOS runtime isn't installed."; return false; }
    // Setup drives the runtime itself (stops, boots Recovery, restarts): never start it alongside
    // (two QEMUs on one disk) or change its options meanwhile.
    if (std::filesystem::exists(root_ + "\\runtime\\config\\setup-running")) { err = "macOS is still being set up."; return false; }
    if (st.state == RtState::Running || st.state == RtState::Starting) return done();
    if (st.state == RtState::Paused) {
        if (!resume(err)) return false;
        Sleep(250);
        if (status().state != RtState::Paused) return done();
        std::ifstream log_file(vm_dir_ + "\\qemu.log", std::ios::binary | std::ios::ate);
        std::string tail;
        if (log_file) {
            const auto end = log_file.tellg();
            log_file.seekg(end > std::streamoff(8192) ? end - std::streamoff(8192) : std::streampos(0));
            tail.assign(std::istreambuf_iterator<char>(log_file), {});
        }
        if (tail.find("WHPX: Unexpected VP exit code 4") == std::string::npos) {
            err = "The macOS runtime remains paused. Save a diagnostic report in Settings.";
            return false;
        }
        std::lock_guard<std::mutex> l(mu_);
        if (reims("stop " + vm_ + " --force") != 0 || reims("start " + vm_) != 0) {
            err = "The stopped macOS runtime couldn't be restarted."; return false;
        }
        return done();
    }
    std::lock_guard<std::mutex> l(mu_);
    // A PID may now belong to another program. Preserve its file for diagnostics, and
    // never let a stale PID prevent startup or cause an unrelated process to be stopped.
    std::error_code pid_ec;
    if (!pid() && fs::exists(vm_dir_ + "\\qemu.pid", pid_ec)) {
        std::string reply;
        if (qmp("{\"execute\":\"query-status\"}", reply, 500)) {
            err = "The runtime process identity couldn't be verified. Save a diagnostic report."; return false;
        }
        std::error_code ec;
        fs::rename(vm_dir_ + "\\qemu.pid", vm_dir_ + "\\qemu.pid.stale-" + std::to_string(GetTickCount64()), ec);
        if (ec) { err = "Orchard couldn't preserve the stale runtime process record."; return false; }
    }
    keep_update_snapshot();   // before apply_profile: the restore point is how the last version left it
    apply_profile();
    ensure_free_ssh_port();
    std::string out;
    int rc = reims("start " + vm_, &out);
    if (rc != 0 && fall_back_to_svga(out)) { out.clear(); rc = reims("start " + vm_, &out); }
    if (rc != 0) { err = "The macOS runtime didn't start."; return false; }
    return done();
}

void RuntimeHost::resources(int& cpus, uint64_t& memory_mib) const {
    cpus = 4; memory_mib = 5120;
    std::ifstream toml(vm_dir_ + "\\vm.toml");
    for (std::string line; std::getline(toml, line);) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        key.erase(0, key.find_first_not_of(" \t"));
        key.erase(key.find_last_not_of(" \t") + 1);
        const long long v = std::atoll(line.c_str() + eq + 1);
        if (key == "cpus" && v > 0 && v <= 64) cpus = static_cast<int>(v);
        if (key == "memory_mib" && v >= 1024) memory_mib = static_cast<uint64_t>(v);
    }
}

bool RuntimeHost::set_resources(int cpus, uint64_t memory_mib, std::string& err) {
    std::error_code ec;
    if (!fs::exists(vm_dir_ + "\\vm.toml", ec)) { err = "The macOS runtime isn't installed."; return false; }
    if (fs::exists(root_ + "\\runtime\\config\\setup-running")) { err = "macOS is still being set up."; return false; }
    std::lock_guard<std::mutex> l(mu_);
    if (reims("set " + vm_ + " --cpus " + std::to_string(cpus) + " --memory " + std::to_string(memory_mib) + "M") != 0) {
        err = "Orchard couldn't save the runtime's resources."; return false;
    }
    return true;
}

void RuntimeHost::ensure_free_ssh_port() {
    // Only while the runtime is off: QEMU itself holds the port while it runs.
    if (pid()) return;
    const int current = runtime_ssh_port(root_, vm_);
    if (tcp_port_free(current)) return;
    const int next = pick_free_ssh_port(current);
    if (next <= 0 || next == current) return;
    if (reims("set " + vm_ + " --ssh-port " + std::to_string(next)) == 0)
        std::ofstream(root_ + "\\logs\\runtime.log", std::ios::app)
            << "SSH port " << current << " is used by another program; the runtime now uses " << next << "\n";
}

// The installed runtime's graphics for this PC (software_metal.hpp). Returns whether vm.toml changed.
//  - VMware SVGA (0.3.1-beta1's compatibility graphics, set only for a card below Vulkan 1.3) moves
//    to reims-vgpu on lavapipe, where this install has the files: macOS gains Metal.
//  - lavapipe at another install's path is pointed at this one's.
//  - lavapipe on a PC whose card now has Vulkan 1.3 goes back to the card.
//  - Settings > Graphics (graphics-mode) can ask for the card, software Metal or basic graphics;
//    a choice this PC can't do is treated as Auto. "Leave room for Windows" caps lavapipe's threads.
bool RuntimeHost::apply_graphics(const std::string& toml) {
    auto note = [this](const std::string& m) { std::ofstream(root_ + "\\logs\\runtime.log", std::ios::app) << m << "\n"; };
    const GraphicsMode mode = read_graphics_mode(root_);
    const Graphics current = toml_graphics(toml);
    const bool software_ok = software_metal_available(root_);
    const bool refused = std::filesystem::exists(software_metal_refused_file(root_));
    // The card is probed only when the answer matters: Auto on the card stays on it.
    std::string card_name;
    bool card_ok = false;
    if (mode != GraphicsMode::Auto || current != Graphics::Card) {
        const auto gpu = orchard::core::probe_primary_gpu();
        card_name = gpu.name;
        card_ok = gpu.vulkan_supported &&
            (gpu.vulkan_api_major > 1 || (gpu.vulkan_api_major == 1 && gpu.vulkan_api_minor >= 3));
    }
    const Graphics want = wanted_graphics(mode, current, card_ok, software_ok, refused);
    const std::string why = std::string(" (Settings > Graphics: ") + graphics_mode_name(mode) + ")";
    if (want != current) {
        std::string args;
        if (want == Graphics::Basic) args = " --graphics vmware-svga" + software_metal_clear_args();
        else if (want == Graphics::Card) args = (current == Graphics::Basic ? " --graphics reims-vgpu" : "") + software_metal_clear_args();
        else args = (current == Graphics::Basic ? " --graphics reims-vgpu" : "") + software_metal_set_args(root_);
        if (want == Graphics::Software && std::filesystem::exists(software_metal_limit_file(root_)))
            args += " --env LP_NUM_THREADS=" + std::to_string(software_metal_thread_cap(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)));
        const int rc = reims("set " + vm_ + args);
        note(std::string("Graphics ") + graphics_name(current) + " -> " + graphics_name(want) + why +
             (card_name.empty() ? "" : "; card: " + card_name + (card_ok ? " (Vulkan 1.3)" : " (below Vulkan 1.3)")) +
             ": reims-ctl set -> " + std::to_string(rc));
        return true;
    }
    if (want != Graphics::Software) return false;
    std::string args;
    if (!toml_uses_software_metal_at(toml, root_) && software_ok) args += software_metal_set_args(root_);
    // The processor limit, kept in step with Settings.
    const std::string threads = std::filesystem::exists(software_metal_limit_file(root_))
        ? std::to_string(software_metal_thread_cap(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS))) : std::string();
    if (toml_env_value(toml, "LP_NUM_THREADS") != threads) args += " --env LP_NUM_THREADS=" + threads;
    if (args.empty()) return false;
    const int rc = reims("set " + vm_ + args);
    note("software Metal settings (this installation's files, processor limit " + (threads.empty() ? std::string("off") : threads) +
         "): reims-ctl set -> " + std::to_string(rc));
    return true;
}

// Settings > Updates > Restore point. At the first boot after Orchard's version changed (the
// installer only runs while macOS is stopped), a qcow2 snapshot of macOS's disk plus its vm.toml
// and firmware files is taken before the new version touches anything (update_snapshot.hpp).
// It costs disk space as macOS changes, so it goes after 14 days. Called with mu_ held, runtime off.
void RuntimeHost::keep_update_snapshot() {
    namespace fs = std::filesystem;
    auto note = [this](const std::string& m) { std::ofstream(root_ + "\\logs\\runtime.log", std::ios::app) << m << "\n"; };
    if (!fs::exists(root_ + "\\runtime\\config\\runtime-ready.json") || fs::exists(root_ + "\\runtime\\config\\setup-running")) return;
    const std::string mark = root_ + "\\runtime\\config\\last-run-version";
    std::string last;
    { std::ifstream f(mark); std::getline(f, last); }
    while (!last.empty() && (last.back() == '\r' || last.back() == ' ')) last.pop_back();
    const std::string now = orchard::kOrchardVersion;
    if (last != now) {
        // No mark: an installation from before 0.3.2, which wrote none; it was some earlier version.
        std::string err;
        const bool ok = create_update_snapshot(root_, last.empty() ? "an earlier version" : last, now, err);
        note(std::string("Restore point before Orchard ") + now + (ok ? " taken" : " not taken: " + err));
        std::ofstream(mark, std::ios::trunc) << now << "\n";   // once, taken or not
        return;
    }
    // Older than 14 days: removed. Read from its own file first, so a normal boot runs no qemu-img.
    std::ifstream meta(vm_dir_ + "\\pre-update\\snapshot.json");
    if (!meta) return;
    const std::string text{std::istreambuf_iterator<char>(meta), std::istreambuf_iterator<char>()};
    meta.close();
    const size_t at = text.find("\"created_unix\":");
    const long long created = at == std::string::npos ? 0 : std::atoll(text.c_str() + at + 15);
    if (created > 0 && std::time(nullptr) - created > 14LL * 24 * 3600) {
        std::string err;
        const bool ok = remove_update_snapshot(root_, err);
        note(std::string("Restore point from before the last update is 14 days old: ") + (ok ? "removed" : "not removed: " + err));
    }
}

bool RuntimeHost::trim_memory(uint64_t* before_mb, uint64_t* after_mb, bool paused_only) {
    std::lock_guard<std::mutex> l(mu_);
    std::string r;
    // A paused runtime, or (paused_only false) a running one just after it started: booting fills
    // all of macOS's memory, which macOS then leaves alone. Measured on a 16 GB PC: 5.4 GB after
    // the start; trimmed and running with no app open, it took back 1.6 GB in 3 minutes and stayed
    // under 1.9 GB 3 minutes later, and Console opened in 1.7 s.
    if (!qmp("{\"execute\":\"query-status\"}", r, 2000)) return false;
    const bool paused = r.find("\"paused\"") != std::string::npos &&
        r.find("\"running\": true") == std::string::npos && r.find("\"running\":true") == std::string::npos;
    if (paused_only && !paused) return false;
    const uint32_t p = pid();   // verified to be this install's QEMU
    if (!p) return false;
    HANDLE h = OpenProcess(PROCESS_SET_QUOTA | PROCESS_QUERY_INFORMATION, FALSE, p);
    if (!h) return false;
    PROCESS_MEMORY_COUNTERS pmc{};
    if (before_mb && GetProcessMemoryInfo(h, &pmc, sizeof(pmc))) *before_mb = pmc.WorkingSetSize >> 20;
    const bool ok = EmptyWorkingSet(h) != 0;
    if (after_mb && GetProcessMemoryInfo(h, &pmc, sizeof(pmc))) *after_mb = pmc.WorkingSetSize >> 20;
    CloseHandle(h);
    return ok;
}

// The Metal translator refused lavapipe at start (an old Vulkan loader that skips the layer, say):
// macOS goes on with VMware SVGA, without Metal, rather than not starting at all.
bool RuntimeHost::fall_back_to_svga(const std::string& start_output) {
    std::string toml;
    {
        std::ifstream f(vm_dir_ + "\\vm.toml");
        toml.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    if (!toml_uses_software_metal(toml) || !metal_device_refused(start_output)) return false;
    // Remembered, so later starts don't move it back onto lavapipe (each move rebuilds OpenCore).
    std::ofstream(software_metal_refused_file(root_)) << start_output.substr(0, 400) << "\n";
    // A Settings choice of software Metal goes back to Auto, which the marker keeps on basic
    // graphics; else every start would try lavapipe again. Settings shows it was refused.
    if (read_graphics_mode(root_) == GraphicsMode::Software) write_graphics_mode(root_, GraphicsMode::Auto);
    const int rc = reims("set " + vm_ + " --graphics vmware-svga" + software_metal_clear_args());
    std::ofstream(root_ + "\\logs\\runtime.log", std::ios::app)
        << "The Metal translator refused the software driver; compatibility graphics (VMware SVGA) instead: reims-ctl set -> " << rc << "\n";
    if (rc != 0) return false;
    apply_profile();   // its -display none
    return true;
}

void RuntimeHost::apply_profile() {
    // v1: frames pushed by QEMU's VNC server (key -> pixel ~46 ms instead of ~580 ms with
    // screendumps), and zero writes stored as nothing (so the image can shrink). Before this was
    // set here it existed only on the machine it was measured on.
    // v2: the installed system disk on virtio-blk instead of emulated SATA (AHCI is slow under
    // WHPX; boot 60 s -> 47 s). Tried once: "2-trial" until macOS is seen up on it
    // (confirm_disk_profile), "2-ahci" when it wasn't and SATA was put back.
    const std::string mark = vm_dir_ + "\\orchard-profile";
    std::string all;
    {
        std::ifstream toml(vm_dir_ + "\\vm.toml");   // closed before reims-ctl rewrites it
        all.assign(std::istreambuf_iterator<char>(toml), std::istreambuf_iterator<char>());
    }
    // Always, once installed: no window for macOS's screen (setup leaves it on; it showed the
    // Apple logo and progress bar at every boot).
    if (std::filesystem::exists(root_ + "\\runtime\\config\\runtime-ready.json") &&
        all.find("REIMS_VGPU_WINDOW = \"0\"") == std::string::npos)
        reims("set " + vm_ + " --env REIMS_VGPU_WINDOW=0");
    if (std::filesystem::exists(root_ + "\\runtime\\config\\runtime-ready.json") && apply_graphics(all)) {
        std::ifstream toml(vm_dir_ + "\\vm.toml");
        all.assign(std::istreambuf_iterator<char>(toml), std::istreambuf_iterator<char>());
    }
    // Orchard's QEMU options, checked against vm.toml itself (setup replaces the extra args, so a
    // marker file could claim options that are gone): frames pushed by QEMU's VNC server, zero
    // writes stored as nothing (so the image can shrink), and two QMP sockets of Orchard's own,
    // held open for input and frame capture (QEMU serves one client per QMP socket).
    std::string d = vm_dir_;
    for (auto& c : d) if (c == '\\') c = '/';
    // Compatibility graphics (VMware SVGA, set up on PCs whose card is below Vulkan 1.3) shows
    // macOS in QEMU's own window; a later -display none hides it (QEMU keeps the last).
    const bool svga = all.find("graphics = \"vmware-svga\"") != std::string::npos;
    if (all.find("unix:" + d + "/orchard-cap.sock") == std::string::npos ||
        all.find("l2-cache-size=32M") == std::string::npos ||
        svga != (all.find("\"-display\"") != std::string::npos)) {   // VMware SVGA's -display none, or one left from it
        reims("set " + vm_ + " --extra-args \"-vnc 127.0.0.1:15,display=gfx -set drive.disk.detect-zeroes=on -set drive.disk.l2-cache-size=32M"
              " -qmp " + qemu_extra_arg("unix:" + qemu_option_path(d) + "/orchard-in.sock,server=on,wait=off") +
              " -qmp " + qemu_extra_arg("unix:" + qemu_option_path(d) + "/orchard-cap.sock,server=on,wait=off") +
              (svga ? " -display none" : "") + "\"");
    }
    std::string v = profile_state();
    if (v.empty() || v == "0") {
        v = "1";
        std::ofstream(mark, std::ios::trunc) << v << "\n";
    }
    // Only once macOS is installed (setup ejects the installer first, as reims-ctl requires).
    if (v == "1" && std::filesystem::exists(root_ + "\\runtime\\config\\runtime-ready.json") &&
        reims("set " + vm_ + " --disk-controller virtio") == 0)
        std::ofstream(mark, std::ios::trunc) << "2-trial\n";
}

std::string RuntimeHost::profile_state() const {
    std::ifstream in(vm_dir_ + "\\orchard-profile");
    std::string v;
    std::getline(in, v);
    while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
    return v;
}

void RuntimeHost::confirm_disk_profile(bool came_up) {
    if (profile_state() != "2-trial") return;
    const std::string mark = vm_dir_ + "\\orchard-profile";
    if (came_up) { std::ofstream(mark, std::ios::trunc) << "2\n"; return; }
    // macOS didn't come up on virtio: back to SATA for good, and start again.
    std::string e;
    {
        std::lock_guard<std::mutex> l(mu_);
        reims("stop " + vm_ + " --force");
        reims("set " + vm_ + " --disk-controller ahci");
        std::ofstream(mark, std::ios::trunc) << "2-ahci\n";
    }
    ensure_running(e);
}

bool RuntimeHost::compact(std::string& err, uint64_t* before_bytes, uint64_t* after_bytes) {
    namespace fs = std::filesystem;
    std::lock_guard<std::mutex> l(mu_);
    if (pid()) { err = "The runtime must be stopped first."; return false; }
    // Compacting drops qcow2's internal snapshots, and one would keep its old blocks allocated:
    // the restore point from before the last update goes first (Settings says so).
    {
        std::string serr;
        if (!remove_update_snapshot(root_, serr))
            std::ofstream(root_ + "\\logs\\runtime.log", std::ios::app) << "Restore point not removed before compacting: " << serr << "\n";
    }
    const std::string bin = root_ + "\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-img.exe";
    const std::string disk = vm_dir_ + "\\disk.qcow2", tmp = vm_dir_ + "\\disk.compact.qcow2", old = vm_dir_ + "\\disk.old.qcow2";
    std::error_code ec;
    // Follow a link: the runtime's folder may live on another drive.
    uint64_t before = fs::file_size(disk, ec);
    if (ec) { err = "The runtime's disk wasn't found."; return false; }
    // Enough room for the new file next to the old one (it ends up far smaller than this).
    auto space = fs::space(vm_dir_, ec);
    if (!ec && space.available < before / 2) { err = "Not enough free space to compact the runtime."; return false; }
    fs::remove(tmp, ec);
    auto run = [](const std::string& cmdline, DWORD timeout_ms) {
        STARTUPINFOA si{}; si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        std::string cl = cmdline;
        if (!orchard::runtime::create_owned_process_a(nullptr, cl.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                            nullptr, nullptr, &si, &pi)) return -1;
        DWORD w = WaitForSingleObject(pi.hProcess, timeout_ms);
        if (w != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        return static_cast<int>(code);
    };
    // Flattens any backing chain, skips unused and zero clusters, compresses the rest (zstd).
    int rc = run("\"" + bin + "\" convert -c -m 8 -W -O qcow2 -o compression_type=zstd \"" + disk + "\" \"" + tmp + "\"",
                 3 * 60 * 60 * 1000);
    if (rc != 0 || run("\"" + bin + "\" check -q \"" + tmp + "\"", 30 * 60 * 1000) != 0) {
        fs::remove(tmp, ec);
        err = "The runtime's disk couldn't be compacted.";
        return false;
    }
    fs::remove(old, ec);
    fs::rename(disk, old, ec);
    if (ec) { fs::remove(tmp, ec); err = "The runtime's disk is in use."; return false; }
    fs::rename(tmp, disk, ec);
    if (ec) { std::error_code e2; fs::rename(old, disk, e2); err = "The compacted disk couldn't be put in place."; return false; }
    fs::remove(old, ec);
    if (before_bytes) *before_bytes = before;
    if (after_bytes) *after_bytes = fs::file_size(disk, ec);
    return true;
}

bool RuntimeHost::shutdown(std::string& err) {
    std::lock_guard<std::mutex> l(mu_);
    if (!pid()) return true;
    std::string r;
    qmp("{\"execute\":\"cont\"}", r);  // a paused guest can't hear the power button
    if (reims("stop " + vm_) != 0) { err = "The runtime didn't shut down cleanly."; return false; }
    return true;
}

} // namespace orchard::runtime
