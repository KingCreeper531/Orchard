#include "orchard/guest_user.hpp"   // first: it brings winsock2 before windows.h
#include "orchard/runtime_storage.hpp"
#include "orchard/reims_registry.hpp"
#include "orchard/runtime_host.hpp"
#include "orchard/setup_checks.hpp"
#include "orchard/shell_integration.hpp"
#include <windows.h>
#include <winioctl.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

namespace orchard::runtime {
bool create_app_shortcuts_in(const std::string&, const std::string&, const std::string&,
                             const std::filesystem::path&, const std::filesystem::path&, std::string&);
}
namespace fs = std::filesystem;
using namespace orchard::runtime;

#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; return __LINE__; } } while (0)

namespace {
// Plenty of space, whatever this PC's drives have: the free-space rule is checked on its own below.
constexpr std::uintmax_t kRoomy = 100000000000ull;

// A junction to any path, even one on a drive that doesn't exist (select_runtime_storage only
// links folders it has just created).
bool make_junction(const fs::path& link, const std::wstring& target) {
    const std::wstring substitute = L"\\??\\" + target;
    const size_t sb = substitute.size() * 2, pb = target.size() * 2, bytes = sb + pb + 4;
    std::vector<unsigned char> buffer(16 + bytes, 0);
    const DWORD tag = IO_REPARSE_TAG_MOUNT_POINT;
    const WORD fields[] = {static_cast<WORD>(8 + bytes), 0, 0, static_cast<WORD>(sb), static_cast<WORD>(sb + 2), static_cast<WORD>(pb)};
    std::memcpy(buffer.data(), &tag, 4);
    std::memcpy(buffer.data() + 4, fields, sizeof(fields));
    std::memcpy(buffer.data() + 16, substitute.c_str(), sb + 2);
    std::memcpy(buffer.data() + 18 + sb, target.c_str(), pb + 2);
    fs::create_directories(link);
    HANDLE h = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD got = 0;
    const bool ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, 0, &got, nullptr);
    CloseHandle(h);
    return ok;
}
bool is_link(const fs::path& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT);
}
bool plain_folder(const fs::path& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}
// Junctions first, so the final recursive clean-up of the test folder never runs through one.
void drop_links(const fs::path& root) {
    for (auto suffix : kStorageLinks) if (is_link(root / suffix)) RemoveDirectoryW((root / suffix).c_str());
}
// A drive letter nothing is mounted on (0 if every letter is taken).
wchar_t missing_drive() {
    const DWORD drives = GetLogicalDrives();
    for (wchar_t c = L'Z'; c >= L'G'; --c) if (!(drives & (1u << (c - L'A')))) return c;
    return 0;
}
bool write_foreign_link(const fs::path& lnk) {
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    Microsoft::WRL::ComPtr<IPersistFile> persist;
    return SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) &&
           SUCCEEDED(link->SetPath(L"C:\\Windows\\notepad.exe")) && SUCCEEDED(link.As(&persist)) &&
           SUCCEEDED(persist->Save(lnk.c_str(), TRUE));
}

