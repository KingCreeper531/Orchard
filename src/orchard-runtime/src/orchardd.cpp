#include "orchard/api_auth.hpp"
#include "orchard/child_processes.hpp"
#include "orchard/tray_icon.hpp"
#include "orchard/process_identity.hpp"
#include "orchard/host_probe.hpp"
#include "orchard/vm_manager.hpp"
#include "orchard/paths.hpp"
#include "orchard/qmp_unix.hpp"
#include "orchard/compositor.hpp"
#include "orchard/services.hpp"
#include "orchard/app_registry.hpp"
#include "orchard/guest_bridge.hpp"
#include "orchard/shell_integration.hpp"
#include "orchard/protocol.hpp"
#include "orchard/provisioner.hpp"
#include "orchard/webdav_server.hpp"
#include "orchard/drag_out.hpp"
#include "orchard/share_settings.hpp"
#include "orchard/runtime_host.hpp"
#include "orchard/software_metal.hpp"
#include "orchard/update_snapshot.hpp"
#include "orchard/window_streamer.hpp"
#include "orchard/notification_bridge.hpp"
#include "orchard/windows_handoff.hpp"
#include "orchard/app_installer.hpp"
#include "orchard/diagnostic_output.hpp"
#include "orchard/reims_registry.hpp"
#include "orchard/usb_passthrough.hpp"
#include "orchard/runtime_storage.hpp"
#include "orchard/runtime_idle.hpp"
#include "orchard/keep_warm.hpp"
#include "orchard/updater.hpp"
#include "orchard/version.hpp"
#include "orchard/vm_guest_detect.hpp"
#include <shobjidl.h>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winioctl.h>
#include <intrin.h>
#include <cstring>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <atomic>
#include <chrono>
#include <cctype>
#include <random>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")

namespace {

std::string read_file_text(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string read_full_http_request(SOCKET client) {
    DWORD timeout_ms = 2000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

    std::string req;
    char buf[4096];
    size_t header_end = std::string::npos;
    size_t content_length = 0;

    while (req.size() < 262144) {
        int n = recv(client, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, static_cast<size_t>(n));

        if (header_end == std::string::npos) {
            header_end = req.find("\r\n\r\n");
            if (header_end != std::string::npos) {
                // Case-insensitive search for Content-Length
                std::string lower = req.substr(0, header_end);
                for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                auto cl_pos = lower.find("content-length:");
                if (cl_pos != std::string::npos) {
                    size_t val_start = cl_pos + 15;
                    while (val_start < lower.size() && (lower[val_start] == ' ' || lower[val_start] == '\t')) ++val_start;
                    content_length = static_cast<size_t>(std::strtoull(lower.c_str() + val_start, nullptr, 10));
                }
            }
        }
        if (header_end != std::string::npos) {
            size_t body_have = req.size() - (header_end + 4);
            if (body_have >= content_length) break;
        }
    }
    return req;
}

std::string pick_macos_file_dialog() {
    std::string out;
    // Run GetOpenFileNameW on a dedicated STA thread so it never deadlocks orchardd's MTA thread
    std::thread sta_dlg([&]() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        wchar_t file_buf[MAX_PATH * 4] = {};
        HWND owner = FindWindowW(L"OrchardNativeManagerWindow", nullptr);
        if (owner) SetForegroundWindow(owner);
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = owner;
        ofn.lpstrFilter = L"macOS Apps & Installers (*.dmg;*.pkg;*.zip;*.xip;*.gz;*.tgz;*.mpkg)\0*.dmg;*.pkg;*.zip;*.xip;*.gz;*.tgz;*.mpkg\0All Files (*.*)\0*.*\0";
        ofn.lpstrFile = file_buf;
        ofn.nMaxFile = MAX_PATH * 4;
        ofn.lpstrTitle = L"Select a macOS Application (.dmg, .pkg, .zip)";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) {
            int len = WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, nullptr, 0, nullptr, nullptr);
            if (len > 1) {
                out.resize(static_cast<size_t>(len - 1));
                WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, out.data(), len, nullptr, nullptr);
            }
        }
        if (SUCCEEDED(hr)) CoUninitialize();
    });
    sta_dlg.join();
    return out;
}

std::string extract_http_body(const std::string& req) {
    auto pos = req.find("\r\n\r\n");
    if (pos == std::string::npos) return {};
    return req.substr(pos + 4);
}

std::string pick_storage_folder() {
    std::string result;
    std::thread dialog([&] {
        const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        IFileOpenDialog* picker = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker)))) {
            picker->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
            picker->SetTitle(L"Choose a drive or folder for the macOS runtime");
            if (SUCCEEDED(picker->Show(FindWindowW(L"OrchardNativeManagerWindow", nullptr)))) {
                IShellItem* item = nullptr;
                if (SUCCEEDED(picker->GetResult(&item))) {
                    PWSTR path = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                        const int count = WideCharToMultiByte(CP_UTF8, 0, path, -1, nullptr, 0, nullptr, nullptr);
                        std::vector<char> utf8(count);
                        WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8.data(), count, nullptr, nullptr);
                        result = utf8.data(); CoTaskMemFree(path);
                    }
                    item->Release();
                }
            }
            picker->Release();
        }
        if (SUCCEEDED(initialized)) CoUninitialize();
    });
    dialog.join(); return result;
}

std::atomic<bool> g_running{true};

BOOL WINAPI console_ctrl_handler(DWORD) {
    g_running.store(false);
    return TRUE;
}

std::string http_response(int code, const std::string& status, const std::string& body,
                          const std::string& content_type = "application/json") {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << code << " " << status << "\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n\r\n"
        << body;
    return oss.str();
}

std::string url_decode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) { out.push_back(static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16))); i += 2; }
        else if (s[i] == '+') out.push_back(' ');
        else out.push_back(s[i]);
    }
    return out;
}

// The app's icon as PNG: the PNG payload stored inside the .ico written at import time.
std::string icon_png_cached(const std::string& root, const orchard::runtime::AppBundleInfo& info) {
    std::string ico = root + "\\runtime\\apps\\icons\\" + info.id + ".ico";
    if (!std::filesystem::exists(ico) && !info.icon_path.empty())
        orchard::runtime::convert_icns_to_ico(info.icon_path, ico);
    std::ifstream f(ico, std::ios::binary);
    if (!f) return {};
    std::string d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto p = d.find("\x89PNG");
    return p == std::string::npos ? std::string{} : d.substr(p);
}

// What the idle rule is doing right now (paused, counting, or why not), for the report and status.
static std::mutex g_idle_mu;
static std::string g_idle_status;
static std::string idle_status() { std::lock_guard<std::mutex> l(g_idle_mu); return g_idle_status; }
// Settings > Keep apps warm changed: the idle loop runs a round at its next chance.
static std::atomic<bool> g_keep_warm_kick{false};

// Collects logs to the actual Desktop (which can be redirected to OneDrive), with fallbacks.
bool export_diagnostics(const std::string& root, std::string& out_path) {
    namespace fs = std::filesystem;
    char user[256] = {}; DWORD n = sizeof(user); GetUserNameA(user, &n);
    char prof[MAX_PATH] = {}; GetEnvironmentVariableA("USERPROFILE", prof, MAX_PATH);
    auto redact = [&](std::string s) {
        for (const std::string& needle : {std::string(prof), std::string(user)}) {
            if (needle.size() < 2) continue;
            for (size_t p; (p = s.find(needle)) != std::string::npos;) s.replace(p, needle.size(), "<redacted>");
        }
        return s;
    };
    auto tail = [](const fs::path& p, size_t max) {
        std::ifstream f(p, std::ios::binary);
        if (!f) return std::string("(missing)\n");
        std::string d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        return d.size() > max ? d.substr(d.size() - max) : d;
    };
    std::ostringstream r;
    r << "Orchard diagnostic report\n\n";
    r << "Daemon build: " << orchard::kOrchardVersion << " / desktop-recovery / paced-input / system-apps (" << __DATE__ << " " << __TIME__ << ")\n";
    MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms); GlobalMemoryStatusEx(&ms);
    r << "Host RAM: " << (ms.ullTotalPhys >> 20) << " MiB total, " << (ms.ullAvailPhys >> 20) << " MiB free\n";
    r << "Host commit: " << (ms.ullAvailPageFile >> 20) << " MiB available, " << (ms.ullTotalPageFile >> 20) << " MiB limit\n";
    {
        // CPU vendor/model: AMD hosts and older Intel CPUs boot macOS differently (issue #138
        // had no way to tell which one it was).
        int regs[4]{}; char vendor[13]{}; char brand[49]{};
        __cpuid(regs, 0);
        std::memcpy(vendor, &regs[1], 4); std::memcpy(vendor + 4, &regs[3], 4); std::memcpy(vendor + 8, &regs[2], 4);
        __cpuid(regs, 0x80000000);
        if (static_cast<unsigned>(regs[0]) >= 0x80000004u)
            for (int i = 0; i < 3; ++i) { __cpuid(regs, 0x80000002 + i); std::memcpy(brand + i * 16, regs, 16); }
        SYSTEM_INFO si{}; GetNativeSystemInfo(&si);
        r << "Host CPU: " << vendor << " / " << brand << " / " << si.dwNumberOfProcessors << " logical processors\n";
        const std::string outer_vm = orchard::runtime::windows_vm_product();
        r << "Windows in a virtual machine: " << (outer_vm.empty() ? "no" : outer_vm) << "\n";
        std::error_code qec;
        const fs::path qexe = fs::path(root) / "runtime" / "reims-ctl" / "qemu" / "current" / "bin" / "qemu-system-x86_64.exe";
        const auto qsize = fs::file_size(qexe, qec);
        r << "QEMU: " << (qec ? std::string("(missing)") : std::to_string(qsize) + " bytes") << "\n";
        // Windows build, and the graphics card as Orchard sees it (decides card / software Metal).
        OSVERSIONINFOEXW ov{}; ov.dwOSVersionInfoSize = sizeof(ov);
        using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOEXW*);
        if (auto rtl = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")); rtl && rtl(&ov) == 0)
            r << "Windows: " << ov.dwMajorVersion << "." << ov.dwMinorVersion << " build " << ov.dwBuildNumber << "\n";
        const auto gpu = orchard::core::probe_primary_gpu();
        r << "Graphics card: " << (gpu.name.empty() ? std::string("(none found)") : gpu.name) << ", "
          << (gpu.vulkan_supported ? "Vulkan " + std::to_string(gpu.vulkan_api_major) + "." + std::to_string(gpu.vulkan_api_minor) : std::string("no Vulkan"))
          << ", " << (gpu.dedicated_vram_bytes >> 20) << " MiB dedicated\n";
    }
    fs::path vmdir = fs::path(root) / "runtime" / "reims-ctl" / "vms" / "wsm-default";
    {
        // Orchard's settings that change how macOS runs.
        const fs::path cfg = fs::path(root) / "runtime" / "config";
        auto marker = [&](const char* name) {
            std::error_code mec;
            if (!fs::exists(cfg / name, mec)) return std::string("no");
            std::string v = tail(cfg / name, 200);
            while (!v.empty() && (v.back() == '\n' || v.back() == '\r')) v.pop_back();
            return v.empty() ? std::string("yes") : v.substr(0, 120);
        };
        const std::string toml = tail(vmdir / "vm.toml", 8192);
        r << "\n== Orchard settings ==\n"
          << "Graphics (Settings): " << orchard::runtime::graphics_mode_name(orchard::runtime::read_graphics_mode(root))
          << "; in vm.toml: " << orchard::runtime::graphics_name(orchard::runtime::toml_graphics(toml)) << "\n"
          << "Software Metal files: " << (orchard::runtime::software_metal_available(root) ? "present" : "missing")
          << "; refused before: " << marker("software-metal-refused") << "\n"
          << "Leave room for Windows: " << marker("software-metal-limit") << "\n"
          << "Free memory when idle: " << marker("idle-shutdown") << "\n"
          << "Idle pause: " << idle_status() << "\n"
          << "Low-memory defaults applied: " << marker("low-memory-defaults") << "\n"
          << "Automatic updates: " << marker("auto-update") << "; beta versions: " << marker("update-beta") << "\n"
          << "Last version that started macOS: " << marker("last-run-version") << "\n"
          << "Restore point: " << (fs::exists(vmdir / "pre-update" / "snapshot.json") ? tail(vmdir / "pre-update" / "snapshot.json", 400) : std::string("none\n"));
    }
    r << "\n== vm.toml ==\n" << tail(vmdir / "vm.toml", 8192);
    r << "\n== Orchard runtime log (tail) ==\n" << tail(fs::path(root) / "logs" / "runtime.log", 32 * 1024);
    r << "\n== runtime log (tail) ==\n" << tail(vmdir / "logs" / "qemu.log", 64 * 1024);
    r << "\n== setup log (tail) ==\n" << tail(fs::path(root) / "logs" / "provision.log", 64 * 1024);
    r << "\n== daemon runtime log (tail) ==\n" << tail(fs::path(root) / "logs" / "wsm-default-qemu.log", 32 * 1024);
    r << "\n== serial (tail) ==\n" << tail(fs::path(root) / "logs" / "wsm-default-serial.log", 16 * 1024);
    r << "\n== apps.json ==\n" << tail(fs::path(root) / "runtime" / "config" / "apps.json", 32 * 1024);
    char stamp[32]; SYSTEMTIME st; GetLocalTime(&st);
    snprintf(stamp, sizeof(stamp), "%04d%02d%02d-%02d%02d%02d-%03d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    std::vector<fs::path> locations;
    PWSTR desktop = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)) && desktop) locations.emplace_back(desktop);
    CoTaskMemFree(desktop);
    std::error_code ec;
    const fs::path logs = fs::path(root) / "logs";
    fs::create_directories(logs, ec);
    locations.push_back(logs);
    wchar_t temp[MAX_PATH]{};
    DWORD temp_len = GetTempPathW(MAX_PATH, temp);
    if (temp_len > 0 && temp_len < MAX_PATH) locations.emplace_back(temp);
    const bool saved = orchard::runtime::write_diagnostic_report(locations, std::string("Orchard-diagnostics-") + stamp + ".txt", redact(r.str()), out_path);
    if (saved) {
        for (const char* screen : {"installer-error-screen", "last-installer-screen", "last-account-screen", "last-signin-screen"}) {
            std::vector<uint8_t> bmp;
            if (!orchard::core::ppm_file_to_bmp_bytes((logs / (std::string(screen) + ".ppm")).string(), bmp)) continue;
            fs::path image(out_path); image.replace_extension(std::string(".") + screen + ".bmp");
            std::ofstream output(image, std::ios::binary);
            output.write(reinterpret_cast<const char*>(bmp.data()), static_cast<std::streamsize>(bmp.size()));
            if (output) std::ofstream(out_path, std::ios::app) << "\nSaved setup failure image: " << image.filename().string() << "\n";
        }
    }
    return saved;
}

// The macOS runtime must stay invisible: any top-level window owned by a QEMU process is hidden.
void hide_runtime_windows_once() {
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe{}; pe.dwSize = sizeof(pe);
    if (snap == INVALID_HANDLE_VALUE) return;
    if (Process32FirstW(snap, &pe)) do {
        if (_wcsicmp(pe.szExeFile, L"qemu-system-x86_64.exe") == 0) pids.push_back(pe.th32ProcessID);
    } while (Process32NextW(snap, &pe));
    CloseHandle(snap);
    if (pids.empty()) return;
    EnumWindows([](HWND h, LPARAM l) -> BOOL {
        auto* v = reinterpret_cast<std::vector<DWORD>*>(l);
        DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
        // SW_HIDE would stall reims-vgpu's swapchain and freeze the guest's display, so the window
        // stays rendered but off-screen, out of the taskbar and Alt+Tab, and click-through.
        for (DWORD p : *v) if (p == pid) {
            wchar_t cls[64]{}; GetClassNameW(h, cls, 64);
            if (wcscmp(cls, L"IME") == 0 || wcscmp(cls, L"MSCTFIME UI") == 0) continue;
            RECT r{}; GetWindowRect(h, &r);
            LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) && r.left <= -30000) continue;  // already parked
            ex = (ex | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT) & ~WS_EX_APPWINDOW;
            SetWindowLongPtrW(h, GWL_EXSTYLE, ex);
            SetWindowPos(h, HWND_BOTTOM, -32000, -32000, r.right - r.left, r.bottom - r.top,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&pids));
}

