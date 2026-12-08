// The restore point taken before an update: a qcow2 snapshot made, listed, applied and deleted by
// the bundled qemu-img on a small scratch disk, plus the saved vm.toml, opencore.qcow2 and
// OVMF_VARS.fd. Without QEMU (CI) only the parsing is tested and the rest prints SKIP.
#include "orchard/update_snapshot.hpp"
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace orchard::runtime;

#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; return __LINE__; } } while (0)

namespace {

std::string env(const char* name) {
    char buf[32768]{};
    const DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    return n && n < sizeof(buf) ? std::string(buf, n) : std::string();
}

void write_file(const fs::path& p, const std::string& text) { std::ofstream(p, std::ios::binary | std::ios::trunc) << text; }
std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// Runs qemu-img for the test's own set-up and checks; returns its exit code.
int qemu_img(const std::string& exe, const std::string& args, std::string* out = nullptr) {
    char temp_dir[MAX_PATH + 1]{}, temp_file[MAX_PATH + 1]{};
    GetTempPathA(sizeof(temp_dir), temp_dir);
    GetTempFileNameA(temp_dir, "wst", 0, temp_file);
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE output = CreateFileA(temp_file, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    STARTUPINFOA si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = output; si.hStdError = output;
    PROCESS_INFORMATION pi{};
    std::string line = "\"" + exe + "\" " + args;
    if (!CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(output); return -1;
    }
    WaitForSingleObject(pi.hProcess, 120000);
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    std::string text; char chunk[4096]; DWORD n = 0;
    SetFilePointer(output, 0, nullptr, FILE_BEGIN);
    while (ReadFile(output, chunk, sizeof(chunk), &n, nullptr) && n) text.append(chunk, n);
    CloseHandle(output);
    if (out) *out = text;
    return static_cast<int>(code);
}

std::vector<std::string> snapshots(const std::string& exe, const std::string& disk) {
    std::string out;
    std::vector<std::string> names;
    if (qemu_img(exe, "info --output=json \"" + disk + "\"", &out) != 0 || !parse_qcow2_snapshot_names(out, names)) names = {"<unreadable>"};
    return names;
}
bool has(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }
size_t orchard_count(const std::vector<std::string>& v) { return std::count_if(v.begin(), v.end(), is_orchard_snapshot_name); }

int parsing() {
    std::vector<std::string> names;
    // The real shape from qemu-img 11: the "file" child also has a "name", which isn't a snapshot.
    const std::string info = R"({
    "children": [ { "name": "file", "info": { "children": [ ], "filename": "x.qcow2" } } ],
    "snapshots": [
        { "icount": 0, "name": "orchard-pre-update", "id": "1", "vm-state-size": 0 },
        { "icount": 0, "name": "my \"snap\" ]}", "id": "2", "vm-state-size": 0 }
    ],
    "filename": "x.qcow2", "format-specific": { "type": "qcow2", "data": { "compat": "1.1" } }
})";
    CHECK(parse_qcow2_snapshot_names(info, names));
    CHECK(names.size() == 2 && names[0] == "orchard-pre-update" && names[1] == "my \"snap\" ]}");
    // No snapshots: qemu-img leaves the key out.
    CHECK(parse_qcow2_snapshot_names("{\"children\": [], \"virtual-size\": 1, \"format\": \"qcow2\"}", names));
    CHECK(names.empty());
    CHECK(!parse_qcow2_snapshot_names("qemu-img: Could not open 'x': No such file", names));
    CHECK(!parse_qcow2_snapshot_names("{\"snapshots\": [ {\"name\": \"a\"", names));

    CHECK(is_orchard_snapshot_name("orchard-pre-update"));
    CHECK(is_orchard_snapshot_name("orchard-old-2"));
    CHECK(!is_orchard_snapshot_name("orchard-"));
    CHECK(!is_orchard_snapshot_name("orchard"));
    CHECK(!is_orchard_snapshot_name("orchard-x y"));
    CHECK(!is_orchard_snapshot_name("orchard-\" -d x"));
    CHECK(!is_orchard_snapshot_name("Orchard-pre-update"));
    CHECK(!is_orchard_snapshot_name("my snap"));
    CHECK(is_orchard_snapshot_name("wsm-pre-update"));   // taken before the rename
    CHECK(!is_orchard_snapshot_name("wsm-") && !is_orchard_snapshot_name("wsm") && !is_orchard_snapshot_name("wsm-x y"));
    return 0;
}

// A root laid out like an installation (with a space in its path), a 4 MiB disk and stand-ins for
// the files next to it.
struct Scratch {
    fs::path root, vm;
    UpdateSnapshotPaths paths;
    std::string disk, a_raw, b_raw;
};