int selection(const fs::path& base, const fs::path& parent) {
    const auto root = base / "app", target = base / "data with spaces";
    fs::create_directories(root);
    std::string error;
    // The drive must have room for the download and the disk; nothing is linked when it hasn't.
    CHECK(!select_runtime_storage(root, target, error, 1000000000ull));
    CHECK(error.find("59.7 GB") != std::string::npos);
    CHECK(!is_link(root / "runtime/reims-ctl/vms") && !fs::exists(root / "runtime/config/storage-path.txt"));
    if (!select_runtime_storage(root, target, error, kRoomy)) { std::cerr << error << '\n'; return __LINE__; }
    const auto vms = root / "runtime/reims-ctl/vms";
    std::ofstream(vms / "disk-test.txt") << "preserve";
    std::ofstream(root / "runtime/reims-ctl/installers/download-test.txt") << "download";
    std::ofstream(root / "cache/tmp/temporary-test.txt") << "temporary";
    CHECK(fs::exists(target / "vms/disk-test.txt") && fs::exists(target / "installers/download-test.txt") &&
          fs::exists(target / "tmp/temporary-test.txt") && runtime_storage_path(root) == target);
    CHECK(check_runtime_storage(root).ok);
    CHECK(!select_runtime_storage(root, base / "other", error, kRoomy));
    CHECK(fs::exists(target / "vms/disk-test.txt"));
    const auto other_root = base / "existing-app";
    fs::create_directories(other_root / "runtime/reims-ctl/vms");
    std::ofstream(other_root / "runtime/reims-ctl/vms/existing.qcow2") << "untouched";
    CHECK(!select_runtime_storage(other_root, base / "refused", error, kRoomy));
    CHECK(fs::exists(other_root / "runtime/reims-ctl/vms/existing.qcow2"));
    CHECK(!select_runtime_storage(base / "unsafe", base / "unsafe/cache/tmp/child", error, kRoomy));
    // Exercise a genuinely different volume, rather than only two folders on the same drive. Space is
    // injected (only a few bytes are written), so any fixed second drive takes part; DVD and network
    // drives are skipped because they may be read-only.
    for (auto drive : {"D:\\", "E:\\"}) {
        std::error_code ec;
        if (GetDriveTypeA(drive) != DRIVE_FIXED || !fs::exists(drive, ec) || ec || fs::path(drive).root_name() == parent.root_name()) continue;
        const auto external = fs::path(drive) / ("Orchard-Storage-Test-" + std::to_string(GetCurrentProcessId()));
        CHECK(!fs::exists(external));
        const auto cross_root = base / "cross-volume";
        if (!select_runtime_storage(cross_root, external, error, kRoomy)) { std::cerr << error; return __LINE__; }
        std::ofstream(cross_root / "runtime/reims-ctl/vms/cross-volume.txt") << "cross-volume";
        CHECK(fs::exists(external / "vms/cross-volume.txt"));
        for (auto suffix : kStorageLinks) CHECK(RemoveDirectoryW((cross_root / suffix).c_str()));
        CHECK(external.parent_path() == fs::path(drive) && external.filename().string().rfind("Orchard-Storage-Test-", 0) == 0);
        fs::remove_all(external);
        break;
    }
    drop_links(root);
    return 0;
}