std::string json_escape_str(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': break;
            case '\t': out += "\\t"; break;
            default:
                if (c >= 0x20) out.push_back(static_cast<char>(c));
                break;
        }
    }
    return out;
}

struct ProvisionState {
    std::mutex mutex;
    bool running = false;
    std::string stage = "idle";
    int percent = 0;
    int exit_code = 0;
    HANDLE proc = nullptr;
    std::vector<std::string> logs;

    void append_log(const std::string& line) {
        std::lock_guard<std::mutex> lock(mutex);
        logs.push_back(line);
        if (logs.size() > 250) logs.erase(logs.begin());

        // Infer real progress stage from reims-ctl / deploy-agent output
        if (line.find("download") != std::string::npos || line.find("Download") != std::string::npos || line.find("Fetching") != std::string::npos) {
            stage = "Downloading macOS installer from Apple...";
            if (percent < 35) percent = 35;
        } else if (line.find("OpenCore") != std::string::npos || line.find("opencore") != std::string::npos) {
            stage = "Configuring OpenCore & reims-vgpu Metal drivers...";
            if (percent < 65) percent = 65;
        } else if (line.find("disk") != std::string::npos || line.find("qcow2") != std::string::npos || line.find("Creating") != std::string::npos) {
            stage = "Allocating APFS virtual disk on " + orchard::core::resolve_orchard_root() + "...";
            if (percent < 80) percent = 80;
        } else if (line.find("Starting") != std::string::npos || line.find("QEMU") != std::string::npos) {
            stage = "Booting WHPX macOS environment...";
            if (percent < 92) percent = 92;
        } else if (line.find("Guest agent deployed") != std::string::npos) {
            stage = "Orchard Guest Agent installed and running";
            percent = 100;
        }
    }

    bool start_command(const std::string& cmdline, const std::string& initial_stage) {
        std::lock_guard<std::mutex> lock(mutex);
        if (running) return false;
        logs.clear();
        running = true;
        stage = initial_stage;
        percent = 10;
        exit_code = 0;

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE hRead = nullptr, hWrite = nullptr;
        if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
            running = false;
            stage = "Failed to create output pipe";
            return false;
        }
        SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

        SetEnvironmentVariableA("XDG_DATA_HOME", (orchard::core::resolve_orchard_root() + "\\runtime").c_str());
        SetEnvironmentVariableA("XDG_CACHE_HOME", (orchard::core::resolve_orchard_root() + "\\cache").c_str());

        STARTUPINFOA si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = hWrite;
        si.hStdError = hWrite;
        PROCESS_INFORMATION pi{};

        std::string mutable_cmd = cmdline;
        BOOL ok = orchard::runtime::create_owned_process_a(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW, nullptr, (orchard::core::resolve_orchard_root() + "\\runtime").c_str(), &si, &pi);
        CloseHandle(hWrite);
        if (!ok) {
            CloseHandle(hRead);
            running = false;
            stage = "Failed to launch provisioning process";
            return false;
        }
        CloseHandle(pi.hThread);
        proc = pi.hProcess;

        std::thread([this, hRead, hProc = pi.hProcess]() {
            char buf[512];
            DWORD read = 0;
            std::string partial;
            while (ReadFile(hRead, buf, sizeof(buf) - 1, &read, nullptr) && read > 0) {
                buf[read] = '\0';
                partial += buf;
                size_t pos = 0;
                while ((pos = partial.find('\n')) != std::string::npos) {
                    std::string line = partial.substr(0, pos);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (!line.empty()) append_log(line);
                    partial.erase(0, pos + 1);
                }
            }
            if (!partial.empty()) append_log(partial);
            CloseHandle(hRead);

            WaitForSingleObject(hProc, INFINITE);
            DWORD code = 0;
            GetExitCodeProcess(hProc, &code);
            CloseHandle(hProc);

            std::lock_guard<std::mutex> lk(mutex);
            proc = nullptr;
            exit_code = static_cast<int>(code);
            running = false;
            if (code == 0) {
                percent = 100;
                stage = "Completed successfully";
            } else {
                stage = "Exited with code " + std::to_string(code);
            }
        }).detach();
        return true;
    }

    void cancel() {
        std::lock_guard<std::mutex> lock(mutex);
        if (proc) {
            TerminateProcess(proc, 1);
        }
    }

    std::string to_json() {
        std::lock_guard<std::mutex> lock(mutex);
        std::error_code vm_ec;   // vms may be a junction to a missing drive (#148)
        std::ostringstream oss;
        oss << "{\"running\":" << (running ? "true" : "false")
            << ",\"stage\":\"" << json_escape_str(stage) << "\""
            << ",\"percent\":" << percent
            << ",\"exit_code\":" << exit_code
            << ",\"reims_ctl_ready\":" << (std::filesystem::exists(orchard::core::resolve_orchard_root() + "\\cache\\cargo\\bin\\reims-ctl.exe") ? "true" : "false")
            << ",\"qemu_ready\":" << (std::filesystem::exists(orchard::core::resolve_orchard_root() + "\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-system-x86_64.exe") ? "true" : "false")
            << ",\"vm_exists\":" << (std::filesystem::exists(orchard::core::resolve_orchard_root() + "\\runtime\\reims-ctl\\vms\\wsm-default\\vm.toml", vm_ec) ? "true" : "false")
            << ",\"logs\":[";
        for (size_t i = 0; i < logs.size(); ++i) {
            oss << "\"" << json_escape_str(logs[i]) << "\"" << (i + 1 < logs.size() ? "," : "");
        }
        oss << "]}";
        return oss.str();
    }
};

std::string vm_state_to_string(orchard::core::VmState s) {
    switch (s) {
        case orchard::core::VmState::NotInstalled:    return "not_installed";
        case orchard::core::VmState::Stopped:         return "stopped";
        case orchard::core::VmState::Starting:        return "starting";
        case orchard::core::VmState::Booting:         return "booting";
        case orchard::core::VmState::WaitingForGuest: return "waiting_for_guest";
        case orchard::core::VmState::Ready:           return "ready";
        case orchard::core::VmState::Paused:          return "paused";
        case orchard::core::VmState::Stopping:        return "stopping";
        case orchard::core::VmState::Crashed:         return "crashed";
    }
    return "unknown";
}

} // namespace

// What kind of drive holds the runtime. macOS reads its disk constantly; on a spinning or USB
// disk everything (boot, app launch, even drawing) waits on it, so Orchard says so.
struct StorageInfo { std::string bus; bool spinning = false; bool removable = false; };
StorageInfo probe_storage(const std::string& path) {
    StorageInfo out;
    if (path.size() < 2 || path[1] != ':') return out;
    std::string dev = std::string("\\\\.\\") + path.substr(0, 2);
    HANDLE h = CreateFileA(dev.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return out;
    DWORD got = 0;
    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId = StorageDeviceProperty; q.QueryType = PropertyStandardQuery;
    std::vector<uint8_t> buf(1024);
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) {
        auto* d = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(buf.data());
        out.removable = d->RemovableMedia != 0;
        switch (d->BusType) {
            case BusTypeUsb: out.bus = "usb"; break;
            case BusTypeNvme: out.bus = "nvme"; break;
            case BusTypeSata: case BusTypeAta: out.bus = "sata"; break;
            default: out.bus = "other"; break;
        }
    }
    q.PropertyId = StorageDeviceSeekPenaltyProperty;
    DEVICE_SEEK_PENALTY_DESCRIPTOR sp{};
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), &sp, sizeof(sp), &got, nullptr))
        out.spinning = sp.IncursSeekPenalty != 0;
    CloseHandle(h);
    return out;
}

struct WindowStreamerHook { orchard::runtime::WindowStreamer* streamer; orchard::runtime::RuntimeHost* runtime; };
WindowStreamerHook* g_end_hook = nullptr;

LRESULT CALLBACK end_session_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_QUERYENDSESSION) {
        ShutdownBlockReasonCreate(h, L"Closing your Mac apps safely");
        return TRUE;
    }
    if (msg == WM_ENDSESSION && wp && g_end_hook) {
        auto st = g_end_hook->runtime->status().state;
        if (st == orchard::runtime::RtState::Paused) { std::string e; g_end_hook->runtime->resume(e); Sleep(1500); }
        if (st == orchard::runtime::RtState::Running || st == orchard::runtime::RtState::Paused) {
            g_end_hook->streamer->quick("sync; sudo shutdown -h now", nullptr, 8000);
            for (int i = 0; i < 90 && g_end_hook->runtime->status().pid; ++i) Sleep(500);   // up to 45 s
        }
        ShutdownBlockReasonDestroy(h);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// cpus and memory (MB) of the runtime, as reims-ctl will start it.
std::pair<int, int> runtime_size() {
    int cpus = 4, mem = 4096;
    std::ifstream f(orchard::core::resolve_orchard_root() + "\\runtime\\reims-ctl\\vms\\wsm-default\\vm.toml");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("cpus = ", 0) == 0) cpus = std::atoi(line.c_str() + 7);
        else if (line.rfind("memory_mib = ", 0) == 0) mem = std::atoi(line.c_str() + 13);
    }
    return {cpus, mem};
}

