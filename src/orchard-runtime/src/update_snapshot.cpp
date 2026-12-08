#include "orchard/update_snapshot.hpp"
#include "orchard/child_processes.hpp"
#include "orchard/process_identity.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>

namespace fs = std::filesystem;

namespace orchard::runtime {
namespace {

// Saved with the disk snapshot and put back with it. vm.toml is required; the others are copied
// when present (opencore.qcow2 because a graphics change rebuilds it to match vm.toml,
// orchard-profile because it records which disk controller vm.toml was last moved to).
const char* const kSavedFiles[] = {"vm.toml", "opencore.qcow2", "OVMF_VARS.fd", "orchard-profile"};
constexpr const char* kKeepDir = "pre-update";
constexpr const char* kStagingDir = "pre-update.new";
constexpr const char* kMetaFile = "snapshot.json";
constexpr const char* kRestoreSuffix = ".restore";
// Room for the copies and qcow2's new snapshot tables, with plenty to spare.
constexpr uint64_t kMinFreeBytes = 256ull << 20;

// One change at a time: a restore must not interleave with a create or remove from another thread.
std::mutex op_mutex;

std::string disk_of(const UpdateSnapshotPaths& p) { return p.vm_dir + "\\disk.qcow2"; }
std::string keep_dir(const UpdateSnapshotPaths& p) { return p.vm_dir + "\\" + kKeepDir; }
std::string staging_dir(const UpdateSnapshotPaths& p) { return p.vm_dir + "\\" + kStagingDir; }
std::string quoted(const std::string& s) { return "\"" + s + "\""; }

void log_line(const UpdateSnapshotPaths& p, const std::string& text) {
    if (!p.log.empty()) std::ofstream(p.log, std::ios::app) << text << "\n";
}

// Runs the bundled qemu-img with its output going to a temporary file, and waits on the process
// rather than on a pipe: a child started meanwhile by another thread could inherit a pipe's write
// end and keep it open. timeout_ms is only for read-only commands; a snapshot being created,
// applied or deleted is never killed halfway, as that could leave the disk inconsistent.
int run_qemu_img(const UpdateSnapshotPaths& p, const std::string& args, std::string* out,
                 DWORD timeout_ms = INFINITE, bool log_success = true) {
    char temp_dir[MAX_PATH + 1]{}, temp_file[MAX_PATH + 1]{};
    if (!GetTempPathA(sizeof(temp_dir), temp_dir) || !GetTempFileNameA(temp_dir, "wsq", 0, temp_file)) return -1;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE output = CreateFileA(temp_file, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (output == INVALID_HANDLE_VALUE) { DeleteFileA(temp_file); return -1; }
    HANDLE nul = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOA si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    si.hStdOutput = output; si.hStdError = output; si.hStdInput = nul;
    PROCESS_INFORMATION pi{};
    std::string line = quoted(p.qemu_img) + " " + args;
    const BOOL started = create_owned_process_a(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                                nullptr, nullptr, &si, &pi);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!started) { CloseHandle(output); log_line(p, "qemu-img " + args + " -> couldn't start"); return -1; }
    DWORD code = 1;
    if (WaitForSingleObject(pi.hProcess, timeout_ms) != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
        code = static_cast<DWORD>(-1);
    } else {
        GetExitCodeProcess(pi.hProcess, &code);
    }
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    // The child wrote through the same file object, so its position is at the end now.
    std::string text;
    SetFilePointer(output, 0, nullptr, FILE_BEGIN);
    char chunk[4096]; DWORD n = 0;
    while (ReadFile(output, chunk, sizeof(chunk), &n, nullptr) && n) text.append(chunk, n);
    CloseHandle(output);
    if (code != 0 || log_success) log_line(p, "qemu-img " + args + " -> " + std::to_string(static_cast<int>(code)) + "\n" + text);
    if (out) *out = std::move(text);
    return static_cast<int>(code);
}

// Reads the JSON string starting at s[i] == '"'; leaves i on its closing quote.
bool read_json_string(const std::string& s, size_t& i, std::string& value) {
    value.clear();
    for (++i; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"') return true;
        if (c != '\\') { value += c; continue; }
        if (++i >= s.size()) return false;
        switch (s[i]) {
            case 'n': value += '\n'; break;
            case 't': value += '\t'; break;
            case 'r': value += '\r'; break;
            case 'b': value += '\b'; break;
            case 'f': value += '\f'; break;
            case 'u': {
                if (i + 4 >= s.size()) return false;
                const unsigned long cp = std::strtoul(s.substr(i + 1, 4).c_str(), nullptr, 16);
                value += cp < 0x80 ? static_cast<char>(cp) : '?';   // only ASCII names matter here
                i += 4;
                break;
            }
            default: value += s[i];   // \" \\ \/
        }
    }
    return false;
}

size_t skip_space(const std::string& s, size_t i) {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    return i;
}

std::string json_escape(const std::string& s) {
    std::string r;
    for (const char c : s) {
        if (c == '"' || c == '\\') { r += '\\'; r += c; }
        else if (static_cast<unsigned char>(c) < 0x20) r += ' ';
        else r += c;
    }
    return r;
}

// Top-level fields of a flat JSON object: strings unescaped, other values as written.
std::map<std::string, std::string> flat_json_fields(const std::string& s) {
    std::map<std::string, std::string> fields;
    size_t i = skip_space(s, 0);
    if (i >= s.size() || s[i] != '{') return fields;
    for (++i;;) {
        i = skip_space(s, i);
        if (i >= s.size() || s[i] != '"') break;
        std::string key, value;
        if (!read_json_string(s, i, key)) break;
        i = skip_space(s, i + 1);
        if (i >= s.size() || s[i] != ':') break;
        i = skip_space(s, i + 1);
        if (i < s.size() && s[i] == '"') {
            if (!read_json_string(s, i, value)) break;
            ++i;
        } else {
            const size_t end = s.find_first_of(",}", i);
            if (end == std::string::npos) break;
            value = s.substr(i, end - i);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.pop_back();
            i = end;
        }
        fields[key] = value;
        i = skip_space(s, i);
        if (i < s.size() && s[i] == ',') { ++i; continue; }
        break;
    }
    return fields;
}

bool read_meta(const UpdateSnapshotPaths& p, UpdateSnapshot& meta) {
    std::ifstream f(keep_dir(p) + "\\" + kMetaFile, std::ios::binary);
    if (!f) return false;
    const std::string text{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    auto fields = flat_json_fields(text);
    if (!is_orchard_snapshot_name(fields["name"])) return false;
    meta.name = fields["name"];
    meta.from_version = fields["from_version"];
    meta.to_version = fields["to_version"];
    meta.created_unix = std::strtoll(fields["created_unix"].c_str(), nullptr, 10);
    return true;
}

bool write_meta(const std::string& dir, const UpdateSnapshot& meta) {
    std::ofstream f(dir + "\\" + kMetaFile, std::ios::binary | std::ios::trunc);
    f << "{\"name\": \"" << json_escape(meta.name) << "\", \"from_version\": \"" << json_escape(meta.from_version)
      << "\", \"to_version\": \"" << json_escape(meta.to_version) << "\", \"created_unix\": " << meta.created_unix << "}\n";
    f.close();
    return !f.fail();
}

// shared: read with -U, which is safe while macOS runs (the listing is all it reads).
bool list_snapshots(const UpdateSnapshotPaths& p, std::vector<std::string>& names, bool shared) {
    std::string out;
    const std::string args = std::string("info ") + (shared ? "-U " : "") + "--output=json " + quoted(disk_of(p));
    if (run_qemu_img(p, args, &out, 2 * 60 * 1000, false) != 0) return false;
    return parse_qcow2_snapshot_names(out, names);
}

bool delete_orchard_snapshots(const UpdateSnapshotPaths& p, const std::vector<std::string>& names) {
    bool ok = true;
    for (const auto& name : names)
        if (is_orchard_snapshot_name(name) && run_qemu_img(p, "snapshot -d " + name + " " + quoted(disk_of(p)), nullptr) != 0)
            ok = false;
    return ok;
}

bool vm_running(const UpdateSnapshotPaths& p) {
    std::ifstream f(p.vm_dir + "\\qemu.pid");
    DWORD pid = 0;
    if (!(f >> pid) || !pid) return false;
    return process_runs_executable(pid, p.qemu_system);
}

// What every change needs: macOS installed and stopped, setup not running, qemu-img present.
bool ready_to_change(const UpdateSnapshotPaths& p, std::string& err) {
    std::error_code ec;
    if (!p.setup_marker.empty() && fs::exists(p.setup_marker, ec)) { err = "macOS is still being set up."; return false; }
    if (vm_running(p)) { err = "macOS must be shut down first."; return false; }
    if (!fs::exists(p.qemu_img, ec)) { err = "Orchard's QEMU tools weren't found. Repair Orchard and try again."; return false; }
    return true;
}

void remove_restore_copies(const UpdateSnapshotPaths& p) {
    std::error_code ec;
    for (const char* name : kSavedFiles) fs::remove(p.vm_dir + "\\" + name + kRestoreSuffix, ec);
}

} // namespace

bool is_orchard_snapshot_name(const std::string& name) {
    // wsm-: taken before the rename (wsm-pre-update), and still restored or removed.
    for (const std::string prefix : {"orchard-", "wsm-"}) {
        if (name.size() <= prefix.size() || name.compare(0, prefix.size(), prefix) != 0) continue;
        return std::all_of(name.begin() + prefix.size(), name.end(),
                           [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; });
    }
    return false;
}

bool parse_qcow2_snapshot_names(const std::string& s, std::vector<std::string>& names) {
    names.clear();
    size_t i = s.find('{');   // anything qemu-img printed before the JSON
    if (i == std::string::npos) return false;
    int depth = 0, snapshots_depth = -1;
    std::string key, value;
    for (; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"') {
            if (!read_json_string(s, i, value)) return false;
            const size_t next = skip_space(s, i + 1);
            if (next < s.size() && s[next] == ':') { key = value; i = next; continue; }
            // A snapshot's own "name", not one inside some other object.
            if (snapshots_depth > 0 && depth == snapshots_depth + 1 && key == "name") names.push_back(value);
            continue;
        }
        if (c == '{' || c == '[') {
            ++depth;
            // An image without snapshots has no "snapshots" key at all: that is an empty list.
            if (c == '[' && depth == 2 && key == "snapshots") snapshots_depth = depth;
            key.clear();
        } else if (c == '}' || c == ']') {
            if (depth == snapshots_depth) snapshots_depth = -1;
            if (--depth == 0) return true;
            if (depth < 0) return false;
        }
    }
    return false;
}

UpdateSnapshotPaths update_snapshot_paths(const std::string& root, const std::string& vm) {
    UpdateSnapshotPaths p;
    p.vm_dir = root + "\\runtime\\reims-ctl\\vms\\" + vm;
    p.qemu_img = root + "\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-img.exe";
    p.qemu_system = root + "\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-system-x86_64.exe";
    p.setup_marker = root + "\\runtime\\config\\setup-running";
    p.log = root + "\\logs\\runtime.log";
    return p;
}

UpdateSnapshot update_snapshot_info(const std::string& root) { return update_snapshot_info(update_snapshot_paths(root)); }
bool create_update_snapshot(const std::string& root, const std::string& from_version, const std::string& to_version, std::string& err) {
    return create_update_snapshot(update_snapshot_paths(root), from_version, to_version, err);
}
bool restore_update_snapshot(const std::string& root, std::string& err) { return restore_update_snapshot(update_snapshot_paths(root), err); }
bool remove_update_snapshot(const std::string& root, std::string& err) { return remove_update_snapshot(update_snapshot_paths(root), err); }

UpdateSnapshot update_snapshot_info(const UpdateSnapshotPaths& p) {
    UpdateSnapshot meta;
    std::error_code ec;
    if (!read_meta(p, meta) || !fs::exists(keep_dir(p) + "\\vm.toml", ec) || !fs::exists(disk_of(p), ec)) return {};
    // Compacting the disk (qemu-img convert) leaves its snapshots behind. If qemu-img can't
    // be run at all, the metadata is trusted: restore checks the disk again before changing it.
    std::vector<std::string> names;
    if (list_snapshots(p, names, true) && std::find(names.begin(), names.end(), meta.name) == names.end()) return {};
    meta.exists = true;
    return meta;
}

bool create_update_snapshot(const UpdateSnapshotPaths& p, const std::string& from_version,
                            const std::string& to_version, std::string& err) {
    std::lock_guard<std::mutex> lock(op_mutex);
    std::error_code ec;
    if (!fs::exists(p.vm_dir + "\\vm.toml", ec) || !fs::exists(disk_of(p), ec)) { err = "macOS isn't installed."; return false; }
    if (!ready_to_change(p, err)) return false;
    const auto space = fs::space(p.vm_dir, ec);
    if (!ec && space.available < kMinFreeBytes) { err = "Not enough free space for a restore point of macOS."; return false; }
    std::vector<std::string> names;
    if (!list_snapshots(p, names, false)) { err = "Orchard couldn't read macOS's disk."; return false; }
    // Only one is kept: each one holds on to every block macOS has rewritten since it was taken.
    if (!delete_orchard_snapshots(p, names)) { err = "The previous restore point of macOS couldn't be removed."; return false; }
    // The saved files go to a staging folder first, so the kept folder only ever appears complete
    // and matching a snapshot that exists.
    const std::string keep = keep_dir(p), staging = staging_dir(p);
    fs::remove_all(staging, ec);
    fs::remove_all(keep, ec);   // belonged to the snapshot just deleted
    UpdateSnapshot meta;
    meta.name = kUpdateSnapshotName;
    meta.from_version = from_version;
    meta.to_version = to_version;
    meta.created_unix = static_cast<int64_t>(std::time(nullptr));
    bool saved = fs::create_directories(staging, ec) || fs::is_directory(staging, ec);
    for (const char* name : kSavedFiles) {
        const std::string from = p.vm_dir + "\\" + name;
        if (!saved || !fs::exists(from, ec)) continue;
        saved = fs::copy_file(from, staging + "\\" + name, fs::copy_options::overwrite_existing, ec) && !ec;
    }
    if (!saved || !write_meta(staging, meta)) {
        fs::remove_all(staging, ec);
        err = "Orchard couldn't save a copy of macOS's settings.";
        return false;
    }
    // Instant, and small at first; from now on the disk grows as macOS changes, until the snapshot
    // is restored or removed.
    if (run_qemu_img(p, std::string("snapshot -c ") + kUpdateSnapshotName + " " + quoted(disk_of(p)), nullptr) != 0) {
        fs::remove_all(staging, ec);
        err = "Orchard couldn't take a restore point of macOS's disk.";
        return false;
    }
    fs::rename(staging, keep, ec);
    if (ec) {
        run_qemu_img(p, std::string("snapshot -d ") + kUpdateSnapshotName + " " + quoted(disk_of(p)), nullptr);
        fs::remove_all(staging, ec);
        err = "Orchard couldn't save a copy of macOS's settings.";
        return false;
    }
    return true;
}

bool restore_update_snapshot(const UpdateSnapshotPaths& p, std::string& err) {
    std::lock_guard<std::mutex> lock(op_mutex);
    std::error_code ec;
    if (!fs::exists(disk_of(p), ec)) { err = "macOS isn't installed."; return false; }
    if (!ready_to_change(p, err)) return false;
    const std::string keep = keep_dir(p);
    UpdateSnapshot meta;
    if (!read_meta(p, meta) || !fs::exists(keep + "\\vm.toml", ec)) {
        err = "There's no restore point of macOS from before an update."; return false;
    }
    std::vector<std::string> names;
    if (!list_snapshots(p, names, false)) { err = "Orchard couldn't read macOS's disk."; return false; }
    if (std::find(names.begin(), names.end(), meta.name) == names.end()) {
        err = "The restore point is no longer on macOS's disk (compacting the disk removes it)."; return false;
    }
    // Copies first, next to the files they replace (same folder, so the swap below is a rename).
    // Until the disk is put back, nothing the VM uses has been touched.
    remove_restore_copies(p);
    for (const char* name : kSavedFiles) {
        const std::string saved = keep + "\\" + name;
        if (!fs::exists(saved, ec)) continue;
        if (!fs::copy_file(saved, p.vm_dir + "\\" + name + kRestoreSuffix, fs::copy_options::overwrite_existing, ec) || ec) {
            remove_restore_copies(p);
            err = "Orchard couldn't prepare macOS's saved settings. Nothing was changed."; return false;
        }
    }
    if (run_qemu_img(p, "snapshot -a " + meta.name + " " + quoted(disk_of(p)), nullptr) != 0) {
        remove_restore_copies(p);
        err = "macOS's disk couldn't be put back to the restore point. Its settings were left as they were."; return false;
    }
    bool swapped = true;
    for (const char* name : kSavedFiles) {
        const std::string copy = p.vm_dir + "\\" + name + kRestoreSuffix;
        if (!fs::exists(copy, ec)) continue;
        if (!MoveFileExA(copy.c_str(), (p.vm_dir + "\\" + name).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            swapped = false;
    }
    remove_restore_copies(p);
    if (!swapped) {
        // The snapshot and the saved files stay, so restoring again finishes the job.
        err = "macOS's disk was restored, but some of its settings couldn't be put back. Try restoring again.";
        return false;
    }
    // Done with it: deleting the snapshot lets qcow2 reuse the blocks it held (the file itself only
    // shrinks when compacted). A snapshot that won't go is only logged: the next create or remove
    // deletes any orchard- snapshot, with or without its folder.
    if (!delete_orchard_snapshots(p, {meta.name})) log_line(p, "The restored snapshot couldn't be deleted; it will be at the next update.");
    fs::remove_all(keep, ec);
    return true;
}

bool remove_update_snapshot(const UpdateSnapshotPaths& p, std::string& err) {
    std::lock_guard<std::mutex> lock(op_mutex);
    std::error_code ec;
    if (fs::exists(disk_of(p), ec)) {
        if (!ready_to_change(p, err)) return false;
        std::vector<std::string> names;
        if (!list_snapshots(p, names, false)) { err = "Orchard couldn't read macOS's disk."; return false; }
        if (!delete_orchard_snapshots(p, names)) { err = "The restore point of macOS couldn't be removed."; return false; }
    }
    fs::remove_all(staging_dir(p), ec);
    fs::remove_all(keep_dir(p), ec);
    if (ec) { err = "The restore point's saved settings couldn't be removed."; return false; }
    return true;
}

} // namespace orchard::runtime