// #148: the chosen folder disappears; orchardd must start, say so and offer a reset.
int dangling(const fs::path& base) {
    const auto root = base / "dangling-app", target = base / "gone-storage";
    std::string error;
    CHECK(select_runtime_storage(root, target, error, kRoomy));
    fs::create_directories(root / "runtime/config");
    std::ofstream(root / "runtime/config/runtime-ready.json") << "{}";
    fs::remove_all(target);   // the drive's folders vanish
    const auto health = check_runtime_storage(root);
    CHECK(!health.ok && !health.drive_missing && !health.message.empty());
    // The drive is readable and the folders aren't on it: really gone, so no "Check again".
    CHECK(health.problem == StorageProblem::FoldersMissing && !health.retry_first);
    CHECK(health.message.find("moved or deleted") != std::string::npos);
    CHECK(health.unreachable.size() == 4);   // three links and the chosen folder
    // What used to end orchardd at start (WindowStreamer::start) and in every status poll.
    std::error_code ec;
    fs::create_directories(root / "cache/tmp", ec);
    CHECK(ec);
    CHECK(RuntimeHost(root.string()).status().state == RtState::NotInstalled);
    CHECK(!should_isolate_reims_registry(root));   // unknown, not absent: keep the legacy registry
    CHECK(!fs::exists(root / "runtime/config/reims-ctl"));
    // Choosing again is refused until storage is reset.
    CHECK(!select_runtime_storage(root, base / "new-storage", error, kRoomy));
    CHECK(reset_runtime_storage(root, error));
    for (auto suffix : kStorageLinks) CHECK(plain_folder(root / suffix) && fs::is_empty(root / suffix));
    CHECK(!fs::exists(root / "runtime/config/storage-path.txt") && fs::exists(root / "runtime/config/storage-path-before-reset.txt"));
    CHECK(!fs::exists(root / "runtime/config/runtime-ready.json") && fs::exists(root / "runtime/config/runtime-ready-before-reset.json"));
    CHECK(check_runtime_storage(root).ok && runtime_storage_path(root) == root / "runtime/reims-ctl");
    CHECK(!reset_runtime_storage(root, error));   // healthy now: nothing to reset
    CHECK(select_runtime_storage(root, base / "new-storage", error, kRoomy));
    drop_links(root);

    // Only some links broken: the reachable one and its data stay.
    const auto partial = base / "partial-app", storage = base / "partial-storage";
    CHECK(select_runtime_storage(partial, storage, error, kRoomy));
    std::ofstream(partial / "runtime/reims-ctl/vms/disk.qcow2") << "keep me";
    fs::remove_all(storage / "tmp");
    CHECK(!check_runtime_storage(partial).ok);
    CHECK(reset_runtime_storage(partial, error));
    CHECK(is_link(partial / "runtime/reims-ctl/vms") && fs::exists(storage / "vms/disk.qcow2"));
    CHECK(plain_folder(partial / "cache/tmp") && fs::exists(partial / "runtime/config/storage-path.txt"));
    CHECK(check_runtime_storage(partial).ok);
    drop_links(partial);

    // A drive letter that isn't there at all: "reconnect it" rather than "it was deleted".
    if (const wchar_t letter = missing_drive()) {
        const auto unplugged = base / "unplugged-app";
        fs::create_directories(unplugged / "runtime/reims-ctl");
        CHECK(make_junction(unplugged / "runtime/reims-ctl/vms", std::wstring(1, letter) + L":\\Orchard-Runtime\\vms"));
        const auto h = check_runtime_storage(unplugged);
        CHECK(!h.ok && h.drive_missing && h.message.find("isn't connected") != std::string::npos);
        CHECK(h.problem == StorageProblem::DriveMissing && h.retry_first && h.message.find("Check again") != std::string::npos);
        drop_links(unplugged);
    }
    return 0;
}

// Why storage can't be opened decides the advice: only folders that are really gone point at a
// reset. A locked or not-ready drive (injected: no such hardware here) says unlock and check again.
int classification(const fs::path& base) {
    // The real probe, on states this PC can produce.
    const auto here = base / "probe";
    fs::create_directories(here);
    std::ofstream(here / "file.txt") << "x";
    CHECK(probe_storage_target(here) == StorageTarget::Found);
    CHECK(probe_storage_target(here / "gone") == StorageTarget::NotFound);
    CHECK(probe_storage_target(here / "gone/deeper") == StorageTarget::NotFound);
    CHECK(probe_storage_target(here / "file.txt") == StorageTarget::Unreadable);   // there, but not a folder
    if (const wchar_t letter = missing_drive())
        CHECK(probe_storage_target(std::wstring(1, letter) + L":\\Orchard-Runtime\\vms") == StorageTarget::DriveMissing);

    const auto root = base / "classified-app", storage = base / "classified-storage";
    std::string error;
    CHECK(select_runtime_storage(root, storage, error, kRoomy));
    // Healthy storage never asks the probe, whatever it would say.
    CHECK(check_runtime_storage(root, [](const fs::path&) { return StorageTarget::DriveMissing; }).ok);
    fs::remove_all(storage);
    const auto as = [&](StorageTarget state) { return check_runtime_storage(root, [=](const fs::path&) { return state; }); };

    auto h = as(StorageTarget::DriveUnavailable);   // BitLocker-locked, not ready, offline share
    CHECK(!h.ok && h.problem == StorageProblem::DriveUnavailable && h.retry_first && !h.drive_missing);
    CHECK(h.message.find("can't be read right now") != std::string::npos && h.message.find("Check again") != std::string::npos);
    CHECK(h.message.find("moved or deleted") == std::string::npos);
    CHECK(std::string(storage_problem_id(h.problem)) == "drive_unavailable");
    h = as(StorageTarget::Unreadable);   // e.g. access denied on the folder itself
    CHECK(h.problem == StorageProblem::DriveUnavailable && h.retry_first);
    h = as(StorageTarget::Found);        // opens now: the link is what's broken, not the data
    CHECK(h.problem == StorageProblem::DriveUnavailable && h.retry_first);
    h = as(StorageTarget::DriveMissing);
    CHECK(h.problem == StorageProblem::DriveMissing && h.drive_missing && h.retry_first);
    CHECK(std::string(storage_problem_id(h.problem)) == "drive_missing");
    h = as(StorageTarget::NotFound);
    CHECK(h.problem == StorageProblem::FoldersMissing && !h.retry_first && !h.drive_missing);
    CHECK(std::string(storage_problem_id(h.problem)) == "folders_missing");
    // Mixed: only the vms junction's target is on a drive that can't be read, everything else reads
    // as gone. The runtime may come back, so the advice is to check again, not "deleted".
    const auto vms_target = (storage / "vms").lexically_normal();
    int asked_vms = 0;
    h = check_runtime_storage(root, [&](const fs::path& p) {
        if (_wcsicmp(p.lexically_normal().c_str(), vms_target.c_str()) != 0) return StorageTarget::NotFound;
        ++asked_vms;
        return StorageTarget::DriveUnavailable;
    });
    CHECK(asked_vms == 1 && h.problem == StorageProblem::DriveUnavailable && h.retry_first);
    CHECK(std::string(storage_problem_id(StorageProblem::None)).empty());
    drop_links(root);
    return 0;
}