int main() {
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
    if (!orchard::runtime::initialize_child_processes()) return 1;

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::cerr << "[orchardd] WSAStartup failed\n";
        return 1;
    }

    const std::string orchard_root = orchard::core::resolve_orchard_root();
    // Keep existing installations on their legacy registry; isolate new installations so
    // another copy's wsm-default cannot block creation or be accidentally controlled.
    if (!GetEnvironmentVariableA("REIMS_CTL_CONFIG_DIR", nullptr, 0) &&
        orchard::runtime::should_isolate_reims_registry(orchard_root)) {
        const auto registry_dir = std::filesystem::path(orchard_root) / "runtime" / "config" / "reims-ctl";
        std::error_code ec;
        std::filesystem::create_directories(registry_dir, ec);
        if (ec || !SetEnvironmentVariableA("REIMS_CTL_CONFIG_DIR", registry_dir.string().c_str())) {
            std::cerr << "[orchardd] Failed to configure the isolated runtime registry\n";
            return 1;
        }
    }
    // An installation moved from Programs\WSM: the registry's folder path and the VM folder's
    // marks from before the rename.
    {
        char registry[MAX_PATH * 2]{};
        const DWORD n = GetEnvironmentVariableA("REIMS_CTL_CONFIG_DIR", registry, sizeof(registry));
        if (n && n < sizeof(registry)) {
            const int healed = orchard::runtime::heal_reims_registry(std::filesystem::path(registry), std::filesystem::path(orchard_root));
            if (healed) std::cerr << "[orchardd] Runtime registry: " << healed << " VM folder(s) pointed at " << orchard_root << "\n";
        }
        orchard::runtime::rename_wsm_vm_markers(std::filesystem::path(orchard_root) / "runtime" / "reims-ctl" / "vms" / "wsm-default");
    }
    const std::string ui_dir = std::filesystem::exists(orchard_root + "\\src\\orchard-manager\\index.html")
        ? (orchard_root + "\\src\\orchard-manager")
        : (orchard_root + "\\ui");

    orchard::core::VmManager vm;
    orchard::core::VmConfig vm_cfg;
    orchard::core::compute_recommended_guest_resources(vm_cfg.vcpus, vm_cfg.ram_mb);
    vm_cfg.shared_dir = orchard_root + "\\fs";
    ProvisionState provision;
    orchard::runtime::Provisioner provisioner(orchard_root);
    orchard::runtime::RuntimeHost runtime(orchard_root);
    orchard::compositor::RootlessCompositor compositor;
    orchard::services::ClipboardBridge clipboard;
    orchard::services::WasapiAudioBridge audio;
    orchard::services::SharedFolderManager shared_folders;
    orchard::runtime::AppRegistry apps(orchard_root + "\\runtime\\config\\apps.json");
    apps.load();
    // Orchard's own helper apps in macOS (com.orchard.*: "Windows Programs", "Open on Windows") aren't
    // library apps. Ones an earlier build added are taken off the library and the Start menu here,
    // and stay in macOS; the app sync below skips them.
    for (const auto& a : apps.list()) {
        if (a.id.rfind("com.orchard.", 0) != 0) continue;
        orchard::runtime::remove_app_shortcuts(a.name, a.id);
        std::error_code hec;
        std::filesystem::remove(orchard_root + "\\runtime\\apps\\icons\\" + a.id + ".ico", hec);
        std::filesystem::remove(orchard_root + "\\runtime\\apps\\icons\\" + a.id + ".png", hec);
        apps.remove_app(a.id);
    }
    // Storage on a drive that is gone (#148): keep running; the Manager offers a reset.
    if (const auto storage = orchard::runtime::check_runtime_storage(orchard_root); !storage.ok)
        std::cerr << "[orchardd] " << storage.message << "\n";

    orchard::runtime::GuestBridge guest_bridge(compositor, clipboard, audio);
    // Mac app windows on the Windows desktop (window list over SSH, pixels and input over QMP).
    orchard::runtime::WindowStreamer streamer(compositor, orchard_root);
    std::mutex apps_mu;  // the registry is shared by HTTP requests and the installer thread
    orchard::runtime::AppInstaller installer(orchard_root, runtime, streamer, apps, apps_mu);
    orchard::runtime::Updater updater(orchard_root);
    // Update checks: first a few minutes after start (never competing with a cold boot), then
    // the updater's own once-a-day rule; automatic installs only while macOS is stopped.
    std::thread([&] {
        Sleep(3 * 60 * 1000);
        for (;;) {
            const bool stopped = runtime.status().pid == 0 && !provisioner.busy() && !installer.busy() &&
                                 !std::filesystem::exists(orchard_root + "\\runtime\\config\\setup-running");
            updater.tick(stopped);
            Sleep(10 * 60 * 1000);
        }
    }).detach();

    orchard::compositor::InputCallbacks input_cbs{};
    input_cbs.on_key = [&](const orchard::proto::InputKeyEvent& ev) {
        if (streamer.on_key(ev)) return;
        guest_bridge.send_frame(orchard::proto::Channel::Window, orchard::proto::MsgType::InputKey, &ev, sizeof(ev));
    };
    input_cbs.on_mouse_move = [&](const orchard::proto::InputMouseMoveEvent& ev) {
        if (streamer.on_mouse_move(ev)) return;
        guest_bridge.send_frame(orchard::proto::Channel::Window, orchard::proto::MsgType::InputMouseMove, &ev, sizeof(ev));
    };
    input_cbs.on_mouse_button = [&](const orchard::proto::InputMouseButtonEvent& ev) {
        if (streamer.on_mouse_button(ev)) return;
        guest_bridge.send_frame(orchard::proto::Channel::Window, orchard::proto::MsgType::InputMouseButton, &ev, sizeof(ev));
    };
    input_cbs.on_scroll = [&](const orchard::proto::InputScrollEvent& ev) {
        if (streamer.on_scroll(ev)) return;
        guest_bridge.send_frame(orchard::proto::Channel::Window, orchard::proto::MsgType::InputScroll, &ev, sizeof(ev));
    };
    input_cbs.on_window_action = [&](const orchard::proto::WindowActionEvent& ev) {
        if (streamer.on_window_action(ev)) return;
        guest_bridge.send_frame(orchard::proto::Channel::Window, orchard::proto::MsgType::WindowAction, &ev, sizeof(ev));
    };

    input_cbs.hit_caption = [&](uint64_t id, int x, int y) { return streamer.hit_caption(id, x, y); };
    input_cbs.on_files_dropped = [&](uint64_t id, const std::vector<std::wstring>& paths) { streamer.open_dropped_files(id, paths); };
    input_cbs.on_focus_lost = [&](uint64_t) { streamer.on_focus_lost(); };
    // Files dragged out of a Mac window onto Explorer / the desktop (experimental, drag_out.hpp).
    if (orchard::runtime::drag_out_enabled(orchard_root))
        input_cbs.on_drag_exit = [&](uint64_t id) { streamer.on_drag_exit(id); };
    input_cbs.on_resize = [&](uint64_t id, int phase, int edge, int x, int y, int w, int h) {
        streamer.on_resize_drag(id, phase, edge, x, y, w, h);
    };

    // Settings > "Mac app size": "auto" (default) follows Windows' display scaling of the
    // primary monitor (150 % -> 1.5x), else a fixed percentage. Mac apps used to show at 100 %
    // on 150 %/200 % displays, with text far too small to read.
    auto ui_scale_setting = [&]() {
        std::ifstream f(orchard_root + "\\runtime\\config\\ui-scale");
        std::string v; std::getline(f, v);
        while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
        return v.empty() ? std::string("auto") : v;
    };
    auto apply_ui_scale = [&]() {
        const std::string v = ui_scale_setting();
        float k = 0;
        if (v != "auto") k = static_cast<float>(std::atoi(v.c_str())) / 100.0f;
        if (k < 1.0f || k > 3.0f) {
            const UINT dpi = GetDpiForSystem();
            k = dpi > 96 ? std::round(dpi / 96.0f * 4.0f) / 4.0f : 1.0f;   // nearest 25 %
        }
        compositor.set_ui_scale(k);
    };

    std::string err;
    if (compositor.start(input_cbs, err)) {
        std::cout << "[orchardd] DirectComposition compositor ready on " << compositor.gpu_adapter_name() << "\n";
    } else {
        std::cerr << "[orchardd] Compositor warning: " << err << "\n";
    }
    // After start(): the compositor makes the process per-monitor DPI-aware, before which
    // GetDpiForSystem() always reports 96 (100 %).
    apply_ui_scale();

    // Shared clipboard: Windows <-> the Mac apps (text).
    clipboard.start([&](const std::string& text) { streamer.set_guest_clipboard(text); });
    streamer.set_on_guest_clipboard([&](const std::string& text) { clipboard.set_host_text(text); });

    // Mac notifications as Windows toasts: experimental, nothing at all unless
    // runtime\config\experimental-notifications exists (notification_bridge.hpp).
    orchard::runtime::NotificationBridge notifications(orchard_root);
    notifications.attach(streamer,
        [&](const std::string& bundle) {
            std::lock_guard<std::mutex> lk(apps_mu);
            orchard::runtime::AppBundleInfo info;
            return apps.find(bundle, info) ? (info.name.empty() ? bundle : info.name) : std::string();
        },
        // On the bridge's own thread, which notifications.stop() (and its destructor, which
        // runs before streamer's) waits for: no launch outlives the streamer.
        [&](const std::string& bundle) { std::string e; streamer.launch_app(bundle, e); });

    // "Open on Windows" (windows_handoff.hpp): a Windows program sent from macOS runs here after
    // the user says yes. Declared after the streamer, so it stops (its worker joined) first.
    orchard::runtime::WindowsHandoff handoff(orchard::runtime::WindowsHandoff::default_dir(), {
        [&](const std::string& id, const std::wstring& local) {
            // An installer of several GB over the local link: allow it 30 minutes.
            return streamer.copy_from_guest("Library/Caches/Orchard/handoff/" + id + ".bin",
                                            std::filesystem::path(local).string(), 30 * 60 * 1000);
        },
        [&](const std::string& id) {
            streamer.quick("rm -f ~/Library/Caches/Orchard/handoff/" + id + ".bin ~/Library/Caches/Orchard/handoff/" + id + ".name");
        },
        [](const orchard::runtime::HandoffRequest& r) {
            const std::wstring q = orchard::runtime::handoff_question(r);
            return MessageBoxW(nullptr, q.c_str(), L"Orchard — Open on Windows",
                               MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND | MB_TOPMOST) == IDYES;
        },
        [](const std::wstring& path) {
            const std::wstring folder = std::filesystem::path(path).parent_path().wstring();
            SHELLEXECUTEINFOW sei{sizeof(sei)};
            sei.fMask = SEE_MASK_NOASYNC;
            sei.lpFile = path.c_str();
            sei.lpDirectory = folder.c_str();
            sei.nShow = SW_SHOWNORMAL;
            return ShellExecuteExW(&sei) != FALSE;
        },
        [&](const std::string& line) {
            std::ofstream(orchard_root + "\\logs\\window-stream.log", std::ios::app) << line << "\n";
        }});
    handoff.attach(streamer);

    // Settings > Windows programs: orchard-wine-setup.sh run inside macOS (download, check, install).
    // One run at a time, on its own thread; joined before the streamer goes.
    struct WineSetup {
        std::mutex mu;
        std::string state = "idle", stage, error;   // idle | working | done | failed
        std::thread th;
        ~WineSetup() { if (th.joinable()) th.join(); }
    } wine_setup;
    auto wine_setup_start = [&](bool remove) {
        std::lock_guard<std::mutex> lk(wine_setup.mu);
        if (wine_setup.state == "working") return false;
        if (wine_setup.th.joinable()) wine_setup.th.join();
        wine_setup.state = "working";
        wine_setup.stage = remove ? "Removing" : "Starting";
        wine_setup.error.clear();
        wine_setup.th = std::thread([&, remove] {
            std::string last_error;
            bool ok = streamer.copy_to_guest(orchard_root + "\\src\\orchard-guest\\agent\\orchard-wine-setup.sh",
                                             "Library/Caches/Orchard/orchard-wine-setup.sh");
            std::string out;
            if (ok) {
                // A ~250 MB download on a slow line, then unpacking: allow 40 minutes.
                const int rc = streamer.guest_exec(std::string("zsh ~/Library/Caches/Orchard/orchard-wine-setup.sh") + (remove ? " --remove" : ""),
                    &out, 40 * 60 * 1000, [&](const std::string& line) {
                        std::lock_guard<std::mutex> lk2(wine_setup.mu);
                        if (line.rfind("STAGE ", 0) == 0) wine_setup.stage = line.substr(6, 200);
                        else if (line.rfind("ERROR ", 0) == 0) last_error = line.substr(6, 300);
                    });
                ok = rc == 0 && out.find("OK ") != std::string::npos;
            } else {
                last_error = "Couldn't copy the setup script into macOS.";
            }
            std::lock_guard<std::mutex> lk2(wine_setup.mu);
            wine_setup.state = ok ? "done" : "failed";
            wine_setup.error = ok ? std::string() : (last_error.empty() ? std::string("The setup in macOS failed.") : last_error);
            std::ofstream(orchard_root + "\\logs\\window-stream.log", std::ios::app)
                << "Windows programs: " << (remove ? "remove " : "setup ") << (ok ? "done" : "failed: " + wine_setup.error) << "\n";
        });
        return true;
    };

    // (The old in-guest agent bridge isn't started: windows, input and launching go through the
    // streamer, and nothing listens on the agent port, so it only spun reconnecting.)
    streamer.start();

    // The Windows drives in macOS (~/Windows/C, ~/Windows/D ...), like WSL's /mnt/c. A random
    // token, made once per PC, is the only way in; off when runtime\config\share-off exists.
    const std::string share_token_file = orchard_root + "\\runtime\\config\\share-token";
    std::string share_token;
    {
        std::ifstream in(share_token_file);
        std::getline(in, share_token);
        bool good = share_token.size() == 32;
        for (char c : share_token) good = good && std::isxdigit(static_cast<unsigned char>(c));
        if (!good) {
            std::random_device rd;
            static const char* hex = "0123456789abcdef";
            share_token.clear();
            for (int i = 0; i < 32; ++i) share_token.push_back(hex[rd() % 16]);
            std::filesystem::create_directories(orchard_root + "\\runtime\\config");
            std::ofstream(share_token_file, std::ios::trunc) << share_token << "\n";
        }
    }
    orchard::runtime::WebDavServer share(17422, share_token);
    // What is shared (all drives, chosen folders, off): Settings > Files, see share_settings.hpp.
    // The policy is in place before the server starts; Orchard's program folder is never shared in
    // "chosen folders" mode (its data folder, orchard_root, is hidden by ShareController itself).
    // A new installation shares only Desktop, Documents and Downloads until the user chooses
    // otherwise; an existing one keeps sharing all drives. Decided once, before the first load.
    orchard::runtime::apply_default_share_settings(orchard_root, orchard::runtime::default_share_folders());
    wchar_t share_exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, share_exe, MAX_PATH);
    orchard::runtime::ShareController share_ctl(orchard_root,
        [&](const orchard::runtime::SharePolicy& policy, bool on) {
            share.set_policy(policy);
            share.set_enabled(on);
            // Mount only our own server: if it couldn't start, something else has the port.
            if (share.running()) streamer.set_share(share.guest_url(), on);
        },
        orchard::runtime::pick_share_folder_dialog, orchard::runtime::confirm_share_dialog,
        // <install>\bin\orchardd.exe: hide both (a drive's root is never hidden, so bin covers D:\bin).
        {std::filesystem::path(share_exe).parent_path().wstring(), std::filesystem::path(share_exe).parent_path().parent_path().wstring()});
    streamer.set_share_paths([&](const std::wstring& p) { return share.shared_path_of(p); }, orchard::runtime::notify_not_shared);
    {
        std::string serr;
        if (share.start(serr)) streamer.set_share(share.guest_url(), share.enabled());
        else std::fprintf(stderr, "[orchardd] Windows drives not shared: %s\n", serr.c_str());
    }

    const std::string auto_start_file = orchard_root + "\\runtime\\config\\auto-start";
    const auto configure_startup = [&](bool enabled) {
        wchar_t me[MAX_PATH]{}; GetModuleFileNameW(nullptr, me, MAX_PATH);
        const std::string launcher = std::filesystem::path(me).parent_path().string() + "\\orchardlaunch.exe";
        const std::string expected = "\"" + launcher + "\" --background";
        HKEY run{};
        if (RegCreateKeyExA(HKEY_CURRENT_USER, "Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, nullptr, 0,
                            KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &run, nullptr) != ERROR_SUCCESS) return false;
        LONG result = ERROR_SUCCESS;
        if (enabled) {
            result = RegSetValueExA(run, "Orchard", 0, REG_SZ, reinterpret_cast<const BYTE*>(expected.c_str()),
                                    static_cast<DWORD>(expected.size() + 1));
        } else {
            char value[4096]{}; DWORD type = 0, size = sizeof(value);
            if (RegQueryValueExA(run, "Orchard", nullptr, &type, reinterpret_cast<BYTE*>(value), &size) == ERROR_SUCCESS &&
                type == REG_SZ && size > 0 && size < sizeof(value) && _stricmp(value, expected.c_str()) == 0)
                result = RegDeleteValueA(run, "Orchard");
        }
        RegCloseKey(run);
        return result == ERROR_SUCCESS;
    };
    // Register file associations; automatic startup is an explicit user preference.
    {
        wchar_t me[MAX_PATH]{};
        GetModuleFileNameW(nullptr, me, MAX_PATH);
        std::string bin = std::filesystem::path(me).parent_path().string();
        std::string launcher = bin + "\\orchardlaunch.exe";
        // Shortcuts and the start-at-sign-in entry from before the rename (wsm*.exe, Programs\WSM).
        orchard::runtime::migrate_from_wsm(std::filesystem::path(orchard_root));
        std::string assoc_err;
        orchard::runtime::register_windows_shell_associations(launcher, assoc_err);
        configure_startup(std::filesystem::exists(auto_start_file));
    }

    std::atomic<bool> app_scan_busy{false};
    std::atomic<uint64_t> foreground_requests{0};

    // Keeps the runtime warm, like a phone keeps apps in memory: boot it in the background once
    // (so the first app opens in seconds, not minutes), and pause it (vCPUs stopped, no CPU use)
    // after a few minutes with no app window open. Opening an app resumes it instantly.
    std::thread([&] {
        Sleep(3000);
        std::string e;
        // Only a runtime that finished setup; a half-set-up one belongs to setup.
        if (std::filesystem::exists(auto_start_file) && runtime.status().state != orchard::runtime::RtState::NotInstalled &&
            std::filesystem::exists(orchard_root + "\\runtime\\config\\runtime-ready.json"))
            runtime.ensure_running(e);
        int64_t idle_since = 0;
        int64_t idle_paused_at = 0;   // when the idle rule below paused the runtime
        int64_t idle_trimmed_at = 0;  // when its memory was last given back to Windows
        bool idle_trim_helped = false;   // the first trim raised Windows' available memory
        uint32_t ready_pid = 0;          // the QEMU whose desktop became ready at ready_at
        int64_t ready_at = 0;
        uint32_t start_trimmed_pid = 0;  // the QEMU whose start-up memory was given back
        uint32_t warm_pid = 0;           // the QEMU that had a Keep apps warm round
        int64_t warm_last = 0;           // when that round started
        static std::atomic<bool> warm_running{false};
        auto memory_now = [] {
            MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms);
            GlobalMemoryStatusEx(&ms);
            return orchard::runtime::IdleMemory{ms.ullTotalPhys, ms.ullAvailPhys, ms.ullTotalPageFile, ms.ullAvailPageFile};
        };
        for (;;) {
            Sleep(5000);
            const auto rs = runtime.status();
            auto st = rs.state;
            // Settings > "Free memory when idle": a pause alone keeps macOS's memory in use. With
            // the setting on, Windows takes the paused QEMU's memory back 20 s after the pause and
            // every 5 minutes while it stays paused (EmptyWorkingSet: the pages go to the standby
            // list and the page file). The next app then resumes macOS rather than booting it;
            // how fast depends on how much of its memory Windows had to write out (measured on a
            // 32 GB PC with memory to spare: Console shown 2.8 s after the click, against ~30 s
            // for a cold boot; on a PC short of RAM, reading pages back from disk takes longer).
            // QEMU can't save the machine to disk (its Metal device and WHPX block migration), so
            // this is the fast resume. macOS still shuts down 10 minutes after it went idle when
            // the trim can't help (no page file, nothing freed) or Windows stays short of memory
            // (runtime_idle.hpp).
            if (st != orchard::runtime::RtState::Paused) { idle_paused_at = 0; idle_trimmed_at = 0; idle_trim_helped = false; }
            else if (idle_paused_at && std::filesystem::exists(orchard_root + "\\runtime\\config\\idle-shutdown")) {
                const int64_t tnow = static_cast<int64_t>(GetTickCount64());
                if (tnow - idle_paused_at > 20 * 1000 && (!idle_trimmed_at || tnow - idle_trimmed_at > 5 * 60 * 1000)) {
                    uint64_t before = 0, after = 0;
                    const bool first = !idle_trimmed_at;
                    idle_trimmed_at = tnow;
                    const auto mem_before = memory_now();
                    const bool trimmed = runtime.trim_memory(&before, &after);
                    if (first) {
                        Sleep(2000);   // Windows moves the pages to its lists in the background
                        const auto mem_after = memory_now();
                        idle_trim_helped = trimmed && orchard::runtime::idle_trim_helped(mem_before, mem_after, before, after);
                        std::ofstream(orchard_root + "\\logs\\runtime.log", std::ios::app)
                            << "Free memory when idle: paused macOS's working set " << before << " MB -> " << after
                            << " MB; Windows available " << (mem_before.avail_phys >> 20) << " MB -> " << (mem_after.avail_phys >> 20)
                            << " MB" << (orchard::runtime::idle_has_page_file(mem_after) ? "" : " (no page file)")
                            << (idle_trim_helped ? "" : "; trimming doesn't help here, shutting down after 10 minutes idle instead") << "\n";
                    }
                }
                const auto mem = memory_now();
                if (orchard::runtime::idle_should_shut_down(tnow - idle_paused_at, idle_trim_helped, mem) &&
                    !installer.busy() && !provisioner.busy() &&
                    !std::filesystem::exists(orchard_root + "\\runtime\\config\\setup-running")) {
                    std::ofstream(orchard_root + "\\logs\\runtime.log", std::ios::app)
                        << "Free memory when idle: shutting paused macOS down (" << (mem.avail_phys >> 20)
                        << " MB available, " << (mem.avail_page_file >> 20) << " MB commit left)\n";
                    idle_paused_at = 0;
                    streamer.set_desktop(false);
                    runtime.resume(e);
                    if (streamer.watching()) streamer.quick("sudo shutdown -h now", nullptr, 5000);
                    runtime.shutdown(e);
                    continue;
                }
            }
            {
                // A runtime trying the virtio disk profile: keep it once macOS is up on it, or put
                // SATA back if it isn't up after 12 minutes (a hard disk boot can take 5).
                static int64_t trial_since = 0;
                int64_t tnow = static_cast<int64_t>(GetTickCount64());
                if (st == orchard::runtime::RtState::Running && runtime.profile_state() == "2-trial") {
                    if (trial_since == 0) trial_since = tnow;
                    if (streamer.watching()) { runtime.confirm_disk_profile(true); trial_since = 0; }
                    else if (tnow - trial_since > 12 * 60 * 1000) { runtime.confirm_disk_profile(false); trial_since = 0; }
                } else {
                    trial_since = 0;
                }
            }
            int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            // Idle = no app window, no install or setup, nothing sent to the runtime for a while
            // (a launch or install step in flight counts as activity). A file switches it off.
            const bool free_memory = std::filesystem::exists(orchard_root + "\\runtime\\config\\idle-shutdown");
            const bool running = st == orchard::runtime::RtState::Running;
            const bool busy = installer.busy() || provisioner.busy() || streamer.launching();
            // While the window reporter reconnects, macOS's window list is empty without its apps
            // having closed: never idle then (seen on a 16 GB PC short of memory: macOS paused under
            // an open Console after the reporter stopped answering for 15 s).
            const bool desktop = streamer.desktop_ready() && streamer.watching();
            const size_t windows = streamer.window_count();
            const int64_t quiet = now - streamer.last_activity_ms();
            const int64_t needed_quiet = orchard::runtime::idle_quiet_needed_ms(free_memory);
            // Setup isn't finished: macOS belongs to setup (no pausing, no Keep apps warm).
            const bool in_setup = !std::filesystem::exists(orchard_root + "\\runtime\\config\\runtime-ready.json") ||
                        std::filesystem::exists(orchard_root + "\\runtime\\config\\setup-running") ||
                        [&] { std::lock_guard<std::mutex> l(provision.mutex); return provision.running; }();
            const bool switched_off = in_setup ||
                        std::filesystem::exists(orchard_root + "\\runtime\\config\\no-autopause");
            const bool idle = !switched_off &&
                        orchard::runtime::runtime_idle_ready(running, desktop, windows, busy, quiet, needed_quiet);
            const auto step = orchard::runtime::idle_step(idle, app_scan_busy.load());
            {
                std::ostringstream s;
                if (st == orchard::runtime::RtState::Paused) s << "paused" << (idle_trimmed_at ? ", memory given back to Windows" : "");
                else if (!idle) s << "not pausing: " << orchard::runtime::idle_blocker(running, desktop, windows, busy, quiet, needed_quiet, switched_off)
                                  << " (quiet " << quiet / 1000 << " s of " << needed_quiet / 1000 << ")";
                else s << "idle " << (idle_since ? (now - idle_since) / 1000 : 0) << " s of " << orchard::runtime::idle_wait_ms(free_memory) / 1000
                       << (step == orchard::runtime::IdleStep::Hold ? ", app check running" : "");
                std::lock_guard<std::mutex> l(g_idle_mu); g_idle_status = s.str();
            }
            {
                // Once per start of macOS, with the setting on: give back what booting filled.
                if (rs.pid != ready_pid) { ready_pid = rs.pid; ready_at = 0; }
                if (running && desktop && !ready_at) ready_at = now;
                if (orchard::runtime::start_trim_due(free_memory && !switched_off && !busy, running, desktop,
                        start_trimmed_pid == rs.pid, ready_at ? now - ready_at : 0, quiet,
                        rs.working_set_mb, static_cast<uint64_t>(runtime_size().second))) {
                    start_trimmed_pid = rs.pid;
                    uint64_t before = 0, after = 0;
                    const auto mem_before = memory_now();
                    const bool trimmed = runtime.trim_memory(&before, &after, false);
                    Sleep(2000);   // Windows moves the pages to its lists in the background
                    const auto mem_after = memory_now();
                    std::ofstream(orchard_root + "\\logs\\runtime.log", std::ios::app)
                        << "Free memory when idle: gave back what macOS's start filled ("
                        << (trimmed ? "" : "not done, ") << windows << " app windows open): working set " << before
                        << " MB -> " << after << " MB; Windows available " << (mem_before.avail_phys >> 20)
                        << " MB -> " << (mem_after.avail_phys >> 20) << " MB\n";
                }
            }
            {
                // Settings > Keep apps warm: once macOS's desktop is up and quiet, start the chosen
                // apps hidden; every few minutes, start again any the user quit. Never while paused
                // (the round needs SSH), and it doesn't count as activity, so pausing still happens.
                const auto warm_ids = orchard::runtime::keep_warm_parse(read_file_text(orchard_root + "\\runtime\\config\\keep-warm"));
                if (warm_ids.empty()) g_keep_warm_kick = false;
                else if (!warm_running.load() &&
                         orchard::runtime::keep_warm_due(running, desktop, in_setup || busy, ready_at ? now - ready_at : 0,
                                                         quiet, warm_pid != rs.pid, now - warm_last, g_keep_warm_kick.load())) {
                    g_keep_warm_kick = false;
                    warm_pid = rs.pid; warm_last = now;
                    warm_running = true;
                    std::thread([&streamer, warm_ids, orchard_root] {
                        const auto started = streamer.keep_warm(warm_ids);
                        if (!started.empty()) {
                            std::ofstream log(orchard_root + "\\logs\\runtime.log", std::ios::app);
                            log << "Keep apps warm: started hidden:";
                            for (const auto& id : started) log << " " << id;
                            log << "\n";
                        }
                        warm_running = false;
                    }).detach();
                }
            }
            if (step == orchard::runtime::IdleStep::Reset) { idle_since = 0; continue; }
            if (idle_since == 0) idle_since = now;
            if (step == orchard::runtime::IdleStep::Hold) continue;   // pause after the app check
            if (now - idle_since > orchard::runtime::idle_wait_ms(free_memory)) {
                idle_since = 0;
                const std::string pending = orchard_root + "\\runtime\\config\\compact-pending";
                const bool requested = orchard::runtime::compact_requested(read_file_text(pending));
                static int compact_tries = 0;
                if (requested && ++compact_tries > 3) {
                    std::error_code rec;   // didn't work 3 times: stop trying, keep the runtime as is
                    std::filesystem::remove(pending, rec);
                }
                if (requested && std::filesystem::exists(pending)) {
                    const auto activity = foreground_requests.load();
                    // Explicit Settings request: give the disk's free space back. Zero the
                    // free space only when QEMU stores zero writes as nothing (else the image would
                    // grow to its full size), then shut down, rewrite the image, start again.
                    std::string qb;
                    bool zeroes = runtime.qmp("{\"execute\":\"query-block\"}", qb, 5000) &&
                                  (qb.find("\"detect_zeroes\": \"on\"") != std::string::npos ||
                                   qb.find("\"detect_zeroes\":\"on\"") != std::string::npos);
                    if (zeroes && streamer.copy_to_guest(orchard_root + "\\src\\orchard-guest\\agent\\orchard-shrink.sh",
                                                         "Library/Caches/Orchard/orchard-shrink.sh"))
                        streamer.guest_exec("zsh ~/Library/Caches/Orchard/orchard-shrink.sh", nullptr, 40 * 60 * 1000);
                    if (orchard::runtime::maintenance_can_shutdown(activity, foreground_requests.load(),
                            streamer.desktop_ready(), streamer.window_count(), installer.busy() || provisioner.busy() || streamer.launching())) {
                        if (streamer.watching()) streamer.quick("sudo shutdown -h now", nullptr, 5000);
                        runtime.shutdown(e);
                        uint64_t b0 = 0, b1 = 0;
                        if (zeroes && runtime.compact(e, &b0, &b1)) {
                            std::error_code rec;
                            std::filesystem::remove(pending, rec);
                            std::ofstream(orchard_root + "\\runtime\\config\\compact-last")
                                << (b0 >> 20) << " MB -> " << (b1 >> 20) << " MB\n";
                        }
                        runtime.ensure_running(e);   // also applies Orchard's QEMU options first
                    }
                    continue;
                }
                if (runtime.pause(e)) idle_paused_at = static_cast<int64_t>(GetTickCount64());
            }
        }
    }).detach();

    // Apps that appear in macOS without Orchard installing them (App Store downloads, an installer
    // run inside macOS) join the library, Start menu and Desktop by themselves. Apps the user
    // took off the library (hidden-apps.txt) stay off.
    std::thread([&] {
        const std::string hidden_file = orchard_root + "\\runtime\\config\\hidden-apps.txt";
        for (;;) {
            Sleep(20000);
            if (!streamer.watching() || streamer.setup_active() || installer.busy() ||
                !std::filesystem::exists(orchard_root + "\\runtime\\config\\runtime-ready.json"))
                continue;
            struct ScanActivity {
                std::atomic<bool>& busy;
                explicit ScanActivity(std::atomic<bool>& b) : busy(b) { busy.store(true); }
                ~ScanActivity() { busy.store(false); }
            } scan_activity(app_scan_busy);
            std::string out;
            if (streamer.quick("(setopt null_glob; for a in /Applications/*.app /Applications/*/*.app; do [ -L \"$a\" ] && continue; "
                               "i=$(defaults read \"$a/Contents/Info\" CFBundleIdentifier 2>/dev/null) && echo \"APP|$i|$a\"; "
                               "done) 2>/dev/null; true", &out, 30000, false) != 0)
                continue;
            std::set<std::string> hidden;
            {
                std::ifstream in(hidden_file);
                for (std::string l; std::getline(in, l);) if (!l.empty()) hidden.insert(l);
            }
            {
                // Hidden entries of apps no longer in macOS (removal finished) are dropped, so a
                // later App Store download of the same app shows up again. Apple's stay hidden.
                std::set<std::string> present, keep;
                std::istringstream ls(out);
                for (std::string l; std::getline(ls, l);) {
                    size_t bar = l.rfind("APP|", 0) == 0 ? l.find('|', 4) : std::string::npos;
                    if (bar != std::string::npos) present.insert(l.substr(4, bar - 4));
                }
                for (auto& h : hidden) if (h.rfind("com.apple.", 0) == 0 || present.count(h)) keep.insert(h);
                if (keep.size() != hidden.size()) {
                    std::ofstream o(hidden_file, std::ios::trunc);
                    for (auto& h : keep) o << h << "\n";
                    hidden.swap(keep);
                }
            }
            // Seed built-in apps, including the manager's System Apps folder. Respect removals;
            // the regular installer imports their real icons and creates the normal shortcuts.
            out = "APP|com.apple.Safari|/Applications/Safari.app\n"
                  "APP|com.apple.AppStore|/System/Applications/App Store.app\n" + out;
            out += "APP|com.apple.finder|/System/Library/CoreServices/Finder.app\n"
                   "APP|com.apple.systempreferences|/System/Applications/System Settings.app\n"
                   "APP|com.apple.Console|/System/Applications/Utilities/Console.app\n"
                   "APP|com.apple.DiskUtility|/System/Applications/Utilities/Disk Utility.app\n";
            std::istringstream lines(out);
            for (std::string l; std::getline(lines, l);) {
                if (!l.empty() && l.back() == '\r') l.pop_back();
                if (l.rfind("APP|", 0) != 0) continue;
                size_t bar = l.find('|', 4);
                if (bar == std::string::npos) continue;
                std::string id = l.substr(4, bar - 4), path = l.substr(bar + 1);
                if (id.empty() || hidden.count(id) || id.rfind("com.orchard.", 0) == 0) continue;   // Orchard's own helpers
                orchard::runtime::AppBundleInfo known;
                bool have;
                { std::lock_guard<std::mutex> lk(apps_mu); have = apps.find(id, known); }
                if (have) continue;
                if (installer.start_builtin(path, false)) break;   // one at a time; the rest next round
            }
        }
    }).detach();

    // Keep the macOS runtime invisible: hide any window QEMU or the GPU library opens.
    // The moment a runtime window is created or shown (an event hook), so macOS's screen never
    // flashes up while it boots; the poll stays as a safety net.
    std::thread([] {
        auto proc = [](HWINEVENTHOOK, DWORD, HWND h, LONG obj, LONG, DWORD, DWORD) {
            if (obj != OBJID_WINDOW || !h || GetAncestor(h, GA_ROOT) != h) return;
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (!ph) return;
            wchar_t img[MAX_PATH] = {};
            DWORD n = MAX_PATH;
            bool qemu = QueryFullProcessImageNameW(ph, 0, img, &n) && n > 22 &&
                        _wcsicmp(img + n - 22, L"qemu-system-x86_64.exe") == 0;
            CloseHandle(ph);
            if (qemu) hide_runtime_windows_once();
        };
        SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, nullptr, proc, 0, 0,
                        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
    }).detach();
    std::thread([] { for (;;) { hide_runtime_windows_once(); Sleep(400); } }).detach();

    // Windows shutting down or restarting: shut macOS down properly first. Killing it mid-flight
    // marks its disk dirty, and the next start then spends many minutes checking the disk.
    std::thread([&] {
        static WindowStreamerHook hook{&streamer, &runtime};
        g_end_hook = &hook;
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = end_session_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"OrchardSessionWatcher";
        RegisterClassExW(&wc);
        // A hidden top-level window: only those receive WM_QUERYENDSESSION.
        HWND h = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"Orchard", WS_POPUP, 0, 0, 0, 0,
                                 nullptr, nullptr, wc.hInstance, nullptr);
        (void)h;
        SetProcessShutdownParameters(0x3FF, 0);   // be asked early, while the network is still up
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    }).detach();

    if (audio.initialize(48000, 2)) {
        std::cout << "[orchardd] WASAPI audio bridge ready on " << audio.device_name() << "\n";
    }

    {
        std::string sf_err;
        shared_folders.add_mapping({"default", orchard::core::resolve_orchard_root() + "\\runtime\\shared", "/Volumes/Orchard-Shared", false}, sf_err);
    }

    SOCKET listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_sock == INVALID_SOCKET) {
        std::cerr << "[orchardd] Failed to create listen socket\n";
        return 1;
    }

    // Prevent child processes (QEMU, reims-ctl, 7z) from inheriting the HTTP listen socket!
    SetHandleInformation(reinterpret_cast<HANDLE>(listen_sock), HANDLE_FLAG_INHERIT, 0);
    int excl = 1;
    setsockopt(listen_sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof(excl));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(17421);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (bind(listen_sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        std::cerr << "[orchardd] Failed to bind 127.0.0.1:17421\n";
        closesocket(listen_sock);
        return 1;
    }
    // The API key (api_auth.hpp): only once the port is ours, so a second orchardd never replaces
    // the running one's key, and before listen(), since clients take "connects" as "ready".
    // Without a key nothing could use the API: don't serve.
    std::string api_key, api_key_error;
    if (!orchard::runtime::publish_api_key(api_key, api_key_error)) {
        std::cerr << "[orchardd] No API key: " << api_key_error << "\n";
        closesocket(listen_sock);
        return 1;
    }
    if (listen(listen_sock, 16) != 0) {
        std::cerr << "[orchardd] Failed to listen on 127.0.0.1:17421\n";
        closesocket(listen_sock);
        return 1;
    }

    std::cout << "[orchardd] Orchard Runtime Daemon listening on http://127.0.0.1:17421\n";

    std::atomic<int> tray_request{-1};
    orchard::runtime::TrayIcon tray;
    tray.start([&](orchard::runtime::TrayAction action) { tray_request.store(static_cast<int>(action)); });
    notifications.set_balloon([&tray](const std::wstring& title, const std::wstring& text) { return tray.notify(title, text); });

    std::mutex api_mutex;
    while (g_running.load()) {
        const auto tray_action = tray_request.exchange(-1);
        if (tray_action == static_cast<int>(orchard::runtime::TrayAction::Open)) {
            wchar_t executable[32768]{}; GetModuleFileNameW(nullptr, executable, 32768);
            const auto manager = std::filesystem::path(executable).parent_path() / "OrchardManager.exe";
            ShellExecuteW(nullptr, L"open", manager.c_str(), nullptr, manager.parent_path().c_str(), SW_SHOWNORMAL);
        } else if (tray_action == static_cast<int>(orchard::runtime::TrayAction::Desktop)) {
            // The Mac desktop (#109): wakes macOS if needed; the window opens once it is up.
            // Not while macOS is being set up or can't start: it would pop up whenever it next did.
            ++foreground_requests;
            std::string start_err;
            const bool was_running = runtime.status().state == orchard::runtime::RtState::Running;
            if (!provisioner.busy() && runtime.ensure_running(start_err)) {
                if (!was_running || !streamer.watching()) streamer.kick();
                streamer.set_desktop(true);
            }
        } else if (tray_action == static_cast<int>(orchard::runtime::TrayAction::StopRuntime)) {
            streamer.set_desktop(false);   // a Mac desktop still waiting for macOS: not any more
            if (!provisioner.busy()) {
                if (streamer.watching()) streamer.quick("sudo shutdown -h now", nullptr, 5000);
                std::string stop_error; runtime.shutdown(stop_error);
            }
        } else if (tray_action == static_cast<int>(orchard::runtime::TrayAction::Quit)) {
            // Finish normal guest shutdown when possible. During setup stop only our
            // supervised children; the image, partial downloads and disk stay on disk.
            streamer.set_desktop(false);
            if (!provisioner.busy()) {
                if (streamer.watching()) streamer.quick("sudo shutdown -h now", nullptr, 5000);
                std::string stop_error; runtime.shutdown(stop_error);
            }
            orchard::runtime::stop_child_processes();
            // A VM can predate this daemon (hot-swap). Its verified QMP endpoint is
            // installation-local; never terminate QEMU processes by their name.
            if (runtime.status().pid) {
                std::string reply;
                orchard::core::QmpUnixClient(runtime.qmp_socket()).execute("{\"execute\":\"quit\"}", reply, 3000);
            }
            HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry);
            wchar_t self[32768]{}; GetModuleFileNameW(nullptr, self, 32768);
            const auto manager = std::filesystem::path(self).parent_path() / "OrchardManager.exe";
            if (snapshot != INVALID_HANDLE_VALUE && Process32FirstW(snapshot, &entry)) do {
                if (_wcsicmp(entry.szExeFile, L"OrchardManager.exe") != 0 ||
                    !orchard::runtime::process_runs_executable(entry.th32ProcessID, manager)) continue;
                HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, entry.th32ProcessID);
                if (!process) continue;
                EnumWindows([](HWND window, LPARAM pid) -> BOOL {
                    DWORD owner = 0; GetWindowThreadProcessId(window, &owner);
                    if (owner == static_cast<DWORD>(pid)) PostMessageW(window, WM_CLOSE, 0, 0);
                    return TRUE;
                }, entry.th32ProcessID);
                if (WaitForSingleObject(process, 3000) == WAIT_TIMEOUT &&
                    orchard::runtime::process_runs_executable(entry.th32ProcessID, manager)) TerminateProcess(process, 0);
                CloseHandle(process);
            } while (Process32NextW(snapshot, &entry));
            if (snapshot != INVALID_HANDLE_VALUE) CloseHandle(snapshot);
            tray.stop(); closesocket(listen_sock);
            // Setup workers may be unwinding after their child process exits. Exit as
            // one process rather than destroy objects still captured by those workers.
            ExitProcess(0);
        }
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(listen_sock, &fds);
        timeval tv{0, 250000};
        if (select(0, &fds, nullptr, nullptr, &tv) <= 0) continue;

        SOCKET client = accept(listen_sock, nullptr, nullptr);
        if (client == INVALID_SOCKET) continue;

        std::string req = read_full_http_request(client);
        if (req.empty()) {
            closesocket(client);
            continue;
        }
        std::istringstream iss(req);
        std::string method, path, query;
        iss >> method >> path;
        std::unique_lock<std::mutex> apps_lock(apps_mu);
        if (auto q = path.find('?'); q != std::string::npos) { query = path.substr(q + 1); path = path.substr(0, q); }

        std::string resp;
        std::lock_guard<std::mutex> lock(api_mutex);

        // A request that fails must not stop Orchard: macOS, the tray and every other request
        // depend on this process.
        try {
            // Web pages, DNS-rebinding sites and macOS (10.0.2.2) are refused here (api_auth.hpp).
            if (orchard::runtime::check_api_request(req, api_key) != orchard::runtime::ApiVerdict::Allow) {
                resp = http_response(403, "Forbidden", "{\"ok\":false,\"error\":\"forbidden\"}");
            } else if (method == "OPTIONS") {
                resp = http_response(204, "No Content", "");
            } else if (method == "GET" && (path == "/" || path == "/index.html")) {
                std::string html = read_file_text(ui_dir + "\\index.html");
                resp = html.empty() ? http_response(404, "Not Found", "UI not found", "text/plain")
                                    : http_response(200, "OK", html, "text/html; charset=utf-8");
            } else if (method == "GET" && (path == "/setup" || path == "/setup.html")) {
                std::string html = read_file_text(ui_dir + "\\setup.html");
                resp = html.empty() ? http_response(404, "Not Found", "Setup not found", "text/plain")
                                    : http_response(200, "OK", html, "text/html; charset=utf-8");
            } else if ((method == "GET" && path == "/api/usb/devices") ||
                       (method == "POST" && (path == "/api/usb/attach" || path == "/api/usb/detach"))) {
                // These QMP devices last only for the current QEMU process.
                static std::string usb_vm_pid;
                static std::set<std::string> attached_usb;
                std::string pid = read_file_text(orchard_root + "\\runtime\\reims-ctl\\vms\\wsm-default\\qemu.pid");
                if (pid != usb_vm_pid) { attached_usb.clear(); usb_vm_pid = pid; }
                std::vector<orchard::runtime::UsbAppleDevice> devices;
                if (!orchard::runtime::enumerate_apple_usb(orchard_root, devices)) {
                    resp = http_response(503, "Service Unavailable", "{\"ok\":false,\"error\":\"USB support is unavailable in this runtime.\"}");
                } else if (method == "GET") {
                    std::ostringstream out; out << "{\"ok\":true,\"devices\":[";
                    bool first = true;
                    for (const auto& d : devices) {
                        const std::string id = std::to_string(d.bus) + "-" + std::to_string(d.address) + "-" + std::to_string(d.product);
                        if (!first) out << ','; first = false;
                        out << "{\"bus\":" << d.bus << ",\"address\":" << d.address << ",\"product\":" << d.product
                            << ",\"vendor\":" << d.vendor << ",\"kind\":\"" << (d.bluetooth ? "bluetooth" : "apple") << "\""
                            << ",\"attached\":" << (attached_usb.count(id) ? "true" : "false") << '}';
                    }
                    out << "]}"; resp = http_response(200, "OK", out.str());
                } else {
                    unsigned bus = 0, address = 0, product = 0, vendor = 0x05ac; std::string extra;
                    std::istringstream body(extract_http_body(req));
                    bool valid = bool(body >> bus >> address >> product) && bus <= 255 && address <= 255 && product <= 65535;
                    if (valid && (body >> vendor)) valid = vendor <= 65535 && !(body >> extra);
                    unsigned found = 0;
                    for (const auto& d : devices) if (d.bus == bus && d.address == address && d.product == product && d.vendor == vendor) ++found;
                    const std::string id = std::to_string(bus) + "-" + std::to_string(address) + "-" + std::to_string(product);
                    const std::string qid = "orchardusb_" + std::to_string(bus) + "_" + std::to_string(address) + "_" + std::to_string(product);
                    bool attach = path == "/api/usb/attach";
                    if (!valid || (found != 1 && attach) || pid.empty() ||
                        std::filesystem::exists(orchard_root + "\\runtime\\config\\setup-running") ||
                        (attach && attached_usb.count(id)) || (!attach && !attached_usb.count(id))) {
                        resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Device unavailable. Refresh the list and start macOS.\"}");
                    } else {
                        const std::string command = attach ?
                            "{\"execute\":\"device_add\",\"arguments\":{\"driver\":\"usb-host\",\"bus\":\"xhci.0\",\"id\":\"" + qid + "\",\"hostbus\":" + std::to_string(bus) + ",\"hostaddr\":" + std::to_string(address) + ",\"vendorid\":" + std::to_string(vendor) + ",\"productid\":" + std::to_string(product) + "}}" :
                            "{\"execute\":\"device_del\",\"arguments\":{\"id\":\"" + qid + "\"}}";
                        std::string result;
                        orchard::core::QmpUnixClient qmp(orchard_root + "\\runtime\\reims-ctl\\vms\\wsm-default\\qmp.sock");
                        bool ok = qmp.execute(command, result, 10000) && result.find("\"return\"") != std::string::npos;
                        if (!ok && attach) {
                            // Bus/address as QEMU's libusb backend sees them may still differ (a
                            // re-plugged phone): the one matching device by vendor and product id.
                            unsigned same = 0;
                            for (const auto& d : devices) if (d.vendor == vendor && d.product == product) ++same;
                            if (same == 1) {
                                const std::string by_id = "{\"execute\":\"device_add\",\"arguments\":{\"driver\":\"usb-host\",\"bus\":\"xhci.0\",\"id\":\"" + qid +
                                    "\",\"vendorid\":" + std::to_string(vendor) + ",\"productid\":" + std::to_string(product) + "}}";
                                result.clear();
                                ok = qmp.execute(by_id, result, 10000) && result.find("\"return\"") != std::string::npos;
                            }
                        }
                        if (!ok) std::cerr << "[orchardd] USB " << (attach ? "attach" : "detach") << " failed: " << result << "\n";
                        if (ok) { if (attach) attached_usb.insert(id); else attached_usb.erase(id); }
                        resp = http_response(ok ? 200 : 409, ok ? "OK" : "Conflict", ok ? "{\"ok\":true}" :
                            "{\"ok\":false,\"error\":\"Could not connect the device. It may need a compatible WinUSB driver or be in use by Windows.\"}");
                    }
                }
            } else if (method == "GET" && path == "/api/setup/plan") {
                auto p = provisioner.plan();
                const auto storage_utf8 = orchard::runtime::runtime_storage_path(orchard_root).u8string();
                std::ostringstream o;
                o << "{\"reuse_installer\":" << (p.reuse_installer ? "true" : "false")
                  << ",\"whpx_ready\":" << (p.whpx_ready ? "true" : "false")
                  << ",\"whpx_problem\":\"" << json_escape_str(p.whpx_problem) << "\""
                  << ",\"emulated\":" << (p.emulated ? "true" : "false")
                  << ",\"macos_name\":\"" << json_escape_str(p.macos_name) << "\""
                  << ",\"download_bytes\":" << p.download_bytes
                  << ",\"disk_needed_bytes\":" << p.disk_needed_bytes
                  << ",\"free_bytes\":" << p.free_bytes
                  << ",\"drive\":\"" << json_escape_str(p.drive) << "\""
                  << ",\"drive_kind\":\"" << p.drive_kind << "\""
                  << ",\"fast_drive\":\"" << json_escape_str(p.fast_drive) << "\""
                  << ",\"fast_drive_kind\":\"" << p.fast_drive_kind << "\""
                  << ",\"fast_drive_free\":" << p.fast_drive_free
                  << ",\"storage_path\":\"" << json_escape_str(std::string(reinterpret_cast<const char*>(storage_utf8.data()), storage_utf8.size())) << "\""
                  << ",\"checks\":" << provisioner.checks_json(p)
                  << ",\"minutes\":" << p.minutes << "}";
                resp = http_response(200, "OK", o.str());
            } else if ((method == "GET" && path == "/api/storage/health") || (method == "POST" && path == "/api/storage/reset")) {
                // Storage chosen on a drive that is gone (#148): say so, and put it back to the default on request.
                std::string error;
                if (method == "POST") {
                    std::error_code sec;
                    if (provisioner.busy() || runtime.status().pid || std::filesystem::exists(orchard_root + "\\runtime\\config\\setup-running", sec))
                        error = "Stop setup and macOS before resetting the storage location.";
                    else orchard::runtime::reset_runtime_storage(orchard_root, error);
                }
                const auto health = orchard::runtime::check_runtime_storage(orchard_root);
                const auto where = health.location.u8string();
                resp = http_response(error.empty() ? 200 : 409, error.empty() ? "OK" : "Conflict",
                    std::string("{\"ok\":") + (health.ok ? "true" : "false") + ",\"drive_missing\":" + (health.drive_missing ? "true" : "false") +
                    ",\"problem\":\"" + orchard::runtime::storage_problem_id(health.problem) + "\",\"retry_first\":" + (health.retry_first ? "true" : "false") +
                    ",\"location\":\"" + json_escape_str(std::string(reinterpret_cast<const char*>(where.data()), where.size())) +
                    "\",\"message\":\"" + json_escape_str(health.message) + "\",\"error\":\"" + json_escape_str(error) + "\"}");
            } else if (method == "POST" && path == "/api/setup/enable-hypervisor") {
                // Setup's "Turn it on": Windows Hypervisor Platform needs an administrator, so DISM runs
                // in its own console behind one UAC prompt, and says to restart when it is done. This
                // returns once the prompt is answered.
                const std::wstring args =
                    L"/c dism.exe /online /enable-feature /featurename:HypervisorPlatform /all /norestart"
                    L" & echo. & echo When it says the operation completed, restart Windows and open Orchard again. & pause";
                wchar_t sysdir[MAX_PATH] = {};
                GetSystemDirectoryW(sysdir, MAX_PATH);
                const std::wstring cmd_exe = std::wstring(sysdir) + L"\\cmd.exe";
                SHELLEXECUTEINFOW sei{}; sei.cbSize = sizeof(sei);
                sei.fMask = SEE_MASK_NOASYNC;
                sei.lpVerb = L"runas"; sei.lpFile = cmd_exe.c_str(); sei.lpParameters = args.c_str(); sei.nShow = SW_SHOWNORMAL;
                const bool started = ShellExecuteExW(&sei) != FALSE;
                resp = http_response(200, "OK", started ? "{\"ok\":true}"
                                                        : "{\"ok\":false,\"error\":\"Windows Hypervisor Platform wasn't turned on: the administrator prompt was cancelled.\"}");
            } else if (method == "POST" && path == "/api/setup/storage") {
                std::string error;
                if (provisioner.busy() || runtime.status().pid || std::filesystem::exists(orchard_root + "\\runtime\\config\\setup-running")) {
                    error = "Stop setup before changing its storage location.";
                } else {
                    const auto selected = pick_storage_folder();
                    if (selected.empty()) {
                        resp = http_response(200, "OK", "{\"ok\":false,\"cancelled\":true}");
                    } else if (orchard::runtime::select_runtime_storage(orchard_root, std::filesystem::u8path(selected) / "Orchard-Runtime", error)) {
                        resp = http_response(200, "OK", "{\"ok\":true}");
                    }
                }
                if (!error.empty()) resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"" + json_escape_str(error) + "\"}");
            } else if (method == "GET" && path == "/api/setup/progress") {
                resp = http_response(200, "OK", provisioner.to_json());
            } else if (method == "POST" && path == "/api/setup/begin") {
                std::string body = extract_http_body(req);
                bool accepted = body.find("\"license_accepted\":true") != std::string::npos;
                std::string err;
                if (provisioner.begin(accepted, err)) resp = http_response(200, "OK", "{\"ok\":true}");
                else resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"" + json_escape_str(err) + "\"}");
            } else if (method == "POST" && path == "/api/setup/repair") {
                // Re-runs macOS's first-boot setup for Orchard (account, key, auto-login, sudo) on an
                // installed runtime. Body: "<vm> <ssh port>" (default "wsm-default 2222"); another
                // VM is for testing the step on a copy. Progress: GET /api/setup/progress.
                std::string body = extract_http_body(req), vm_name = "wsm-default";
                int port = 2222;
                {
                    std::istringstream in(body);
                    std::string v; int p = 0;
                    if (in >> v) vm_name = v;
                    if (in >> p && p > 0 && p < 65536) port = p;
                }
                bool safe = !vm_name.empty() && vm_name.size() < 40;
                for (char c : vm_name) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_')) safe = false;
                std::string err = safe ? "" : "Bad runtime name.";
                if (safe && provisioner.repair_first_boot(vm_name, port, err)) resp = http_response(200, "OK", "{\"ok\":true}");
                else resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"" + json_escape_str(err) + "\"}");
            } else if (method == "GET" && path.rfind("/ui/", 0) == 0 &&
                       path.find("..") == std::string::npos && path.find('\\') == std::string::npos &&
                       std::filesystem::is_regular_file(ui_dir + "\\" + path.substr(4))) {
                // Any file of the UI folder (styles, scripts, images), typed by extension.
                std::string name = path.substr(4);
                std::ifstream f(ui_dir + "\\" + name, std::ios::binary);
                std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                auto ext = std::filesystem::path(name).extension().string();
                const char* ct = ext == ".css" ? "text/css; charset=utf-8"
                               : ext == ".js" ? "application/javascript; charset=utf-8"
                               : ext == ".png" ? "image/png"
                               : ext == ".svg" ? "image/svg+xml"
                               : ext == ".webp" ? "image/webp" : "application/octet-stream";
                resp = http_response(200, "OK", data, ct);
            } else if (method == "GET" && path == "/ui/setup.js") {
                resp = http_response(200, "OK", read_file_text(ui_dir + "\\setup.js"), "application/javascript; charset=utf-8");
            } else if (method == "GET" && path == "/api/apps/icon") {
                std::string id = query.rfind("id=", 0) == 0 ? url_decode(query.substr(3)) : "";
                orchard::runtime::AppBundleInfo info;
                std::string png;
                if (!id.empty() && apps.find(id, info)) png = icon_png_cached(orchard_root, info);
                // Apps that ship with macOS have icons before they are added (#141).
                bool safe_id = !id.empty() && id.size() < 200;
                for (char c : id) safe_id &= std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_';
                if (png.empty() && safe_id) png = read_file_text(orchard_root + "\\runtime\\apps\\icons\\system\\" + id + ".png");
                resp = png.empty() ? http_response(404, "Not Found", "", "text/plain")
                                   : http_response(200, "OK", png, "image/png");
            } else if (method == "POST" && path == "/api/diagnostics/export") {
                std::string out;
                bool ok = export_diagnostics(orchard_root, out);
                if (ok) {
                    // Shown in Explorer, selected: ready to drag into an email or chat.
                    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, out.c_str(), -1, nullptr, 0), L'\0');
                    if (!w.empty()) {
                        MultiByteToWideChar(CP_UTF8, 0, out.c_str(), -1, w.data(), static_cast<int>(w.size()));
                        w.pop_back();
                        ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + w + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
                    }
                }
                resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") +
                                     ",\"path\":\"" + json_escape_str(out) + "\"}");
            } else if (method == "GET" && path == "/ui/styles.css") {
                resp = http_response(200, "OK", read_file_text(ui_dir + "\\styles.css"), "text/css; charset=utf-8");
            } else if (method == "GET" && path == "/ui/app.js") {
                resp = http_response(200, "OK", read_file_text(ui_dir + "\\app.js"), "application/javascript; charset=utf-8");
            } else if (method == "GET" && path == "/api/health") {
                resp = http_response(200, "OK", std::string("{\"status\":\"ok\",\"version\":\"") + orchard::kOrchardVersion + "\",\"service\":\"orchardd\"}");
            } else if (int share_status = 0; path.rfind("/api/share", 0) == 0 &&
                       share_ctl.handle(method, path, extract_http_body(req), share_status, resp)) {
                // /api/share...: what macOS sees of Windows (share_settings.hpp). Questions on the
                // Windows desktop run on a thread of their own; this answers at once (202 = pending).
                resp = http_response(share_status, share_status == 200 ? "OK" : share_status == 202 ? "Accepted"
                                     : share_status == 400 ? "Bad Request" : share_status == 403 ? "Forbidden"
                                     : share_status == 404 ? "Not Found" : share_status == 409 ? "Conflict" : "Internal Server Error", resp);
            } else if (method == "GET" && path == "/api/system/storage") {
                // Follow links: the runtime's disk may live on another drive than Orchard itself.
                std::string where = orchard_root;
                HANDLE fh = CreateFileA((orchard_root + "\\runtime\\reims-ctl\\vms\\wsm-default\\disk.qcow2").c_str(), 0,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
                if (fh != INVALID_HANDLE_VALUE) {
                    char fin[MAX_PATH * 2] = {};
                    DWORD fl = GetFinalPathNameByHandleA(fh, fin, sizeof(fin), FILE_NAME_NORMALIZED);
                    // "\\?\D:\Orchard-Runtime\..." -> "D:\...": the drive letter and probe_storage need it bare.
                    if (fl > 6 && fl < sizeof(fin)) where = orchard::runtime::strip_extended_path_prefix(fin);
                    CloseHandle(fh);
                }
                auto st = probe_storage(where);
                bool slow = st.spinning;   // a USB SSD is fine; a spinning disk is what hurts
                resp = http_response(200, "OK", "{\"drive\":\"" + json_escape_str(where.substr(0, 2)) + "\",\"bus\":\"" + st.bus +
                                     "\",\"spinning\":" + (st.spinning ? "true" : "false") + ",\"slow\":" + (slow ? "true" : "false") + "}");
            } else if (method == "GET" && path == "/api/system") {
                auto rep = orchard::core::probe_host_system(orchard_root);
                resp = http_response(200, "OK", orchard::core::host_report_to_json(rep));
            } else if (method == "GET" && path == "/api/vm/status") {
                auto st = vm.status(guest_bridge.is_connected());
                auto rt = runtime.status();
                std::ostringstream body;
                // Runtime state comes from the single runtime owner (reims-ctl); "ready" additionally
                // requires the in-guest helper to be connected.
                std::string state = orchard::runtime::rt_state_name(rt.state);
                if (rt.state == orchard::runtime::RtState::Running && !streamer.desktop_ready()) state = "waiting_for_guest";
                if (rt.state == orchard::runtime::RtState::Running && streamer.setup_active() && streamer.setup_needs_attention()) state = "setup_attention";
                // Windows' free memory: under ~1 GB, Windows may page macOS's memory out and Mac apps slow down.
                MEMORYSTATUSEX host_mem{}; host_mem.dwLength = sizeof(host_mem);
                const uint64_t host_free_mib = GlobalMemoryStatusEx(&host_mem) ? host_mem.ullAvailPhys / (1024 * 1024) : 0;
                body << "{\"state\":\"" << state << "\",\"working_set_mb\":" << rt.working_set_mb
                     << ",\"host_free_mib\":" << host_free_mib
                     << ",\"legacy_state\":\"" << vm_state_to_string(st.state)
                     << "\",\"pid\":" << rt.pid
                     << ",\"exit_code\":" << st.last_exit_code
                     << ",\"uptime_ms\":" << st.uptime_ms
                     << ",\"qmp_reachable\":" << (rt.qmp_reachable ? "true" : "false")
                     << ",\"guest_connected\":" << (streamer.watching() ? "true" : "false")
                     << ",\"open_windows\":" << streamer.window_count()
                     << ",\"idle\":\"" << json_escape_str(idle_status()) << "\""
                     << ",\"last_error\":\"" << json_escape_str(st.last_error) << "\""
                     << ",\"qemu_log_tail\":\"" << json_escape_str(vm.read_qemu_log_tail(25)) << "\""
                     << ",\"vcpus\":" << runtime_size().first
                     << ",\"ram_mb\":" << runtime_size().second
                     << ",\"headless\":" << (vm_cfg.headless ? "true" : "false")
                     << ",\"reims_vgpu\":" << (vm_cfg.enable_reims_vgpu ? "true" : "false")
                     << ",\"compositor_gpu\":\"" << json_escape_str(compositor.gpu_adapter_name())
                     << "\",\"audio_device\":\"" << json_escape_str(audio.device_name())
                     << "\"}";
                resp = http_response(200, "OK", body.str());
            } else if (method == "GET" && path == "/api/vm/log") {
                resp = http_response(200, "OK", "{\"log\":\"" + json_escape_str(vm.read_qemu_log_tail(100)) + "\"}");
            } else if (method == "POST" && path == "/api/vm/start") {
                ++foreground_requests;
                std::string start_err;
                uint64_t ms = 0;
                if (runtime.ensure_running(start_err, &ms)) {
                    resp = http_response(200, "OK", "{\"ok\":true,\"state\":\"" + std::string(orchard::runtime::rt_state_name(runtime.status().state)) + "\",\"ms\":" + std::to_string(ms) + "}");
                } else {
                    resp = http_response(500, "Internal Server Error",
                                         "{\"ok\":false,\"error\":\"" + json_escape_str(start_err) + "\"}");
                }
            } else if (method == "POST" && path == "/api/vm/sleep") {
                // Pause: no CPU use, apps open again in seconds.
                streamer.set_desktop(false);
                std::string e; bool ok = runtime.pause(e);
                resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
            } else if (method == "POST" && path == "/api/vm/stop") {
                // A real OS shutdown first: macOS's normal "quit apps" shutdown waits forever on an
                // unsaved-document dialog nobody can see, and then the runtime gets powered off.
                streamer.set_desktop(false);
                if (streamer.watching()) streamer.quick("sudo shutdown -h now", nullptr, 5000);
                std::string e; bool ok = runtime.shutdown(e);
                resp = http_response(ok ? 200 : 500, ok ? "OK" : "Internal Server Error", ok ? "{\"ok\":true,\"state\":\"stopped\"}" : "{\"ok\":false,\"error\":\"" + json_escape_str(e) + "\"}");
            } else if (method == "GET" && path == "/api/settings/auto-start") {
                resp = http_response(200, "OK", std::string("{\"enabled\":") + (std::filesystem::exists(auto_start_file) ? "true" : "false") + "}");
            } else if (method == "POST" && path == "/api/settings/auto-start") {
                const std::string value = extract_http_body(req);
                if (value != "on" && value != "off") resp = http_response(400, "Bad Request", "{\"ok\":false}");
                else {
                    const bool enabled = value == "on";
                    std::error_code ec;
                    if (enabled) { std::filesystem::create_directories(std::filesystem::path(auto_start_file).parent_path(), ec); }
                    bool ok = !ec && configure_startup(enabled);
                    if (ok && enabled) { std::ofstream f(auto_start_file); ok = static_cast<bool>(f); }
                    else if (ok) { std::filesystem::remove(auto_start_file, ec); ok = !ec; }
                    if (!ok && enabled) configure_startup(false);
                    resp = http_response(ok ? 200 : 500, ok ? "OK" : "Internal Server Error", ok ? "{\"ok\":true}" : "{\"ok\":false}");
                }
            } else if (method == "GET" && path == "/api/settings/ui-scale") {
                resp = http_response(200, "OK", "{\"setting\":\"" + ui_scale_setting() + "\",\"scale\":" +
                                     std::to_string(static_cast<int>(std::lround(compositor.ui_scale() * 100))) +
                                     ",\"windows\":" + std::to_string(static_cast<int>(std::lround(GetDpiForSystem() * 100.0 / 96))) + "}");
            } else if (method == "POST" && path == "/api/settings/ui-scale") {
                std::string value = extract_http_body(req);
                const int pct = std::atoi(value.c_str());
                if (value == "auto" || (pct >= 100 && pct <= 300 && pct % 25 == 0)) {
                    std::error_code uec;
                    std::filesystem::create_directories(orchard_root + "\\runtime\\config", uec);
                    std::ofstream(orchard_root + "\\runtime\\config\\ui-scale") << (value == "auto" ? "auto" : std::to_string(pct)) << "\n";
                    apply_ui_scale();
                    resp = http_response(200, "OK", "{\"ok\":true}");
                } else {
                    resp = http_response(400, "Bad Request", "{\"ok\":false}");
                }
            } else if (method == "GET" && path == "/api/settings/idle-shutdown") {
                MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms);
                GlobalMemoryStatusEx(&ms);
                resp = http_response(200, "OK", std::string("{\"enabled\":") +
                                     (std::filesystem::exists(orchard_root + "\\runtime\\config\\idle-shutdown") ? "true" : "false") +
                                     ",\"host_mib\":" + std::to_string(ms.ullTotalPhys >> 20) + "}");
            } else if (method == "POST" && path == "/api/settings/idle-shutdown") {
                const std::string value = extract_http_body(req);
                std::error_code iec;
                const std::string marker = orchard_root + "\\runtime\\config\\idle-shutdown";
                if (value == "on") { std::filesystem::create_directories(orchard_root + "\\runtime\\config", iec); std::ofstream(marker) << "on\n"; }
                else if (value == "off") std::filesystem::remove(marker, iec);
                resp = value == "on" || value == "off" ? http_response(200, "OK", "{\"ok\":true}") : http_response(400, "Bad Request", "{\"ok\":false}");
            } else if (method == "GET" && path == "/api/settings/keep-warm") {
                const auto ids = orchard::runtime::keep_warm_parse(read_file_text(orchard_root + "\\runtime\\config\\keep-warm"));
                resp = http_response(200, "OK", "{\"apps\":" + orchard::runtime::keep_warm_json(ids) +
                                     ",\"max\":" + std::to_string(orchard::runtime::kKeepWarmMax) + "}");
            } else if (method == "POST" && path == "/api/settings/keep-warm") {
                // Body: the bundle ids, one per line (empty: none). Every one must be valid.
                bool rejected = false;
                const auto ids = orchard::runtime::keep_warm_parse(extract_http_body(req), &rejected);
                const std::string file = orchard_root + "\\runtime\\config\\keep-warm";
                std::error_code kec;
                bool ok = !rejected;
                if (ok && ids.empty()) { std::filesystem::remove(file, kec); ok = !kec; }
                else if (ok) {
                    std::filesystem::create_directories(orchard_root + "\\runtime\\config", kec);
                    std::ofstream f(file, std::ios::binary | std::ios::trunc);
                    f << orchard::runtime::keep_warm_format(ids);
                    ok = static_cast<bool>(f);
                }
                if (ok) g_keep_warm_kick = true;
                resp = ok ? http_response(200, "OK", "{\"ok\":true,\"apps\":" + orchard::runtime::keep_warm_json(ids) + "}")
                          : rejected ? http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Choose up to 3 Mac apps from your library.\"}")
                                     : http_response(500, "Internal Server Error", "{\"ok\":false,\"error\":\"Couldn't save the setting.\"}");
            } else if (method == "GET" && path == "/api/settings/windows-programs") {
                // What's installed in macOS (the app's OrchardWineVersion), and any setup running.
                std::string installed, state, stage, error;
                {
                    std::lock_guard<std::mutex> lk(wine_setup.mu);
                    state = wine_setup.state; stage = wine_setup.stage; error = wine_setup.error;
                }
                const bool up = streamer.watching();
                if (up && state != "working") {
                    std::string v;
                    if (streamer.quick("defaults read '/Applications/Windows Programs.app/Contents/Info' OrchardWineVersion 2>/dev/null", &v, 5000, false) == 0) {
                        while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.pop_back();
                        installed = v.substr(0, 100);
                    }
                }
                resp = http_response(200, "OK", std::string("{\"macos\":") + (up ? "true" : "false") +
                    ",\"installed\":\"" + json_escape_str(installed) + "\",\"state\":\"" + state +
                    "\",\"stage\":\"" + json_escape_str(stage) + "\",\"error\":\"" + json_escape_str(error) + "\"}");
            } else if (method == "POST" && path == "/api/settings/windows-programs") {
                // Body: "install" (or update) / "remove". macOS must be running.
                const std::string action = extract_http_body(req);
                if (action != "install" && action != "remove") resp = http_response(400, "Bad Request", "{\"ok\":false}");
                else if (!streamer.watching()) resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"Start macOS first.\"}");
                else if (!wine_setup_start(action == "remove")) resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"Already working on it.\"}");
                else resp = http_response(200, "OK", "{\"ok\":true}");
            } else if (method == "GET" && path == "/api/settings/graphics") {
                // Settings > Graphics: the choice, what vm.toml has macOS on now, and what this PC can do.
                const auto gpu = orchard::core::probe_primary_gpu();
                const bool card_ok = gpu.vulkan_supported &&
                    (gpu.vulkan_api_major > 1 || (gpu.vulkan_api_major == 1 && gpu.vulkan_api_minor >= 3));
                const std::string toml = read_file_text(runtime.vm_dir() + "\\vm.toml");
                const unsigned host_threads = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
                resp = http_response(200, "OK", std::string("{\"mode\":\"") + orchard::runtime::graphics_mode_name(orchard::runtime::read_graphics_mode(orchard_root)) +
                    "\",\"current\":" + (toml.empty() ? std::string("null") : "\"" + std::string(orchard::runtime::graphics_name(orchard::runtime::toml_graphics(toml))) + "\"") +
                    ",\"card\":\"" + json_escape_str(gpu.name) + "\",\"vulkan\":\"" +
                    (gpu.vulkan_supported ? std::to_string(gpu.vulkan_api_major) + "." + std::to_string(gpu.vulkan_api_minor) : std::string()) +
                    "\",\"card_ok\":" + (card_ok ? "true" : "false") +
                    ",\"software_available\":" + (orchard::runtime::software_metal_available(orchard_root) ? "true" : "false") +
                    ",\"software_refused\":" + (std::filesystem::exists(orchard::runtime::software_metal_refused_file(orchard_root)) ? "true" : "false") +
                    ",\"limit\":" + (std::filesystem::exists(orchard::runtime::software_metal_limit_file(orchard_root)) ? "true" : "false") +
                    ",\"limit_threads\":" + std::to_string(orchard::runtime::software_metal_thread_cap(host_threads)) +
                    ",\"host_threads\":" + std::to_string(host_threads) +
                    ",\"running\":" + (runtime.status().pid ? "true" : "false") + "}");
            } else if (method == "POST" && path == "/api/settings/graphics") {
                // Body: auto | card | software | basic. Applies at macOS's next start.
                orchard::runtime::GraphicsMode m;
                std::string gerr;
                if (!orchard::runtime::parse_graphics_mode(extract_http_body(req), m)) gerr = "Unknown graphics mode.";
                else if (m == orchard::runtime::GraphicsMode::Card) {
                    const auto gpu = orchard::core::probe_primary_gpu();
                    if (!(gpu.vulkan_supported && (gpu.vulkan_api_major > 1 || (gpu.vulkan_api_major == 1 && gpu.vulkan_api_minor >= 3))))
                        gerr = (gpu.name.empty() ? std::string("This PC's graphics card") : gpu.name) + " doesn't have Vulkan 1.3, which Orchard's graphics on the card need.";
                } else if (m == orchard::runtime::GraphicsMode::Software && !orchard::runtime::software_metal_available(orchard_root))
                    gerr = "This installation doesn't have the software Metal files. Reinstall Orchard to get them.";
                if (gerr.empty() && !orchard::runtime::write_graphics_mode(orchard_root, m)) gerr = "Orchard couldn't save the setting.";
                if (gerr.empty()) {
                    // Choosing software Metal (or Auto) again gives it another try after a refusal.
                    if (m == orchard::runtime::GraphicsMode::Software || m == orchard::runtime::GraphicsMode::Auto) {
                        std::error_code gec;
                        std::filesystem::remove(orchard::runtime::software_metal_refused_file(orchard_root), gec);
                    }
                    resp = http_response(200, "OK", std::string("{\"ok\":true,\"restart_needed\":") + (runtime.status().pid ? "true" : "false") + "}");
                } else {
                    resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"" + json_escape_str(gerr) + "\"}");
                }
            } else if (method == "POST" && path == "/api/settings/software-metal-limit") {
                const std::string value = extract_http_body(req);
                std::error_code lec;
                const std::string marker = orchard::runtime::software_metal_limit_file(orchard_root);
                if (value == "on") { std::filesystem::create_directories(orchard_root + "\\runtime\\config", lec); std::ofstream(marker) << "on\n"; }
                else if (value == "off") std::filesystem::remove(marker, lec);
                resp = value == "on" || value == "off"
                    ? http_response(200, "OK", std::string("{\"ok\":true,\"restart_needed\":") + (runtime.status().pid ? "true" : "false") + "}")
                    : http_response(400, "Bad Request", "{\"ok\":false}");
            } else if (method == "GET" && path == "/api/settings/resources") {
                int cpus = 4; uint64_t mib = 5120;
                runtime.resources(cpus, mib);
                MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms);
                GlobalMemoryStatusEx(&ms);
                const uint64_t host_mib = ms.ullTotalPhys >> 20;
                const int host_cpus = static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
                // Leave Windows at least 4 GB (or a third of a small PC's memory); macOS needs 4 GB.
                const uint64_t max_mib = std::max<uint64_t>(4096, std::min<uint64_t>(host_mib - std::max<uint64_t>(4096, host_mib / 3), 65536)) / 1024 * 1024;
                const int max_cpus = std::max(2, std::min(host_cpus, 16));
                resp = http_response(200, "OK", "{\"cpus\":" + std::to_string(cpus) + ",\"memory_mib\":" + std::to_string(mib) +
                                     ",\"host_cpus\":" + std::to_string(host_cpus) + ",\"host_mib\":" + std::to_string(host_mib) +
                                     ",\"max_cpus\":" + std::to_string(max_cpus) + ",\"max_mib\":" + std::to_string(max_mib) +
                                     ",\"running\":" + (runtime.status().pid ? "true" : "false") + "}");
            } else if (method == "POST" && path == "/api/settings/resources") {
                // Body: "<cpus> <memory MiB>". Checked against this PC; applied at the next start.
                std::istringstream in(extract_http_body(req));
                long long cpus = 0, mib = 0;
                in >> cpus >> mib;
                MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms);
                GlobalMemoryStatusEx(&ms);
                const uint64_t host_mib = ms.ullTotalPhys >> 20;
                const long long host_cpus = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
                const long long max_mib = static_cast<long long>(std::max<uint64_t>(4096, std::min<uint64_t>(host_mib - std::max<uint64_t>(4096, host_mib / 3), 65536)));
                std::string res_err;
                if (cpus < 2 || cpus > std::min<long long>(16, std::max<long long>(2, host_cpus))) res_err = "Choose between 2 and " + std::to_string(std::min<long long>(16, std::max<long long>(2, host_cpus))) + " CPU cores.";
                else if (mib < 4096 || mib > max_mib) res_err = "Choose between 4 GB and " + std::to_string(max_mib / 1024) + " GB of memory.";
                if (res_err.empty() && runtime.set_resources(static_cast<int>(cpus), static_cast<uint64_t>(mib / 256 * 256), res_err)) {
                    const bool running = runtime.status().pid != 0;
                    resp = http_response(200, "OK", std::string("{\"ok\":true,\"restart_needed\":") + (running ? "true" : "false") + "}");
                } else {
                    resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"" + json_escape_str(res_err) + "\"}");
                }
            } else if (method == "GET" && path == "/api/update/status") {
                resp = http_response(200, "OK", updater.state_json());
            } else if (method == "POST" && path == "/api/update/check") {
                updater.check_async();
                resp = http_response(200, "OK", "{\"ok\":true}");
            } else if (method == "POST" && path == "/api/update/auto") {
                const std::string value = extract_http_body(req);
                if (value != "on" && value != "off") resp = http_response(400, "Bad Request", "{\"ok\":false}");
                else { updater.set_automatic(value == "on"); resp = http_response(200, "OK", "{\"ok\":true}"); }
            } else if (method == "POST" && path == "/api/update/channel") {
                // Settings > Updates > Beta versions: "beta" or "stable"; checks again for the new channel.
                const std::string value = extract_http_body(req);
                std::string cerr;
                if (value != "beta" && value != "stable") resp = http_response(400, "Bad Request", "{\"ok\":false}");
                else if (!updater.set_beta_channel(value == "beta", cerr))
                    resp = http_response(500, "Internal Server Error", "{\"ok\":false,\"error\":\"" + json_escape_str(cerr) + "\"}");
                else {
                    if (updater.state().enabled) updater.check_async();
                    resp = http_response(200, "OK", "{\"ok\":true}");
                }
            } else if (method == "GET" && path == "/api/update/restore-point") {
                // The restore point taken at the first start after the last Orchard update, if any.
                const auto snap = orchard::runtime::update_snapshot_info(orchard_root);
                resp = http_response(200, "OK", std::string("{\"exists\":") + (snap.exists ? "true" : "false") +
                    ",\"from_version\":\"" + json_escape_str(snap.from_version) + "\",\"to_version\":\"" + json_escape_str(snap.to_version) +
                    "\",\"created_unix\":" + std::to_string(snap.created_unix) + "}");
            } else if (method == "POST" && (path == "/api/update/restore-point/restore" || path == "/api/update/restore-point/remove")) {
                // Restore puts macOS's disk and settings back as they were before the update (everything
                // done in macOS since is lost; Orchard itself stays at its version). Remove frees the
                // space it holds. Both need macOS shut down, which this does first.
                const bool restore = path == "/api/update/restore-point/restore";
                std::string rerr;
                if (provisioner.busy() || installer.busy()) rerr = "Wait until setup or the app installation has finished.";
                if (rerr.empty() && runtime.status().pid) {
                    streamer.set_desktop(false);
                    if (streamer.watching()) streamer.quick("sudo shutdown -h now", nullptr, 5000);
                    if (!runtime.shutdown(rerr) && rerr.empty()) rerr = "macOS didn't shut down.";
                }
                if (rerr.empty()) {
                    const bool ok = restore ? orchard::runtime::restore_update_snapshot(orchard_root, rerr)
                                            : orchard::runtime::remove_update_snapshot(orchard_root, rerr);
                    std::ofstream(orchard_root + "\\logs\\runtime.log", std::ios::app)
                        << "Settings > Updates: restore point " << (restore ? "restored" : "removed") << (ok ? "" : " failed: " + rerr) << "\n";
                    if (ok) rerr.clear();
                    else if (rerr.empty()) rerr = "It didn't work.";
                }
                resp = rerr.empty() ? http_response(200, "OK", "{\"ok\":true}")
                                    : http_response(409, "Conflict", "{\"ok\":false,\"error\":\"" + json_escape_str(rerr) + "\"}");
            } else if (method == "POST" && path == "/api/update/install") {
                // The installer replaces Orchard's programs only while macOS is stopped: shut it down
                // the same way Settings > Shut down does, then hand over to the installer.
                std::string upd_err;
                if (!updater.state().enabled) upd_err = orchard::runtime::kUpdatesOffMessage;   // before macOS is shut down
                else if (provisioner.busy() || installer.busy()) upd_err = "Wait until setup or the app installation has finished.";
                if (upd_err.empty() && runtime.status().pid) {
                    if (streamer.watching()) streamer.quick("sudo shutdown -h now", nullptr, 5000);
                    if (!runtime.shutdown(upd_err) && upd_err.empty()) upd_err = "macOS didn't shut down.";
                }
                if (upd_err.empty() && updater.install(upd_err)) resp = http_response(200, "OK", "{\"ok\":true}");
                else resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"" + json_escape_str(upd_err) + "\"}");
            } else if (method == "POST" && path == "/api/vm/compact") {
                // Settings > Free up space: done the next time no Mac app is open for a few minutes.
                std::ofstream(orchard_root + "\\runtime\\config\\compact-pending") << "asked\n";
                resp = http_response(200, "OK", "{\"ok\":true,\"scheduled\":true}");
            } else if (method == "GET" && path == "/api/vm/cmdline") {
                std::string cmd = vm.build_qemu_command(vm_cfg);
                std::string escaped;
                for (char c : cmd) {
                    if (c == '\\') escaped += "\\\\";
                    else if (c == '"') escaped += "\\\"";
                    else escaped.push_back(c);
                }
                resp = http_response(200, "OK", "{\"cmdline\":\"" + escaped + "\"}");
            } else if (method == "POST" && path == "/api/compositor/test-window") {
                orchard::proto::WindowDescriptor desc{};
                desc.window_id = 9001;
                desc.pid = GetCurrentProcessId();
                desc.bounds = {160, 140, 560, 340};
                desc.visible = 1;
                compositor.create_or_update_window(desc, "Orchard Hardware Surface (RTX 3060 Ti)");
                Sleep(120);
                std::vector<uint8_t> px(560u * 340u * 4u, 255);
                for (uint32_t y = 0; y < 340; ++y) {
                    for (uint32_t x = 0; x < 560; ++x) {
                        size_t i = (y * 560u + x) * 4u;
                        px[i + 0] = static_cast<uint8_t>(40 + (x * 160) / 560);
                        px[i + 1] = static_cast<uint8_t>(32 + (y * 140) / 340);
                        px[i + 2] = 28;
                        px[i + 3] = 255;
                    }
                }
                bool ok = compositor.present_bgra_frame(9001, 560, 340, 560 * 4, px.data());
                resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
            } else if (method == "POST" && path == "/api/compositor/close-test") {
                compositor.destroy_window(9001);
                resp = http_response(200, "OK", "{\"ok\":true}");
            } else if (method == "GET" && path == "/api/provision/status") {
                resp = http_response(200, "OK", provision.to_json());
            } else if (method == "POST" && path == "/api/provision/start") {
                // Retired: it made a runtime without Orchard's setup (no account, no auto-login, no SSH).
                // Setup is POST /api/setup/begin (the wizard), repairs POST /api/setup/repair.
                resp = http_response(410, "Gone", "{\"ok\":false,\"error\":\"Use /api/setup/begin.\"}");
            } else if (method == "POST" && path == "/api/provision/delete") {
                std::string cmd =
                    "powershell.exe -NoProfile -Command \""
                    "$env:XDG_DATA_HOME='" + orchard_root + "\\runtime'; $env:XDG_CACHE_HOME='" + orchard_root + "\\cache'; "
                    "Get-Process -Name qemu-system-x86_64 -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue; "
                    "Start-Sleep -Milliseconds 400; "
                    "& '" + orchard_root + "\\cache\\cargo\\bin\\reims-ctl.exe' delete wsm-default --yes 2>&1; "
                    "$vmDir='" + orchard_root + "\\runtime\\reims-ctl\\vms\\wsm-default'; "
                    "if (Test-Path $vmDir) { Remove-Item -Recurse -Force $vmDir }; "
                    "Write-Host 'Deleted wsm-default cleanly (cached installers preserved).'\"";
                bool ok = provision.start_command(cmd, "Stopping QEMU and removing wsm-default via reims-ctl delete...");
                resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
            } else if (method == "GET" && path == "/api/setup/frame") {
                orchard::core::QmpUnixClient qmp;
                std::string ppm_path = orchard::core::resolve_orchard_root() + "\\cache\\tmp\\orchard_setup_frame.ppm";
                std::string qerr;
                std::vector<uint8_t> bmp;
                if (qmp.capture_screendump_ppm(ppm_path, qerr) && orchard::core::ppm_file_to_bmp_bytes(ppm_path, bmp)) {
                    std::string body(reinterpret_cast<const char*>(bmp.data()), bmp.size());
                    resp = http_response(200, "OK", body, "image/bmp");
                } else {
                    resp = http_response(503, "Service Unavailable", "{\"error\":\"" + json_escape_str(qerr) + "\"}");
                }
            } else if (method == "POST" && path == "/api/setup/click") {
                std::string body = extract_http_body(req);
                int x = 0, y = 0;
                auto comma = body.find(',');
                if (comma != std::string::npos) {
                    x = std::atoi(body.substr(0, comma).c_str());
                    y = std::atoi(body.substr(comma + 1).c_str());
                }
                orchard::core::QmpUnixClient qmp;
                bool ok = qmp.send_mouse_click(x, y, "left");
                resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
            } else if (method == "POST" && path == "/api/setup/key") {
                std::string qcode = extract_http_body(req);
                orchard::core::QmpUnixClient qmp;
                bool ok = !qcode.empty() && qmp.send_key_qcode(qcode);
                resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
            } else if (method == "GET" && path == "/api/setup/telemetry") {
                uint64_t disk_bytes = 0;
                std::error_code ec;
                auto disk_p = std::filesystem::path(orchard::core::resolve_orchard_root() + "\\runtime\\reims-ctl\\vms\\wsm-default\\disk.qcow2");
                if (std::filesystem::exists(disk_p, ec)) disk_bytes = std::filesystem::file_size(disk_p, ec);
                bool has_template = std::filesystem::exists(orchard::core::resolve_orchard_root() + "\\runtime\\templates\\macos-base.qcow2", ec);
                MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms); GlobalMemoryStatusEx(&ms);
                std::ostringstream oss;
                oss << "{\"disk_mb\":" << (disk_bytes / (1024ULL * 1024ULL))
                    << ",\"host_free_ram_mb\":" << (ms.ullAvailPhys / (1024ULL * 1024ULL))
                    << ",\"has_template\":" << (has_template ? "true" : "false") << "}";
                resp = http_response(200, "OK", oss.str());
            } else if (method == "POST" && path == "/api/template/save") {
                std::filesystem::create_directories(orchard::core::resolve_orchard_root() + "\\runtime\\templates");
                std::string cmd = "powershell.exe -NoProfile -Command \"Copy-Item '" + orchard::core::resolve_orchard_root() + "\\runtime\\reims-ctl\\vms\\wsm-default\\disk.qcow2' '" + orchard::core::resolve_orchard_root() + "\\runtime\\templates\\macos-base.qcow2' -Force; Copy-Item '" + orchard::core::resolve_orchard_root() + "\\runtime\\reims-ctl\\vms\\wsm-default\\OVMF_VARS.fd' '" + orchard::core::resolve_orchard_root() + "\\runtime\\templates\\OVMF_VARS.fd' -Force; Write-Host 'Reusable runtime template saved to " + orchard::core::resolve_orchard_root() + "\\runtime\\templates'\"";
                bool ok = provision.start_command(cmd, "Saving reusable macOS runtime template to " + orchard::core::resolve_orchard_root() + "\\runtime\\templates...");
                resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
            } else if (method == "POST" && path == "/api/provision/stop") {
                provision.cancel();
                resp = http_response(200, "OK", "{\"ok\":true}");
            } else if (method == "POST" && path == "/api/provision/deploy-agent") {
                std::string user = extract_http_body(req);
                if (user.empty()) user = "user";
                std::string cmd = "powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" + orchard::core::resolve_orchard_root() + "\\scripts\\provision-guest.ps1\" -DeployAgent -GuestUser \"" + user + "\"";
                bool ok = provision.start_command(cmd, "Deploying Orchard Guest Agent over SSH...");
                resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
            } else if (method == "POST" && path == "/api/fs/open") {
                // Finder at the Windows drives inside macOS (~/Windows/C, ~/Windows/D ...).
                std::string start_err;
                if (!share.enabled()) {
                    resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"Turn on Windows drives in macOS first.\"}");
                } else if (!runtime.ensure_running(start_err)) {
                    resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"" + json_escape_str(start_err) + "\"}");
                } else {
                    std::thread([&streamer] {
                        for (int i = 0; i < 60 && !streamer.watching(); ++i) Sleep(1000);
                        if (streamer.watching()) streamer.reveal_windows_drives();
                    }).detach();
                    resp = http_response(200, "OK", "{\"ok\":true}");
                }
            } else if (method == "POST" && path == "/api/dialog/pick-app") {
                std::string picked = pick_macos_file_dialog();
                if (picked.empty()) {
                    resp = http_response(200, "OK", "{\"ok\":false,\"cancelled\":true}");
                } else {
                    resp = http_response(200, "OK", "{\"ok\":true,\"path\":\"" + json_escape_str(picked) + "\"}");
                }
            } else if (method == "GET" && path == "/api/apps") {
                resp = http_response(200, "OK", apps.to_json());
            } else if (method == "POST" && path == "/api/apps/import") {
                std::string app_path = extract_http_body(req);
                orchard::runtime::AppBundleInfo info;
                std::string imp_err;
                if (apps.register_app(app_path, info, imp_err)) {
                    std::string ico_out = orchard::core::resolve_orchard_root() + "\\runtime\\apps\\icons\\" + info.id + ".ico";
                    if (!info.icon_path.empty()) orchard::runtime::convert_icns_to_ico(info.icon_path, ico_out);
                    std::string lnk;
                    orchard::runtime::create_app_start_menu_shortcut(info.name, info.id, ico_out, lnk);
                    resp = http_response(200, "OK", "{\"ok\":true,\"id\":\"" + json_escape_str(info.id) + "\",\"name\":\"" + json_escape_str(info.name) + "\"}");
                } else {
                    resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"" + json_escape_str(imp_err) + "\"}");
                }
            } else if (method == "POST" && path == "/api/apps/launch") {
                ++foreground_requests;
                std::string app_id = extract_http_body(req);
                orchard::runtime::AppBundleInfo info;
                if (!apps.find(app_id, info)) {
                    resp = http_response(404, "Not Found", "{\"ok\":false,\"error\":\"App not found\"}");
                } else if (const auto verdict = orchard::runtime::app_verdict(info.arch, info.min_macos);
                           verdict != orchard::runtime::AppVerdict::Ok && query.find("force=1") == std::string::npos) {
                    // It can't run in the runtime (#62): say why now, without booting macOS for a
                    // launch that can only fail. "Open anyway" retries with ?force=1 (detection
                    // can be wrong).
                    resp = http_response(200, "OK", std::string("{\"ok\":false,\"unsupported\":\"") +
                                         orchard::runtime::verdict_code(verdict) + "\",\"error\":\"" +
                                         json_escape_str(orchard::runtime::verdict_message(verdict, info.name, info.min_macos)) + "\"}");
                } else {
                    std::string start_err;
                    // Opens the app inside the runtime; its windows then appear on the Windows desktop.
                    // A paused runtime resumes instantly; a cold one boots, and the open is retried
                    // in the background so this request returns at once.
                    auto t0 = GetTickCount64();
                    const auto state = runtime.status().state;
                    const bool was_running = state == orchard::runtime::RtState::Running;
                    const bool cold = !was_running && state != orchard::runtime::RtState::Paused;
                    // This server answers one request at a time. Opening an app on a macOS that isn't
                    // up yet used to wait here for SSH (up to 30 s per try) and the whole Manager
                    // stalled meanwhile. Now only a warm open (~0.2 s) runs here; a resume or a cold
                    // start opens the app in the background once macOS's desktop is up.
                    if (!cold) runtime.ensure_running(start_err);   // a resume takes ~0.3 s
                    // Reconnect the window watcher only after a resume/boot. Doing it on every launch
                    // dropped and re-created every open window (flicker) and slowed the launch.
                    if (!cold && (!was_running || !streamer.watching())) streamer.kick();
                    streamer.note_launch(info.id);   // "Opening…" shows now, also during a boot
                    bool sent = false;
                    if (was_running && streamer.watching()) {
                        std::string launch_err;
                        sent = streamer.launch_app(info.id, launch_err);
                    }
                    if (!sent) {
                        std::string id = info.id;
                        std::thread([&streamer, &runtime, id, cold] {
                            std::string e;
                            if (cold) { runtime.ensure_running(e); streamer.kick(); }
                            // The window watcher connects once macOS's desktop is up.
                            for (int i = 0; i < 300 && !streamer.watching(); ++i) Sleep(1000);
                            for (int i = 0; i < 60 && !streamer.launch_app(id, e); ++i) Sleep(3000);
                        }).detach();
                    }
                    // Xcode with the default 5 GB: macOS runs out of memory while it indexes or builds
                    // and Xcode quits. Point at Settings > Resources.
                    std::string hint;
                    if (info.id == "com.apple.dt.Xcode") {
                        int cpus = 4; uint64_t mib = 5120;
                        runtime.resources(cpus, mib);
                        if (mib < 8192) hint = ",\"hint\":\"Xcode works best with at least 8 GB of memory for macOS. You can change this in Settings > Resources.\"";
                    } else if (info.id == "com.apple.iphonesimulator") {
                        // README: the Simulator wants 8 GB and preferably 6 or more cores for macOS.
                        int cpus = 4; uint64_t mib = 5120;
                        runtime.resources(cpus, mib);
                        if (mib < 8192 || cpus < 6) hint = ",\"hint\":\"The iOS Simulator works best with at least 8 GB of memory and 6 cores for macOS. You can change this in Settings > Resources.\"";
                    }
                    resp = http_response(200, "OK",
                                         std::string("{\"ok\":true") + hint + ",\"dispatched\":" + (sent ? "true" : "false") +
                                         ",\"ms\":" + std::to_string(GetTickCount64() - t0) +
                                         ",\"runtime_state\":\"" + std::string(orchard::runtime::rt_state_name(runtime.status().state)) + "\"}");
                }
            } else if (method == "POST" && path == "/api/apps/check") {
                // The app was opened but no window came (#155): why, in words the user can act on.
                std::string app_id = extract_http_body(req);
                orchard::runtime::AppBundleInfo info;
                if (!apps.find(app_id, info)) {
                    resp = http_response(404, "Not Found", "{\"ok\":false,\"error\":\"App not found\"}");
                } else {
                    const std::string r = streamer.check_app(info.bundle_path);
                    const std::string reason = r.substr(0, r.find(' '));
                    const std::string detail = r.find(' ') == std::string::npos ? "" : r.substr(r.find(' ') + 1);
                    if (reason == "arm64" && info.arch != orchard::runtime::BinaryArch::Arm64) {
                        // Added before Orchard recorded architectures: remember it, so the library marks
                        // it and the next launch says why at once (#62). apps_mu is held here.
                        info.arch = orchard::runtime::BinaryArch::Arm64;
                        info.requires_arm64_translation = true;
                        apps.upsert(info);
                        apps.save();
                    }
                    std::string msg;
                    if (reason == "running") msg = detail == "menu-bar" ? info.name + " is running in the macOS menu bar (it has no window)." : "";
                    else if (reason == "arm64") msg = info.name + " is built only for Apple silicon Macs and can't run in Orchard's macOS.";
                    else if (reason == "needs-macos") msg = info.name + " needs a newer macOS (" + detail.substr(0, detail.find(' ')) + ") than Orchard's runtime has.";
                    else if (reason == "crashed") msg = info.name + " quit while starting (" + detail + "). It may need hardware or a macOS feature Orchard's runtime doesn't have.";
                    else if (reason == "damaged") msg = info.name + " looks damaged (" + detail + "). Try adding it again from a fresh download.";
                    else if (reason == "missing") msg = info.name + " is no longer installed in macOS. Add it again.";
                    else if (reason == "unknown") msg = info.name + " didn't open a window. It may still be starting; try opening it again.";
                    resp = http_response(200, "OK", "{\"ok\":true,\"reason\":\"" + json_escape_str(reason) + "\",\"message\":\"" + json_escape_str(msg) + "\"}");
                }
            } else if (method == "POST" && path == "/api/apps/remove") {
                std::string app_id = extract_http_body(req);
                orchard::runtime::AppBundleInfo gone;
                if (apps.find(app_id, gone)) {
                    orchard::runtime::remove_app_shortcuts(gone.name, gone.id);
                    // Remove the app from the runtime too (only bundles Orchard installed in /Applications).
                    // Apps that ship with macOS (Safari, …) are only taken off the library.
                    if (gone.id.rfind("com.apple.", 0) != 0 &&
                        gone.bundle_path.rfind("/Applications/", 0) == 0 && gone.bundle_path.find("..") == std::string::npos &&
                        gone.bundle_path.size() > 18 && gone.bundle_path.find('\'') == std::string::npos) {
                        std::string b = gone.bundle_path;
                        std::thread([&streamer, b] {
                            streamer.quick("pkill -f '" + b + "/Contents/MacOS/'; sudo rm -rf '" + b + "'", nullptr, 60000);
                        }).detach();
                    }
                    std::error_code rec;
                    std::filesystem::remove(orchard_root + "\\runtime\\apps\\icons\\" + gone.id + ".ico", rec);
                    std::filesystem::remove(orchard_root + "\\runtime\\apps\\icons\\" + gone.id + ".png", rec);
                }
                bool removed = apps.remove_app(app_id);
                // Taken off on purpose: the app sync mustn't bring it back (Apple's apps stay in macOS;
                // others until their removal there has finished).
                if (removed) std::ofstream(orchard_root + "\\runtime\\config\\hidden-apps.txt", std::ios::app) << app_id << "\n";
                resp = http_response(200, "OK", std::string("{\"ok\":") + (removed ? "true" : "false") + "}");
            } else if (method == "POST" && path == "/api/apps/install") {
                std::string file = extract_http_body(req);
                uint64_t job = installer.start(file, true);
                resp = http_response(job ? 200 : 409, job ? "OK" : "Conflict",
                                     job ? "{\"ok\":true,\"job\":" + std::to_string(job) + "}"
                                         : std::string("{\"ok\":false,\"error\":\"Another app is being installed. Try again when it finishes.\"}"));
            } else if (method == "POST" && path == "/api/apps/add-builtin") {
                // Body: path of an app that ships with macOS, e.g. /Applications/Safari.app.
                std::string app = extract_http_body(req);
                while (!app.empty() && (app.back() == '\r' || app.back() == '\n' || app.back() == ' ')) app.pop_back();
                uint64_t job = installer.start_builtin(app, true);
                resp = http_response(job ? 200 : 409, job ? "OK" : "Conflict",
                                     job ? "{\"ok\":true,\"job\":" + std::to_string(job) + "}"
                                         : std::string("{\"ok\":false,\"error\":\"Orchard is busy adding another app. Try again when it finishes.\"}"));
            } else if (method == "POST" && path == "/api/apps/preflight") {
                // Before installing: can this app run in Orchard's macOS? (#62) Body: the file's path.
                resp = http_response(200, "OK", orchard::runtime::preflight_json(orchard::runtime::preflight_app(extract_http_body(req))));
            } else if (method == "GET" && path == "/api/apps/install/status") {
                resp = http_response(200, "OK", installer.status_json());
            } else if (method == "GET" && path == "/api/stream/status") {
                resp = http_response(200, "OK", std::string("{\"watching\":") + (streamer.watching() ? "true" : "false") +
                                     ",\"launching\":" + (streamer.launching() ? "true" : "false") +
                                     ",\"setup_active\":" + (streamer.setup_active() ? "true" : "false") +
                                     ",\"setup_needs_attention\":" + (streamer.setup_needs_attention() ? "true" : "false") +
                                     ",\"windows\":" + std::to_string(streamer.window_count()) +
                                     ",\"frames\":" + std::to_string(streamer.frames_presented()) +
                                     ",\"transport\":\"" + (streamer.vnc_live() ? "vnc" : "screendump") + "\"}");
            } else if (path == "/api/stream/desktop" && (method == "GET" || method == "POST")) {
                // The Mac desktop (#109). POST "on" / "off" / "toggle"; "on" wakes macOS like opening
                // an app, and the window opens once it is up ("open" says whether it is already).
                bool ok = true;
                std::string start_err;
                if (method == "POST") {
                    const std::string value = extract_http_body(req);
                    bool on = value == "toggle" ? !streamer.desktop_wanted() : value == "on";
                    ok = value == "on" || value == "off" || value == "toggle";
                    if (ok && on) {
                        // Not while macOS is being set up or can't start: it would pop up whenever it next did.
                        ++foreground_requests;
                        const bool was_running = runtime.status().state == orchard::runtime::RtState::Running;
                        if (provisioner.busy()) start_err = "macOS is still being set up.";
                        else if (!runtime.ensure_running(start_err)) { if (start_err.empty()) start_err = "macOS couldn't start."; }
                        else if (!was_running || !streamer.watching()) streamer.kick();
                        if (!start_err.empty()) on = false;
                    }
                    if (ok && start_err.empty()) streamer.set_desktop(on);
                }
                if (!ok) resp = http_response(400, "Bad Request", "{\"ok\":false}");
                else if (!start_err.empty()) resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"" + json_escape_str(start_err) + "\"}");
                else resp = http_response(200, "OK", std::string("{\"ok\":true,\"wanted\":") + (streamer.desktop_wanted() ? "true" : "false") +
                                                     ",\"open\":" + (streamer.desktop_open() ? "true" : "false") + "}");
            } else if (method == "GET" && path == "/api/stream/latency") {
                resp = http_response(200, "OK", streamer.latency_json());
            } else if (method == "POST" && path == "/api/stream/key") {
                // Diagnostics: body = QEMU qcode ("a", "ret"); pressed through the same path as a real key.
                streamer.debug_key(extract_http_body(req));
                resp = http_response(200, "OK", "{\"ok\":true}");
            } else if (method == "GET" && path == "/api/stream/windows") {
                resp = http_response(200, "OK", streamer.debug_json());
            } else if (method == "POST" && path == "/api/stream/dump") {
                // Body: runtime window id. Saves the frame last presented for it (diagnostics).
                std::string body = extract_http_body(req);
                std::string out = orchard_root + "\\cache\\tmp\\frame-" + std::to_string(std::strtoul(body.c_str(), nullptr, 10)) + ".bmp";
                bool ok = streamer.debug_dump_frame(static_cast<uint32_t>(std::strtoul(body.c_str(), nullptr, 10)), out);
                resp = http_response(ok ? 200 : 404, ok ? "OK" : "Not Found", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
            } else if (method == "GET" && path == "/api/windows") {
                auto wins = compositor.list_windows();
                std::ostringstream body;
                body << "[";
                for (size_t i = 0; i < wins.size(); ++i) {
                    body << "{\"id\":" << wins[i].window_id
                         << ",\"pid\":" << wins[i].pid
                         << ",\"title\":\"" << wins[i].title << "\""
                         << ",\"width\":" << wins[i].width
                         << ",\"height\":" << wins[i].height
                         << ",\"frames\":" << wins[i].frames_presented << "}"
                         << (i + 1 < wins.size() ? "," : "");
                }
                body << "]";
                resp = http_response(200, "OK", body.str());
            } else {
                resp = http_response(404, "Not Found", "{\"error\":\"not_found\"}");
            }
        } catch (const std::exception& e) {
            std::cerr << "[orchardd] " << method << ' ' << path << " failed: " << e.what() << std::endl;
            resp = http_response(500, "Internal Server Error", "{\"ok\":false,\"error\":\"internal_error\"}");
        } catch (...) {
            std::cerr << "[orchardd] " << method << ' ' << path << " failed" << std::endl;
            resp = http_response(500, "Internal Server Error", "{\"ok\":false,\"error\":\"internal_error\"}");
        }

        send(client, resp.c_str(), static_cast<int>(resp.size()), 0);
        closesocket(client);
    }

    notifications.stop();   // before the tray it shows balloons with goes
    closesocket(listen_sock);
    guest_bridge.stop();
    audio.shutdown();
    clipboard.stop();
    compositor.stop();
    WSACleanup();
    return 0;
}
