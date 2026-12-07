#include "orchard/host_probe.hpp"
#include "orchard/vm_manager.hpp"
#include "orchard/qmp_unix.hpp"
#include "orchard/compositor.hpp"
#include "orchard/services.hpp"
#include "orchard/app_registry.hpp"
#include "orchard/shell_integration.hpp"
#include "orchard/runtime_storage.hpp"
#include "orchard/paths.hpp"

#include <windows.h>
#include <tlhelp32.h>
#include <shlobj.h>
#include <shellapi.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

static void print_usage() {
    std::cout << "Orchard — Mac apps on Windows (CLI v0.1.0)\n"
              << "Usage:\n"
              << "  orchard doctor              Probe WHPX, Vulkan/GPU, storage, and host readiness\n"
              << "  orchard vm-cmd              Print the configured QEMU WHPX + reims-vgpu command\n"
              << "  orchard inspect <path>      Inspect a macOS .app bundle or Mach-O binary\n"
              << "  orchard apps                List registered macOS applications\n"
              << "  orchard import <path>       Import a macOS .app/.dmg/.pkg and create Start Menu shortcut\n"
              << "  orchard open <path>         Handle double-clicked .dmg/.pkg/.app from Windows Explorer\n"
              << "  orchard launch <bundle_id>  Auto-start Orchard runtime and launch a registered macOS app\n"
              << "  orchard register-shell      Register .dmg, .pkg, .app double-click handlers in Windows\n"
              << "  orchard bench               Measure real DirectComposition full-frame & dirty-rect latency\n"
              << "  orchard compositor-verify   Verify hardware DirectComposition rootless surface\n"
              << "  orchard audio-verify        Verify WASAPI low-latency audio endpoint\n";
}

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage();
        return 0;
    }

    std::string cmd = argv[1];

    if (cmd == "snap-manager" && argc >= 3) {
        // Dev aid: captures the Orchard Manager window (including WebView2 content) to a BMP.
        HWND h = FindWindowW(L"OrchardNativeManagerWindow", nullptr);
        if (!h) { std::cerr << "Orchard window not found\n"; return 1; }
        ShowWindow(h, SW_RESTORE); SetForegroundWindow(h); Sleep(500);
        RECT r{}; GetWindowRect(h, &r);
        int w = r.right - r.left, hh = r.bottom - r.top;
        HDC screen = GetDC(nullptr), mem = CreateCompatibleDC(screen);
        HBITMAP bmp = CreateCompatibleBitmap(screen, w, hh);
        SelectObject(mem, bmp);
        BitBlt(mem, 0, 0, w, hh, screen, r.left, r.top, SRCCOPY);
        BITMAPINFOHEADER bi{sizeof(bi), w, -hh, 1, 24, BI_RGB};
        int stride = ((w * 3 + 3) & ~3);
        std::vector<char> px(static_cast<size_t>(stride) * hh);
        GetDIBits(mem, bmp, 0, hh, px.data(), reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS);
        BITMAPFILEHEADER fh{0x4D42, static_cast<DWORD>(sizeof(fh) + sizeof(bi) + px.size()), 0, 0, sizeof(fh) + sizeof(bi)};
        std::ofstream f(argv[2], std::ios::binary);
        f.write(reinterpret_cast<char*>(&fh), sizeof(fh)); f.write(reinterpret_cast<char*>(&bi), sizeof(bi)); f.write(px.data(), px.size());
        DeleteObject(bmp); DeleteDC(mem); ReleaseDC(nullptr, screen);
        std::cout << w << "x" << hh << "\n";
        return 0;
    }

    if (cmd == "qmp" && argc >= 3) {
        // Dev aid: sends each argument as one raw QMP command on the runtime's socket.
        orchard::core::QmpUnixClient qmp;
        int rc = 0;
        for (int i = 2; i < argc; ++i) {
            std::string resp;
            bool ok = qmp.execute(argv[i], resp, 5000);
            std::cout << resp << "\n";
            if (!ok) rc = 1;
            Sleep(60);
        }
        return rc;
    }

    if (cmd == "qmp-reset-hold" && argc >= 4) {
        // Resets the runtime and keeps a key combination pressed through firmware start, e.g.
        // "meta_l+r" for OpenCore's Recovery hotkey. Usage: orchard qmp-reset-hold <combo> <seconds>
        orchard::core::QmpUnixClient qmp;
        std::string resp;
        std::string keys;
        std::string combo = argv[2];
        size_t start = 0;
        while (start <= combo.size()) {
            size_t plus = combo.find('+', start);
            std::string k = combo.substr(start, plus == std::string::npos ? std::string::npos : plus - start);
            keys += std::string(keys.empty() ? "" : ",") + "{\"type\":\"qcode\",\"data\":\"" + k + "\"}";
            if (plus == std::string::npos) break;
            start = plus + 1;
        }
        qmp.execute("{\"execute\":\"system_reset\"}", resp);
        DWORD until = GetTickCount() + static_cast<DWORD>(atof(argv[3]) * 1000);
        int sent = 0;
        while (GetTickCount() < until) {
            qmp.execute("{\"execute\":\"send-key\",\"arguments\":{\"keys\":[" + keys + "],\"hold-time\":250}}", resp, 1500);
            ++sent;
        }
        std::cout << "reset, held " << combo << " (" << sent << " presses)\n";
        return 0;
    }

    if (cmd == "relink-shortcuts") {
        // Re-creates every installed app's Start menu and Desktop shortcuts (used after upgrades).
        orchard::runtime::AppRegistry reg;
        reg.load();
        for (const auto& a : reg.list()) {
            orchard::runtime::remove_app_shortcuts(a.name, a.id);
            std::string ico = orchard::core::resolve_orchard_root() + "\\runtime\\apps\\icons\\" + a.id + ".ico";
            if (!std::filesystem::exists(ico) && !a.icon_path.empty()) orchard::runtime::convert_icns_to_ico(a.icon_path, ico);
            std::string lnk;
            bool ok = orchard::runtime::create_app_start_menu_shortcut(a.name, a.id, ico, lnk);
            std::cout << (ok ? "linked  " : "FAILED  ") << a.name << "  " << lnk << "\n";
        }
        std::error_code ec;
        PWSTR p = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &p))) {
            std::filesystem::path old = std::filesystem::path(p) / L"Orchard Apps";
            if (std::filesystem::is_empty(old, ec)) std::filesystem::remove(old, ec);
        }
        CoTaskMemFree(p);
        return 0;
    }

    if (cmd == "hide-runtime-windows") {
        // The macOS runtime must never be visible to the user: hide any window owned by QEMU.
        std::vector<DWORD> pids;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        PROCESSENTRY32W pe{}; pe.dwSize = sizeof(pe);
        if (snap != INVALID_HANDLE_VALUE && Process32FirstW(snap, &pe)) {
            do { if (_wcsicmp(pe.szExeFile, L"qemu-system-x86_64.exe") == 0) pids.push_back(pe.th32ProcessID); }
            while (Process32NextW(snap, &pe));
        }
        if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);
        struct Ctx { std::vector<DWORD>* pids; int n; } ctx{&pids, 0};
        EnumWindows([](HWND h, LPARAM l) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(l);
            DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
            // Hiding the window stalls reims-vgpu's presenter (no swapchain -> the guest display stops).
            // Instead keep it shown but off-screen, out of the taskbar and Alt+Tab, and click-through.
            for (DWORD p : *c->pids) if (p == pid) {
                wchar_t cls[64]{}; GetClassNameW(h, cls, 64);
                if (wcscmp(cls, L"IME") == 0 || wcscmp(cls, L"MSCTFIME UI") == 0) continue;
                LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
                ex = (ex | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT) & ~WS_EX_APPWINDOW;
                SetWindowLongPtrW(h, GWL_EXSTYLE, ex);
                RECT r{}; GetWindowRect(h, &r);
                SetWindowPos(h, HWND_BOTTOM, -32000, -32000, r.right - r.left, r.bottom - r.top,
                             SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED);
                c->n++;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));
        std::cout << "Hidden " << ctx.n << " runtime window(s) across " << pids.size() << " runtime process(es).\n";
        return 0;
    }

    if (cmd == "doctor") {
        auto report = orchard::core::probe_host_system(orchard::core::resolve_orchard_root() + "");
        std::cout << orchard::core::host_report_to_json(report) << "\n";
        return (report.whpx.partition_create_verified && report.primary_gpu.vulkan_supported) ? 0 : 1;
    }

    if (cmd == "vm-cmd") {
        orchard::core::VmManager vm;
        orchard::core::VmConfig cfg;
        std::cout << vm.build_qemu_command(cfg) << "\n";
        return 0;
    }

    if (cmd == "inspect" && argc >= 3) {
        orchard::runtime::AppBundleInfo info;
        std::string err;
        if (!orchard::runtime::inspect_macos_app(argv[2], info, err)) {
            std::cerr << "Error: " << err << "\n";
            return 1;
        }
        std::cout << "Name:       " << info.name << "\n"
                  << "Bundle ID:  " << info.id << "\n"
                  << "Version:    " << info.version << "\n"
                  << "Min macOS:  " << info.min_macos << "\n"
                  << "Arch:       " << orchard::runtime::arch_to_string(info.arch) << "\n"
                  << "Runs here:  " << (orchard::runtime::app_verdict(info.arch, info.min_macos) == orchard::runtime::AppVerdict::Ok
                                            ? std::string("yes (or unknown)")
                                            : orchard::runtime::verdict_message(orchard::runtime::app_verdict(info.arch, info.min_macos),
                                                                            info.name, info.min_macos)) << "\n"
                  << "Executable: " << info.executable_path << "\n";
        return 0;
    }

    if (cmd == "apps") {
        orchard::runtime::AppRegistry reg;
        reg.load();
        std::cout << reg.to_json();
        return 0;
    }

    if (cmd == "import" && argc >= 3) {
        orchard::runtime::AppRegistry reg;
        reg.load();
        orchard::runtime::AppBundleInfo info;
        std::string err;
        if (!reg.register_app(argv[2], info, err)) {
            std::cerr << "Import failed: " << err << "\n";
            return 1;
        }
        std::string ico_out = orchard::core::resolve_orchard_root() + "\\runtime\\apps\\icons\\" + info.id + ".ico";
        if (!info.icon_path.empty()) {
            orchard::runtime::convert_icns_to_ico(info.icon_path, ico_out);
        }
        std::string lnk_path;
        orchard::runtime::create_app_start_menu_shortcut(info.name, info.id, ico_out, lnk_path);
        std::cout << "Imported: " << info.name << " (" << info.id << ") ["
                  << orchard::runtime::arch_to_string(info.arch) << "]\n"
                  << "Start Menu: " << lnk_path << "\n";
        return 0;
    }

    if (cmd == "open" && argc >= 3) {
        // Double-click handler for .dmg / .pkg / .app from Windows Explorer
        orchard::runtime::AppRegistry reg;
        reg.load();
        orchard::runtime::AppBundleInfo info;
        std::string err;
        if (!reg.register_app(argv[2], info, err)) {
            std::cerr << "Open failed: " << err << "\n";
            return 1;
        }
        std::string ico_out = orchard::core::resolve_orchard_root() + "\\runtime\\apps\\icons\\" + info.id + ".ico";
        if (!info.icon_path.empty()) orchard::runtime::convert_icns_to_ico(info.icon_path, ico_out);
        std::string lnk;
        orchard::runtime::create_app_start_menu_shortcut(info.name, info.id, ico_out, lnk);
        std::cout << "Registered & ready to launch: " << info.name << " (" << info.id << ")\n";
        return 0;
    }

    if (cmd == "uninstall-cleanup" && argc >= 3) {
        // Run by the uninstaller from <app>\bin before it removes the program files (#85). Always:
        // this installation's app shortcuts, file associations and start entry. With --remove-data
        // also its macOS runtime and every Orchard folder, including the ones a "Choose storage location"
        // junction points to on another drive. Anything left is listed in %TEMP%\Orchard-uninstall.txt.
        namespace fs = std::filesystem;
        int wargc = 0;
        LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
        if (!wargv || wargc < 3) return 1;
        std::error_code ec;
        const fs::path root = fs::absolute(fs::path(wargv[2]), ec).lexically_normal();
        bool remove_data = false;
        for (int i = 3; i < wargc; ++i) remove_data = remove_data || _wcsicmp(wargv[i], L"--remove-data") == 0;
        LocalFree(wargv);
        // Only ever this installation: the root has to be the folder whose bin\ holds this program.
        wchar_t self[32768]{};
        GetModuleFileNameW(nullptr, self, 32768);
        if (!fs::equivalent(fs::path(self).parent_path().parent_path(), root, ec) || ec) {
            std::cerr << "uninstall-cleanup: the folder isn't this Orchard installation\n";
            return 1;
        }
        orchard::runtime::remove_windows_shell_integration();
        if (!remove_data) return 0;

        wchar_t local_buf[MAX_PATH]{}, temp_buf[MAX_PATH]{};
        const DWORD local_len = GetEnvironmentVariableW(L"LOCALAPPDATA", local_buf, MAX_PATH);
        const DWORD temp_len = GetTempPathW(MAX_PATH, temp_buf);
        const fs::path temp = temp_len && temp_len < MAX_PATH ? fs::path(temp_buf) : fs::path();
        auto read_bytes = [](const fs::path& p) {
            std::ifstream f(p, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(f), {});
        };
        // %LOCALAPPDATA%\Orchard, and %LOCALAPPDATA%\WSM from before the rename.
        for (const wchar_t* name : {L"Orchard", L"WSM"}) {
            if (!local_len || local_len >= MAX_PATH) break;
            ec.clear();
            const fs::path local = fs::path(local_buf) / name;
            // The protected copy of this runtime's SSH key (ssh_private_key.hpp), found by its contents.
            const auto key = read_bytes(root / "runtime" / "config" / "guest" / "id_ed25519");
            for (fs::directory_iterator it(local / L"ssh", ec), end; !key.empty() && !ec && it != end; it.increment(ec))
                if (read_bytes(it->path() / L"id_ed25519") == key) orchard::runtime::remove_tree_no_follow(it->path());
            std::string pointed = read_bytes(local / L"root.txt");
            while (!pointed.empty() && (pointed.back() == '\n' || pointed.back() == '\r' || pointed.back() == ' ')) pointed.pop_back();
            std::error_code rec;
            if (!pointed.empty() && fs::equivalent(fs::u8path(pointed), root, rec)) fs::remove(local / L"root.txt", rec);
            fs::remove(local / L"ssh", rec);   // each only if empty
            fs::remove(local, rec);
        }
        std::vector<fs::path> kept;
        std::string error;
        const bool ok = orchard::runtime::remove_runtime_data(root, kept, error);
        if (!temp.empty()) {
            orchard::runtime::remove_tree_no_follow(temp / L"Orchard-Update");
            orchard::runtime::remove_tree_no_follow(temp / L"orchard_stream_frame.ppm");
            const fs::path report = temp / L"Orchard-uninstall.txt";
            std::error_code rec;
            fs::remove(report, rec);
            if (!ok || !kept.empty()) {
                std::ofstream out(report, std::ios::binary);
                if (!error.empty()) out << error << "\r\n";
                for (const auto& p : kept) {
                    const auto u8 = p.u8string();
                    out << "Kept: " << std::string(reinterpret_cast<const char*>(u8.data()), u8.size()) << "\r\n";
                }
                out << "See docs/UNINSTALL.md for every place Orchard keeps files.\r\n";
            }
        }
        return ok ? 0 : 2;
    }

    if (cmd == "register-shell") {
        std::string err;
        if (!orchard::runtime::register_windows_shell_associations(orchard::core::resolve_orchard_root() + "\\build\\native\\bin\\orchard.exe", err)) {
            std::cerr << "Shell registration failed: " << err << "\n";
            return 1;
        }
        std::cout << "Registered Windows Explorer double-click handlers for .dmg, .pkg, and .app (HKCU).\n";
        return 0;
    }

    if (cmd == "qmp-status") {
        orchard::core::QmpUnixClient qmp;
        std::string resp;
        if (!qmp.execute("{\"execute\":\"query-status\"}", resp)) {
            std::cerr << "QMP AF_UNIX query failed: " << resp << "\n";
            return 1;
        }
        std::cout << resp << "\n";
        return 0;
    }

    if (cmd == "qmp-type" && argc >= 3) {
        orchard::core::QmpUnixClient qmp;
        // Send Ctrl+C first to clear any partial bash line
        std::string resp;
        qmp.execute("{\"execute\":\"send-key\",\"arguments\":{\"keys\":[{\"type\":\"qcode\",\"data\":\"ctrl\"},{\"type\":\"qcode\",\"data\":\"c\"}],\"hold-time\":40}}", resp);
        Sleep(200);
        qmp.type_ascii_text(std::string(argv[2]) + "\n");
        std::cout << "Cleared prompt and typed command into guest via AF_UNIX QMP.\n";
        return 0;
    }

    if (cmd == "qmp-dump" && argc >= 3) {
        orchard::core::QmpUnixClient qmp;
        std::string ppm = orchard::core::resolve_orchard_root() + "\\cache\\tmp\\cli_screendump.ppm";
        std::string err;
        if (!qmp.capture_screendump_ppm(ppm, err)) {
            std::cerr << "QMP screendump failed: " << err << "\n";
            return 1;
        }
        std::vector<uint8_t> bmp;
        if (!orchard::core::ppm_file_to_bmp_bytes(ppm, bmp)) {
            std::cerr << "PPM -> BMP conversion failed\n";
            return 1;
        }
        std::ofstream f(argv[2], std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(bmp.data()), bmp.size());
        std::cout << "Captured headless setup frame to " << argv[2] << " (" << bmp.size() << " bytes)\n";
        return 0;
    }

    if (cmd == "bench") {
        orchard::compositor::RootlessCompositor comp;
        std::string err;
        if (!comp.start({}, err)) {
            std::cerr << "Compositor start failed: " << err << "\n";
            return 1;
        }
        std::cout << "Benchmarking DirectComposition on " << comp.gpu_adapter_name() << " (1920x1080, 120 frames)...\n";
        auto full = comp.benchmark_present(1920, 1080, 120, false);
        auto dirty = comp.benchmark_present(1920, 1080, 120, true);
        std::cout << "  Full-frame 1080p : avg=" << full.avg_us << " us, p50=" << full.p50_us
                  << " us, p99=" << full.p99_us << " us (" << full.fps << " FPS)\n"
                  << "  Dirty-rect 128x64: avg=" << dirty.avg_us << " us, p50=" << dirty.p50_us
                  << " us, p99=" << dirty.p99_us << " us (" << dirty.fps << " FPS)\n";
        comp.stop();
        return 0;
    }

    if (cmd == "compositor-verify") {
        orchard::compositor::RootlessCompositor comp;
        std::string err;
        if (!comp.start({}, err)) {
            std::cerr << "Compositor start failed: " << err << "\n";
            return 1;
        }
        std::cout << "DirectComposition initialized on GPU: " << comp.gpu_adapter_name() << "\n";

        orchard::proto::WindowDescriptor desc{};
        desc.window_id = 1001;
        desc.pid = GetCurrentProcessId();
        desc.bounds = {120, 120, 640, 360};
        desc.visible = 1;
        comp.create_or_update_window(desc, "Orchard DirectComposition Hardware Surface Check");
        Sleep(150);

        std::vector<uint8_t> pixels(640u * 360u * 4u, 0xFF);
        for (uint32_t y = 0; y < 360; ++y) {
            for (uint32_t x = 0; x < 640; ++x) {
                size_t idx = (y * 640u + x) * 4u;
                pixels[idx + 0] = static_cast<uint8_t>((x * 255) / 640); // B
                pixels[idx + 1] = static_cast<uint8_t>((y * 255) / 360); // G
                pixels[idx + 2] = 48;                                    // R
                pixels[idx + 3] = 255;                                   // A
            }
        }
        bool presented = comp.present_bgra_frame(1001, 640, 360, 640 * 4, pixels.data());
        auto wins = comp.list_windows();
        std::cout << "Presented hardware frame: " << (presented ? "OK" : "FAIL")
                  << " | Active windows: " << wins.size() << "\n";
        Sleep(250);
        comp.destroy_window(1001);
        Sleep(100);
        comp.stop();
        return presented ? 0 : 1;
    }

    if (cmd == "audio-verify") {
        orchard::services::WasapiAudioBridge audio;
        if (!audio.initialize(48000, 2)) {
            std::cerr << "WASAPI initialization failed.\n";
            return 1;
        }
        std::cout << "WASAPI initialized on endpoint: " << audio.device_name() << "\n";
        std::vector<float> silence(480 * 2, 0.0f);
        bool ok = audio.write_float_pcm(silence.data(), 480);
        std::cout << "PCM buffer submission: " << (ok ? "OK" : "FAIL") << "\n";
        audio.shutdown();
        return ok ? 0 : 1;
    }

    print_usage();
    return 1;
}