// Uninstall: Orchard's own folders go, even behind junctions; nothing a link merely leads to does.
int removal(const fs::path& base) {
    const auto root = base / "installed", storage = base / "picked" / "Orchard-Runtime", unrelated = base / "unrelated";
    std::string error;
    CHECK(select_runtime_storage(root, storage, error, kRoomy));
    std::ofstream(root / "runtime/reims-ctl/vms/disk.qcow2") << "macOS";
    std::ofstream(root / "cache/tmp/scratch") << "temp";
    fs::create_directories(root / "runtime/config/guest");
    std::ofstream(root / "runtime/config/apps.json") << "[]";
    fs::create_directories(root / "logs");
    std::ofstream(root / "logs/provision.log") << "log";
    fs::create_directories(unrelated);
    std::ofstream(unrelated / "precious.txt") << "not Orchard's";
    std::ofstream(base / "picked" / "own-file.txt") << "the user's";
    // A link inside Orchard's data to someone else's folder, and the installers link pointed elsewhere.
    CHECK(make_junction(root / "runtime/reims-ctl/vms/link-out", unrelated.wstring()));
    CHECK(make_junction(root / "runtime/shared-out", unrelated.wstring()));
    CHECK(RemoveDirectoryW((root / "runtime/reims-ctl/installers").c_str()));
    CHECK(make_junction(root / "runtime/reims-ctl/installers", unrelated.wstring()));
    std::vector<fs::path> kept;
    CHECK(remove_runtime_data(root, kept, error));
    CHECK(!fs::exists(storage / "vms") && !fs::exists(storage / "tmp"));
    CHECK(fs::exists(storage / "installers"));            // the link didn't lead there any more
    CHECK(fs::exists(unrelated / "precious.txt") && fs::exists(base / "picked" / "own-file.txt"));
    CHECK(!fs::exists(root / "runtime") && !fs::exists(root / "cache") && !fs::exists(root / "logs"));
    bool listed = false;
    for (const auto& p : kept) listed = listed || fs::equivalent(p, unrelated);
    CHECK(listed);
    // A drive root is never taken for a Orchard folder (tried on a letter with no drive behind it).
    if (const wchar_t letter = missing_drive()) CHECK(!remove_runtime_data(fs::path(std::wstring(1, letter) + L":\\"), kept, error));

    // A Orchard folder whose storage link is dangling still uninstalls, and the link goes too.
    const auto broken = base / "broken-install", broken_storage = base / "broken-storage";
    CHECK(select_runtime_storage(broken, broken_storage, error, kRoomy));
    fs::remove_all(broken_storage);
    kept.clear();
    CHECK(remove_runtime_data(broken, kept, error));
    CHECK(!fs::exists(broken / "runtime") && !is_link(broken / "cache/tmp"));

    // Shortcuts: only those that start this installation's launcher.
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::wstring launcher = (fs::path(self).parent_path() / L"orchardlaunch.exe").wstring();
    const auto programs = base / "start", desktop = base / "desktop";
    fs::create_directories(programs); fs::create_directories(desktop);
    std::string lnk;
    CHECK(create_app_shortcuts_in("Sketch", "com.example.sketch", "", programs, desktop, lnk));
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CHECK(write_foreign_link(desktop / "Notepad.lnk"));
    CoUninitialize();
    std::ofstream(programs / "Broken.lnk") << "not a shortcut";
    CHECK(remove_launcher_shortcuts_in({programs, desktop, base / "missing"}, launcher) == 2);
    CHECK(!fs::exists(programs / "Sketch.lnk") && !fs::exists(desktop / "Sketch.lnk"));
    CHECK(fs::exists(desktop / "Notepad.lnk") && fs::exists(programs / "Broken.lnk"));
    return 0;
}