void set_files(const Scratch& s, const std::string& tag) {
    write_file(s.vm / "vm.toml", "name = \"wsm-default\"\ngraphics = \"" + tag + "\"\n");
    write_file(s.vm / "opencore.qcow2", "opencore " + tag);
    write_file(s.vm / "OVMF_VARS.fd", "vars " + tag);
    write_file(s.vm / "orchard-profile", tag + "\n");
}
bool files_are(const Scratch& s, const std::string& tag) {
    return read_file(s.vm / "vm.toml") == "name = \"wsm-default\"\ngraphics = \"" + tag + "\"\n" &&
           read_file(s.vm / "opencore.qcow2") == "opencore " + tag && read_file(s.vm / "OVMF_VARS.fd") == "vars " + tag &&
           read_file(s.vm / "orchard-profile") == tag + "\n";
}

int snapshots_on_a_real_disk(const std::string& exe, const fs::path& base) {
    Scratch s;
    s.root = base / "orchard root";
    s.vm = s.root / "runtime" / "reims-ctl" / "vms" / "wsm-default";
    std::error_code ec;
    fs::remove_all(s.root, ec);
    fs::create_directories(s.vm);
    fs::create_directories(s.root / "logs");
    s.paths = update_snapshot_paths(s.root.string());
    CHECK(s.paths.vm_dir == s.vm.string());
    s.paths.qemu_img = exe;   // the installed one, with its DLLs; nothing else under that installation is used
    s.disk = (s.vm / "disk.qcow2").string();
    s.a_raw = (base / "a.raw").string();
    s.b_raw = (base / "b.raw").string();
    write_file(s.a_raw, std::string(4 << 20, 'A'));
    write_file(s.b_raw, std::string(4 << 20, 'B'));
    CHECK(qemu_img(exe, "create -f qcow2 \"" + s.disk + "\" 4M") == 0);
    CHECK(qemu_img(exe, "convert -n -f raw -O qcow2 \"" + s.a_raw + "\" \"" + s.disk + "\"") == 0);
    auto disk_is = [&](const std::string& raw) { return qemu_img(exe, "compare -f raw -F qcow2 \"" + raw + "\" \"" + s.disk + "\"") == 0; };
    CHECK(disk_is(s.a_raw));
    set_files(s, "a");
    std::string err;

    // Nothing yet; removing nothing is fine.
    CHECK(!update_snapshot_info(s.paths).exists);
    CHECK(remove_update_snapshot(s.paths, err));
    CHECK(!restore_update_snapshot(s.paths, err) && !err.empty());

    // Someone's own snapshots: one with a space, one that only looks like Orchard's.
    CHECK(qemu_img(exe, "snapshot -c \"user snap\" \"" + s.disk + "\"") == 0);
    CHECK(qemu_img(exe, "snapshot -c orchard \"" + s.disk + "\"") == 0);
    // An Orchard snapshot left over from earlier: create replaces it.
    CHECK(qemu_img(exe, "snapshot -c orchard-old \"" + s.disk + "\"") == 0);

    const int64_t before = static_cast<int64_t>(std::time(nullptr));
    err.clear();
    CHECK(create_update_snapshot(s.paths, "0.3.1", "0.3.2", err));
    CHECK(err.empty());
    auto info = update_snapshot_info(s.paths);
    CHECK(info.exists && info.name == kUpdateSnapshotName && info.from_version == "0.3.1" && info.to_version == "0.3.2");
    CHECK(info.created_unix >= before && info.created_unix <= before + 120);
    auto names = snapshots(exe, s.disk);
    CHECK(has(names, kUpdateSnapshotName) && !has(names, "orchard-old") && orchard_count(names) == 1);
    CHECK(has(names, "user snap") && has(names, "orchard"));
    CHECK(fs::exists(s.vm / "pre-update" / "vm.toml") && fs::exists(s.vm / "pre-update" / "snapshot.json"));
    CHECK(!fs::exists(s.vm / "pre-update.new"));

    // A second update: still one Orchard snapshot, with the new versions.
    CHECK(create_update_snapshot(s.paths, "0.3.2", "0.3.3-beta1", err));
    info = update_snapshot_info(s.paths);
    CHECK(info.exists && info.from_version == "0.3.2" && info.to_version == "0.3.3-beta1");
    names = snapshots(exe, s.disk);
    CHECK(orchard_count(names) == 1 && has(names, kUpdateSnapshotName) && has(names, "user snap") && has(names, "orchard"));

    // macOS changes things after the update.
    CHECK(qemu_img(exe, "convert -n -f raw -O qcow2 \"" + s.b_raw + "\" \"" + s.disk + "\"") == 0);
    CHECK(disk_is(s.b_raw));
    set_files(s, "b");

    // While the VM runs (qemu.pid names a live process that is the configured QEMU) nothing changes.
    {
        char self[MAX_PATH]{};
        GetModuleFileNameA(nullptr, self, MAX_PATH);
        auto running = s.paths;
        running.qemu_system = self;
        write_file(s.vm / "qemu.pid", std::to_string(GetCurrentProcessId()) + "\n");
        err.clear();
        CHECK(!restore_update_snapshot(running, err) && err.find("shut down") != std::string::npos);
        CHECK(!create_update_snapshot(running, "x", "y", err));
        CHECK(!remove_update_snapshot(running, err));
        CHECK(disk_is(s.b_raw) && files_are(s, "b") && update_snapshot_info(running).exists);
        // A stale pid (this test isn't qemu-system) doesn't count as running.
        CHECK(update_snapshot_info(s.paths).exists);
        fs::remove(s.vm / "qemu.pid");
    }
    // Setup running blocks it too.
    {
        auto setup = s.paths;
        setup.setup_marker = (s.root / "setup-running").string();
        write_file(setup.setup_marker, "");
        CHECK(!restore_update_snapshot(setup, err) && err.find("set up") != std::string::npos);
        fs::remove(setup.setup_marker);
    }

    // Restore: the disk and the files come back, and the snapshot is gone afterwards.
    err.clear();
    CHECK(restore_update_snapshot(s.paths, err));
    CHECK(err.empty());
    CHECK(disk_is(s.a_raw));
    CHECK(files_are(s, "a"));
    CHECK(!update_snapshot_info(s.paths).exists);
    names = snapshots(exe, s.disk);
    CHECK(orchard_count(names) == 0 && has(names, "user snap") && has(names, "orchard"));
    CHECK(!fs::exists(s.vm / "pre-update"));
    for (const char* f : {"vm.toml", "opencore.qcow2", "OVMF_VARS.fd", "orchard-profile"})
        CHECK(!fs::exists(s.vm / (std::string(f) + ".restore")));
    CHECK(!restore_update_snapshot(s.paths, err) && !err.empty());
    CHECK(qemu_img(exe, "check -q \"" + s.disk + "\"") == 0);

    // Remove: snapshot and saved files gone, other snapshots kept.
    CHECK(create_update_snapshot(s.paths, "0.3.3", "0.3.4", err));
    CHECK(update_snapshot_info(s.paths).exists);
    CHECK(remove_update_snapshot(s.paths, err));
    CHECK(!update_snapshot_info(s.paths).exists);
    names = snapshots(exe, s.disk);
    CHECK(orchard_count(names) == 0 && has(names, "user snap") && has(names, "orchard"));
    CHECK(!fs::exists(s.vm / "pre-update"));

    // Compacting (convert) drops every internal snapshot: info notices, restore refuses, and the
    // next update's create works over the leftover folder.
    CHECK(create_update_snapshot(s.paths, "0.3.4", "0.3.5", err));
    const std::string compacted = (s.vm / "disk.compact.qcow2").string();
    CHECK(qemu_img(exe, "convert -O qcow2 \"" + s.disk + "\" \"" + compacted + "\"") == 0);
    fs::remove(s.disk);
    fs::rename(compacted, s.disk);
    CHECK(snapshots(exe, s.disk).empty());
    CHECK(fs::exists(s.vm / "pre-update" / "snapshot.json"));
    CHECK(!update_snapshot_info(s.paths).exists);
    err.clear();
    CHECK(!restore_update_snapshot(s.paths, err) && err.find("no longer") != std::string::npos);
    CHECK(files_are(s, "a"));
    CHECK(create_update_snapshot(s.paths, "0.3.5", "0.3.6", err));
    CHECK(update_snapshot_info(s.paths).exists);

    // The root-based calls find this layout's disk too (their qemu-img is missing here, so info
    // trusts the metadata and changes refuse with a clear message).
    CHECK(update_snapshot_info(s.root.string()).exists);
    err.clear();
    CHECK(!create_update_snapshot(s.root.string(), "a", "b", err) && err.find("QEMU") != std::string::npos);

    CHECK(remove_update_snapshot(s.paths, err));
    CHECK(read_file(s.root / "logs" / "runtime.log").find("snapshot -c orchard-pre-update") != std::string::npos);
    fs::remove_all(s.root, ec);
    fs::remove(s.a_raw, ec);
    fs::remove(s.b_raw, ec);
    return 0;
}

} // namespace

int main() {
    if (int line = parsing()) return line;
    std::string exe = env("ORCHARD_TEST_QEMU_IMG");
    if (exe.empty()) exe = env("LOCALAPPDATA") + "\\Programs\\Orchard\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-img.exe";
    std::error_code ec;
    if (!fs::exists(exe, ec)) {
        std::cout << "SKIP: no qemu-img (" << exe << "); only parsing was tested\n";
        return 0;
    }
    std::string scratch = env("ORCHARD_TEST_SNAPSHOT_SCRATCH");
    if (scratch.empty()) scratch = ORCHARD_TEST_SCRATCH;
    const fs::path base = fs::absolute(scratch);
    // Never near a real installation's VMs.
    std::string lower = base.string();
    for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.find("\\programs\\orchard") != std::string::npos || lower.find("\\vms\\") != std::string::npos) {
        std::cerr << "refusing scratch folder " << base << "\n";
        return 1;
    }
    fs::create_directories(base);
    if (int line = snapshots_on_a_real_disk(exe, base)) return line;
    std::cout << "update snapshot tests passed against " << exe << "\n";
    return 0;
}