int checks() {
    CHECK(memory_check(4ull << 30).level == "warn");
    CHECK(memory_check(6ull << 30).level == "info");          // exactly the minimum is enough
    CHECK(memory_check(8ull << 30).detail.find("iOS Simulator") != std::string::npos);
    CHECK(memory_check(16ull << 30).level == "ok");
    CHECK(processor_check("AuthenticAMD", "AMD Ryzen 7", false).level == "warn");
    CHECK(processor_check("GenuineIntel", "Intel Core i7", false).level == "ok");
    CHECK(processor_check("AuthenticAMD", "", true).level == "ok");   // the emulation note covers ARM PCs
    CHECK(drive_checks("E:", "FAT32", false).at(0).level == "fail");
    CHECK(drive_checks("E:", "exFAT", false).at(0).level == "warn");
    CHECK(drive_checks("C:", "NTFS", false).at(0).level == "ok");
    const auto removable = drive_checks("E:", "NTFS", true);
    CHECK(removable.size() == 2 && removable[1].id == "removable" && removable[1].level == "warn");
    return 0;
}
}

// From before the rename: shortcuts to wsmlaunch.exe in Programs\WSM open the moved, renamed
// launcher with their icon; others stay. And the macOS account each Mac signs in to.
Microsoft::WRL::ComPtr<IShellLinkW> open_link(const fs::path& lnk) {
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    Microsoft::WRL::ComPtr<IPersistFile> persist;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
        FAILED(link.As(&persist)) || FAILED(persist->Load(lnk.c_str(), STGM_READ))) return nullptr;
    return link;
}
bool write_old_link(const fs::path& lnk, const fs::path& target, const fs::path& icon) {
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    Microsoft::WRL::ComPtr<IPersistFile> persist;
    return SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) &&
           SUCCEEDED(link->SetPath(target.c_str())) && SUCCEEDED(link->SetArguments(L"\"com.example.sketch\"")) &&
           SUCCEEDED(link->SetWorkingDirectory(target.parent_path().c_str())) &&
           SUCCEEDED(link->SetIconLocation(icon.c_str(), 0)) && SUCCEEDED(link.As(&persist)) &&
           SUCCEEDED(persist->Save(lnk.c_str(), TRUE));
}
int wsm_migration(const fs::path& base) {
    const auto old_root = base / "Programs" / "WSM", root = base / "Programs" / "Orchard", links = base / "old-links";
    fs::create_directories(root / "bin");
    fs::create_directories(root / "runtime" / "icons");
    fs::create_directories(links);
    std::ofstream(root / "bin" / "orchardlaunch.exe") << "x";
    std::ofstream(root / "bin" / "OrchardManager.exe") << "x";
    std::ofstream(root / "runtime" / "icons" / "sketch.ico") << "x";
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CHECK(write_old_link(links / "Sketch.lnk", old_root / "bin" / "wsmlaunch.exe", old_root / "runtime" / "icons" / "sketch.ico"));
    // In this folder already, under the old program name (an update that didn't move it).
    CHECK(write_old_link(links / "Manager.lnk", root / "bin" / "WsmManager.exe", root / "bin" / "WsmManager.exe"));
    CHECK(write_foreign_link(links / "Notepad.lnk"));
    CoUninitialize();
    CHECK(migrate_wsm_shortcuts_in({links, base / "missing"}, root, {old_root}) == 2);
    CHECK(migrate_wsm_shortcuts_in({links}, root, {old_root}) == 0);   // once
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    wchar_t target[MAX_PATH]{}, args[256]{}, work[MAX_PATH]{}, icon[MAX_PATH]{};
    int index = -1;
    auto sketch = open_link(links / "Sketch.lnk");
    CHECK(sketch && SUCCEEDED(sketch->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH)) &&
          SUCCEEDED(sketch->GetArguments(args, 256)) && SUCCEEDED(sketch->GetWorkingDirectory(work, MAX_PATH)) &&
          SUCCEEDED(sketch->GetIconLocation(icon, MAX_PATH, &index)));
    CHECK(_wcsicmp(target, (root / "bin" / "orchardlaunch.exe").c_str()) == 0);
    CHECK(std::wstring(args) == L"\"com.example.sketch\"" && _wcsicmp(work, (root / "bin").c_str()) == 0);
    CHECK(_wcsicmp(icon, (root / "runtime" / "icons" / "sketch.ico").c_str()) == 0 && index == 0);
    auto manager = open_link(links / "Manager.lnk");
    CHECK(manager && SUCCEEDED(manager->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH)));
    CHECK(_wcsicmp(target, (root / "bin" / "OrchardManager.exe").c_str()) == 0);
    auto notepad = open_link(links / "Notepad.lnk");
    CHECK(notepad && SUCCEEDED(notepad->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH)));
    CHECK(_wcsicmp(target, L"C:\\Windows\\notepad.exe") == 0);
    sketch.Reset(); manager.Reset(); notepad.Reset();
    CoUninitialize();

    // The account: "orchard" for a Mac this build sets up, "wsm" for one that existed before.
    const std::string mac = (base / "mac").string();
    CHECK(orchard::runtime::runtime_guest_user(mac) == "orchard");
    fs::create_directories(fs::path(orchard::runtime::runtime_vm_toml_path(mac)).parent_path());
    std::ofstream(orchard::runtime::runtime_vm_toml_path(mac)) << "ssh_port = 2222\n";
    CHECK(orchard::runtime::runtime_guest_user(mac) == "wsm");
    CHECK(orchard::runtime::guest_ssh_target(mac) == "wsm@127.0.0.1");
    CHECK(orchard::runtime::save_runtime_guest_user(mac, "orchard"));
    CHECK(orchard::runtime::runtime_guest_user(mac) == "orchard");
    CHECK(!orchard::runtime::save_runtime_guest_user(mac, "x y; rm"));   // never a shell word
    std::ofstream(orchard::runtime::guest_user_file(mac)) << "Bad Name\r\n";
    CHECK(orchard::runtime::runtime_guest_user(mac) == "wsm");

    // The registry after the move: the gone folder of wsm-default points into the new root; a
    // folder that exists, and a VM that isn't under the new root, stay as they are.
    const auto registry = root / "runtime" / "config" / "reims-ctl";
    const auto vm = root / "runtime" / "reims-ctl" / "vms" / "wsm-default";
    fs::create_directories(registry);
    fs::create_directories(vm / "pre-update");
    std::ofstream(vm / "vm.toml") << "x";
    const std::string kept = (base / "mac").string();
    {
        std::ofstream(registry / "vms.toml", std::ios::binary)
            << "[[vm]]\r\nname = \"wsm-default\"\r\ndir = '" << (old_root / "runtime" / "reims-ctl" / "vms" / "wsm-default").string() << "'\r\n\r\n"
            << "[[vm]]\nname = \"other\"\ndir = \"" << (old_root / "other").generic_string() << "\"\n"
            << "[[vm]]\nname = \"wsm-default\"\ndir = '" << kept << "'\n";
    }
    CHECK(heal_reims_registry(registry, root) == 1);
    CHECK(heal_reims_registry(registry, root) == 0);
    {
        std::ifstream in(registry / "vms.toml", std::ios::binary);
        const std::string t{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        CHECK(t == "[[vm]]\r\nname = \"wsm-default\"\r\ndir = '" + vm.lexically_normal().string() + "'\r\n\r\n" +
                   "[[vm]]\nname = \"other\"\ndir = \"" + (old_root / "other").generic_string() + "\"\n" +
                   "[[vm]]\nname = \"wsm-default\"\ndir = '" + kept + "'\n");
    }
    CHECK(heal_reims_registry(base / "no-registry", root) == 0);

    // The VM folder's marks, and the restore point's copy, under their new names; never over one.
    std::ofstream(vm / "wsm-profile") << "2\n";
    std::ofstream(vm / "wsm-installing") << "x";
    std::ofstream(vm / "wsm-welcome-restart") << "x";
    std::ofstream(vm / "orchard-welcome-restart") << "new";
    std::ofstream(vm / "pre-update" / "wsm-profile") << "1\n";
    rename_wsm_vm_markers(vm);
    CHECK(fs::exists(vm / "orchard-profile") && !fs::exists(vm / "wsm-profile") && fs::exists(vm / "orchard-installing"));
    CHECK(fs::exists(vm / "wsm-welcome-restart") && fs::file_size(vm / "orchard-welcome-restart") == 3);
    CHECK(fs::exists(vm / "pre-update" / "orchard-profile") && !fs::exists(vm / "pre-update" / "wsm-profile"));
    return 0;
}

// Settings > Storage names the drive from GetFinalPathNameByHandle, which starts with "\\?\".
int final_paths(const fs::path& base) {
    CHECK(strip_extended_path_prefix("\\\\?\\D:\\Orchard-Runtime\\vms\\disk.qcow2") == "D:\\Orchard-Runtime\\vms\\disk.qcow2");
    CHECK(strip_extended_path_prefix("\\\\?\\UNC\\server\\share\\x") == "\\\\server\\share\\x");
    CHECK(strip_extended_path_prefix("C:\\Orchard") == "C:\\Orchard" && strip_extended_path_prefix("").empty());
    CHECK(strip_extended_path_prefix("\\?\\C:\\x") == "\\?\\C:\\x");   // not the prefix: left alone
    // What the API does with a real file: the drive letter comes out.
    const auto file = base / "final-path-probe.txt";
    std::ofstream(file) << "x";
    HANDLE h = CreateFileW(file.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    char fin[MAX_PATH * 2] = {};
    const DWORD n = GetFinalPathNameByHandleA(h, fin, sizeof(fin), FILE_NAME_NORMALIZED);
    CloseHandle(h);
    CHECK(n > 6 && n < sizeof(fin));
    const std::string bare = strip_extended_path_prefix(fin);
    CHECK(bare.size() > 2 && bare[1] == ':' && std::toupper(static_cast<unsigned char>(bare[0])) == std::toupper(static_cast<unsigned char>(base.string()[0])));
    return 0;
}

// Windows' RedirectionGuard, which an Orchard started by Inno Setup 6.7 inherited: it refuses the
// junctions "Choose storage location" makes (error 448). The storage must read as intact but
// blocked, never as a drive that can't be read, and a reset must leave it alone. The guard can't
// be turned off again, so this runs in a child process (main's --guarded).
int guarded_child(const fs::path& root) {
    DWORD enforce = 1;   // PROCESS_MITIGATION_REDIRECTION_TRUST_POLICY.EnforceRedirectionTrust
    if (!SetProcessMitigationPolicy(static_cast<PROCESS_MITIGATION_POLICY>(16), &enforce, sizeof(enforce))) {
        std::cout << "SKIP: RedirectionGuard isn't available on this Windows\n"; return 0;
    }
    HANDLE h = CreateFileW((root / "runtime/reims-ctl/vms").c_str(), FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); std::cout << "SKIP: RedirectionGuard didn't block the test junction\n"; return 0; }
    CHECK(GetLastError() == 448);
    const auto health = check_runtime_storage(root);
    CHECK(!health.ok && health.problem == StorageProblem::LinksBlocked && !health.drive_missing && health.retry_first);
    CHECK(std::string(storage_problem_id(health.problem)) == "links_blocked");
    CHECK(health.message.find("Quit Orchard") != std::string::npos && health.message.find("can't be read") == std::string::npos);
    CHECK(health.unreachable.size() == 3);   // the links; the chosen folder itself opens
    std::string error;
    CHECK(!reset_runtime_storage(root, error) && error.find("intact") != std::string::npos);
    CHECK(is_link(root / "runtime/reims-ctl/vms") && is_link(root / "runtime/reims-ctl/installers") && is_link(root / "cache/tmp"));
    CHECK(fs::exists(root / "runtime/config/storage-path.txt") && fs::exists(root / "runtime/config/runtime-ready.json"));
    std::cout << "guarded: storage reads as blocked, reset refused\n";
    return 0;
}

int redirection_guard(const fs::path& base) {
    const auto root = base / "guarded-app";
    std::string error;
    CHECK(select_runtime_storage(root, base / "guarded-storage", error, kRoomy));
    std::ofstream(root / "runtime/config/runtime-ready.json") << "{}";
    CHECK(check_runtime_storage(root).ok);
    wchar_t self[MAX_PATH * 2] = {};
    CHECK(GetModuleFileNameW(nullptr, self, MAX_PATH * 2) > 0);
    std::wstring cmd = L"\"" + std::wstring(self) + L"\" --guarded \"" + root.wstring() + L"\"";
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    CHECK(CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi));
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    if (code) std::cerr << "guarded child failed at line " << code << '\n';
    CHECK(code == 0);
    CHECK(check_runtime_storage(root).ok);   // nothing changed for an unguarded Orchard
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--guarded") return guarded_child(fs::u8path(argv[2]));
    const auto parent = fs::current_path();
    const auto base = parent / ("orchard-storage-test-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(base);
    // An exception (a file system call in the test itself, say) is reported, and still cleaned up after.
    int failed = 0;
    try {
        failed = selection(base, parent);
        if (!failed) failed = dangling(base);
        if (!failed) failed = classification(base);
        if (!failed) failed = removal(base);
        if (!failed) failed = checks();
        if (!failed) failed = final_paths(base);
        if (!failed) failed = wsm_migration(base);
        if (!failed) failed = redirection_guard(base);
    } catch (const std::exception& e) {
        std::cerr << "FAILED with an exception: " << e.what() << '\n';
        failed = 8;
    }
    // Delete every test junction before recursively cleaning this verified unique test directory.
    for (const auto& name : {"app", "dangling-app", "partial-app", "unplugged-app", "installed", "broken-install", "guarded-app"})
        drop_links(base / name);
    std::error_code ec;
    for (fs::recursive_directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec))
        if (is_link(it->path())) { RemoveDirectoryW(it->path().c_str()); it.disable_recursion_pending(); }
    if (base.parent_path() != parent || base.filename().string().rfind("orchard-storage-test-", 0) != 0) return 9;
    fs::remove_all(base);
    if (failed) return failed;
    std::cout << "PASS: storage redirected; dangling storage detected and reset; uninstall removes only Orchard's folders\n";
}
