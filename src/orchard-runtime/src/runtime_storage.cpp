#include "orchard/runtime_storage.hpp"
#include <windows.h>
#include <winioctl.h>
#include <fstream>
#include <iterator>
#include <vector>
#include <cstring>
#include <algorithm>
#include <cwctype>

#ifndef ERROR_UNTRUSTED_MOUNT_POINT
#define ERROR_UNTRUSTED_MOUNT_POINT 448L
#endif

namespace orchard::runtime {
namespace fs = std::filesystem;
namespace {
bool junction(const fs::path& link, const fs::path& target) {
    const std::wstring substitute = L"\\??\\" + fs::absolute(target).wstring();
    const std::wstring print = fs::absolute(target).wstring();
    const size_t substitute_bytes = substitute.size() * sizeof(wchar_t);
    const size_t print_bytes = print.size() * sizeof(wchar_t);
    const size_t path_bytes = substitute_bytes + print_bytes + 4;
    if (path_bytes + 16 > MAXIMUM_REPARSE_DATA_BUFFER_SIZE) return false;
    std::vector<unsigned char> buffer(16 + path_bytes, 0);
    const DWORD tag = IO_REPARSE_TAG_MOUNT_POINT;
    const WORD fields[] = {static_cast<WORD>(8 + path_bytes), 0, 0,
        static_cast<WORD>(substitute_bytes), static_cast<WORD>(substitute_bytes + 2),
        static_cast<WORD>(print_bytes)};
    std::memcpy(buffer.data(), &tag, 4);
    std::memcpy(buffer.data() + 4, fields, sizeof(fields));
    std::memcpy(buffer.data() + 16, substitute.c_str(), substitute_bytes + 2);
    std::memcpy(buffer.data() + 18 + substitute_bytes, print.c_str(), print_bytes + 2);
    HANDLE h = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD returned = 0;
    const bool ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buffer.data(),
        static_cast<DWORD>(buffer.size()), nullptr, 0, &returned, nullptr) != FALSE;
    CloseHandle(h);
    return ok;
}
bool empty_plain_directory(const fs::path& path) {
    const auto attrs = GetFileAttributesW(path.c_str());
    return attrs == INVALID_FILE_ATTRIBUTES ||
        (!(attrs & FILE_ATTRIBUTE_REPARSE_POINT) && fs::is_directory(path) && fs::is_empty(path));
}
std::wstring folded(const fs::path& path) {
    auto value = fs::absolute(path).lexically_normal().make_preferred().wstring();
    while (value.size() > 3 && value.back() == L'\\') value.pop_back();
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return value;
}
std::string utf8(const fs::path& path) {
    const auto value = path.u8string();
    return std::string(reinterpret_cast<const char*>(value.data()), value.size());
}
// Opens what a path names, following links: false for a link whose target is gone. On false,
// GetLastError() says why.
bool directory_opens(const fs::path& path) {
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    const bool directory = GetFileInformationByHandle(h, &info) && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    CloseHandle(h);
    if (!directory) SetLastError(ERROR_DIRECTORY);
    return directory;
}
// Blocked: RedirectionGuard on this process refuses the link (see StorageProblem::LinksBlocked).
enum class LinkState { Absent, Folder, Reachable, Unreachable, Blocked, Other };
LinkState link_state(const fs::path& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? LinkState::Absent : LinkState::Other;
    }
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) return LinkState::Other;
    if (!(attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return LinkState::Folder;
    if (directory_opens(path)) return LinkState::Reachable;
    return GetLastError() == ERROR_UNTRUSTED_MOUNT_POINT ? LinkState::Blocked : LinkState::Unreachable;
}
StorageProblem problem_for(StorageTarget target) {
    switch (target) {
        case StorageTarget::DriveMissing: return StorageProblem::DriveMissing;
        case StorageTarget::NotFound: return StorageProblem::FoldersMissing;
        default: return StorageProblem::DriveUnavailable;   // there, but can't be read right now
    }
}
// \\?\ form: a macOS runtime folder can hold paths longer than MAX_PATH.
std::wstring long_path(const fs::path& path) {
    std::error_code ec;
    std::wstring value = fs::absolute(path, ec).lexically_normal().make_preferred().wstring();
    if (ec) value = path.wstring();
    while (value.size() > 3 && value.back() == L'\\') value.pop_back();
    if (value.rfind(L"\\\\?\\", 0) == 0) return value;
    if (value.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + value.substr(2);
    return L"\\\\?\\" + value;
}
bool remove_entry(const std::wstring& path, DWORD attrs) {
    // A junction or symbolic link goes as a link; never look inside it.
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT)
        return (attrs & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(path.c_str()) != FALSE : DeleteFileW(path.c_str()) != FALSE;
    if (attrs & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(path.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) return DeleteFileW(path.c_str()) != FALSE;
    bool ok = true;
    WIN32_FIND_DATAW found{};
    HANDLE find = FindFirstFileExW((path + L"\\*").c_str(), FindExInfoBasic, &found, FindExSearchNameMatch, nullptr, 0);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = found.cFileName;
            if (name == L"." || name == L"..") continue;
            if (!remove_entry(path + L"\\" + name, found.dwFileAttributes)) ok = false;
        } while (FindNextFileW(find, &found));
        FindClose(find);
    }
    return RemoveDirectoryW(path.c_str()) != FALSE && ok;
}
// Rename a state file out of the way; it stays for anyone who wants to look at it.
bool set_aside(const fs::path& from, const fs::path& to) {
    if (GetFileAttributesW(from.c_str()) == INVALID_FILE_ATTRIBUTES) return true;
    return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
}
}

fs::path runtime_storage_path(const fs::path& root) {
    std::ifstream f(root / "runtime/config/storage-path.txt", std::ios::binary);
    std::string value; std::getline(f, value);
    return value.empty() ? root / "runtime/reims-ctl" : fs::u8path(value);
}

bool select_runtime_storage(const fs::path& root, const fs::path& destination, std::string& error,
                            std::optional<std::uintmax_t> available_bytes) {
    std::vector<fs::path> created_links;
    try {
        auto target = fs::absolute(destination).lexically_normal();
        if (!target.has_root_name() || target.native().rfind(L"\\\\", 0) == 0 || target == target.root_path()) {
            error = "Choose a folder on a local drive, rather than a drive root or network share."; return false;
        }
        const fs::path sources[] = {root / "runtime/reims-ctl/vms", root / "runtime/reims-ctl/installers", root / "cache/tmp"};
        for (const auto& source : sources) {
            const auto source_name = folded(source), target_name = folded(target);
            if (target_name == source_name || target_name.rfind(source_name + L"\\", 0) == 0) {
                error = "Choose a folder outside Orchard's current runtime and temporary folders."; return false;
            }
            if (!empty_plain_directory(source)) {
                error = "Choose the storage location before downloading or creating a runtime. Existing runtime files have been kept."; return false;
            }
        }
        fs::create_directories(target);
        if (!fs::is_empty(target)) { error = "Choose an empty folder for the new runtime."; return false; }
        const auto available = available_bytes ? *available_bytes : fs::space(target).available;
        if (available < 59700000000ull) { error = "The selected drive needs about 59.7 GB of free space."; return false; }
        const char* names[] = {"vms", "installers", "tmp"};
        for (size_t i = 0; i < 3; ++i) {
            fs::create_directories(target / names[i]);
            fs::create_directories(sources[i]);
            if (!junction(sources[i], target / names[i])) throw std::runtime_error("junction");
            created_links.push_back(sources[i]);
        }
        fs::create_directories(root / "runtime/config");
        std::ofstream out(root / "runtime/config/storage-path.txt", std::ios::binary);
        const auto utf8 = target.u8string();
        out.write(reinterpret_cast<const char*>(utf8.data()), static_cast<std::streamsize>(utf8.size()));
        out << '\n'; out.close();
        if (!out) throw std::runtime_error("config");
        return true;
    } catch (...) {
        // Remove only the junction itself; never traverse or remove its destination.
        for (const auto& link : created_links) RemoveDirectoryW(link.c_str());
        error = "Orchard could not use this folder. Choose a writable local folder on another drive. Existing runtime files have been kept.";
        return false;
    }
}

StorageTarget probe_storage_target(const fs::path& target) {
    const auto drive = target.root_name().wstring();
    if (drive.size() == 2 && drive[1] == L':' && GetDriveTypeW((drive + L"\\").c_str()) == DRIVE_NO_ROOT_DIR)
        return StorageTarget::DriveMissing;
    // A BitLocker-locked volume, an empty card reader or an offline share fails here, while a
    // readable drive whose folder was deleted gets past it.
    if (!drive.empty() && !directory_opens(drive + L"\\")) return StorageTarget::DriveUnavailable;
    if (directory_opens(target)) return StorageTarget::Found;
    if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES) return StorageTarget::Unreadable;
    const DWORD e = GetLastError();
    return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? StorageTarget::NotFound : StorageTarget::Unreadable;
}

const char* storage_problem_id(StorageProblem problem) {
    switch (problem) {
        case StorageProblem::DriveMissing: return "drive_missing";
        case StorageProblem::DriveUnavailable: return "drive_unavailable";
        case StorageProblem::FoldersMissing: return "folders_missing";
        case StorageProblem::LinksBlocked: return "links_blocked";
        default: return "";
    }
}

RuntimeStorageHealth check_runtime_storage(const fs::path& root,
                                           const std::function<StorageTarget(const fs::path&)>& probe) {
    RuntimeStorageHealth health;
    const auto classify = [&](const fs::path& target) {
        const auto problem = problem_for(probe ? probe(target) : probe_storage_target(target));
        // "Gone" only if nothing suggests the drive could come back.
        if (health.problem == StorageProblem::None || health.problem == StorageProblem::FoldersMissing) health.problem = problem;
    };
    try {
        health.location = runtime_storage_path(root);
        for (const char* link : kStorageLinks) {
            const auto path = root / link;
            const auto state = link_state(path);
            if (state == LinkState::Blocked) {
                // Says nothing about the drive, and explains anything else that fails here.
                health.unreachable.push_back(path);
                health.problem = StorageProblem::LinksBlocked;
                continue;
            }
            if (state != LinkState::Unreachable) continue;
            health.unreachable.push_back(path);
            fs::path target;
            classify(read_junction_target(path, target) ? target : health.location);
        }
        // A chosen folder that is gone, even with no links left, would still be used for free space.
        const bool chosen = folded(health.location) != folded(root / "runtime/reims-ctl");
        if (chosen && !directory_opens(health.location)) {
            health.unreachable.push_back(health.location);
            classify(health.location);
        }
    } catch (...) {
        health.unreachable.push_back(root / kStorageLinks[0]);
        if (health.problem == StorageProblem::None) health.problem = StorageProblem::DriveUnavailable;
    }
    health.ok = health.unreachable.empty();
    if (health.ok) { health.problem = StorageProblem::None; return health; }
    health.drive_missing = health.problem == StorageProblem::DriveMissing;
    health.retry_first = health.problem != StorageProblem::FoldersMissing;
    const auto where = utf8(health.location);
    switch (health.problem) {
        case StorageProblem::LinksBlocked:
            health.message = "Orchard can't open its storage location (" + where + ") in this session: the program "
                "that started Orchard, such as an installer, doesn't let it follow the links to that folder. Your "
                "macOS runtime is fine. Quit Orchard from its icon in the system tray, then open it again from the "
                "Start menu.";
            break;
        case StorageProblem::DriveMissing:
            health.message = "Orchard's storage location (" + where + ") is on a drive that isn't connected. Reconnect "
                "the drive, then select Check again. Reset storage to the default location only if that drive "
                "won't come back: macOS then has to be set up again, and nothing on that drive is deleted.";
            break;
        case StorageProblem::DriveUnavailable:
            health.message = "Orchard's storage location (" + where + ") is on a drive that can't be read right now. It "
                "may be locked by BitLocker, still starting up, offline or not accessible to your account. Unlock or "
                "reconnect it, then select Check again. Your macOS runtime is probably still there: reset storage to "
                "the default location only if that drive won't come back. Nothing on that drive is deleted.";
            break;
        default:
            health.message = "Orchard's storage location (" + where + ") can't be found: the drive is there, but its "
                "Orchard folders were moved or deleted. Reset storage to the default location to set macOS up again. "
                "Nothing else is deleted.";
    }
    return health;
}

bool reset_runtime_storage(const fs::path& root, std::string& error) {
    const auto health = check_runtime_storage(root);
    if (health.ok) {
        error = "Orchard's storage location is reachable, so it was left as it is."; return false;
    }
    if (health.problem == StorageProblem::LinksBlocked) {
        error = "Orchard's storage location is intact; this session just can't open it, so it was left as it is. "
                "Quit Orchard from the system tray and open it again."; return false;
    }
    bool linked_left = false, vms_reset = false;
    for (size_t i = 0; i < std::size(kStorageLinks); ++i) {
        const auto link = root / kStorageLinks[i];
        const auto state = link_state(link);
        if (state == LinkState::Reachable) linked_left = true;
        if (state != LinkState::Unreachable) continue;
        // RemoveDirectoryW deletes a junction itself, never anything it points to.
        std::error_code ec;
        const bool removed = RemoveDirectoryW(link.c_str()) != FALSE;
        if (removed) fs::create_directories(link, ec);
        if (!removed || ec) {
            error = "Orchard couldn't replace the link to the missing storage (" + utf8(link) + "). Close Orchard and try again.";
            return false;
        }
        if (i == 0) vms_reset = true;
    }
    const auto config = root / "runtime/config";
    // Keep where the runtime was, so it can be found again if that drive comes back.
    if (!linked_left && !set_aside(config / "storage-path.txt", config / "storage-path-before-reset.txt")) {
        error = "Orchard couldn't update runtime\\config\\storage-path.txt. Close Orchard and try again."; return false;
    }
    // The runtime that was set up lives on the missing storage: setup has to run again.
    if (vms_reset && !set_aside(config / "runtime-ready.json", config / "runtime-ready-before-reset.json")) {
        error = "Orchard couldn't update runtime\\config\\runtime-ready.json. Close Orchard and try again."; return false;
    }
    return true;
}

bool read_junction_target(const fs::path& link, fs::path& target) {
    HANDLE h = CreateFileW(link.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::vector<unsigned char> buffer(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    DWORD got = 0;
    const bool read = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, nullptr, 0, buffer.data(),
                                      static_cast<DWORD>(buffer.size()), &got, nullptr) != FALSE;
    CloseHandle(h);
    DWORD tag = 0;
    WORD offset = 0, length = 0;
    if (!read || got < 16) return false;
    std::memcpy(&tag, buffer.data(), 4);
    std::memcpy(&offset, buffer.data() + 8, 2);
    std::memcpy(&length, buffer.data() + 10, 2);
    if (tag != IO_REPARSE_TAG_MOUNT_POINT || 16ull + offset + length > got || length % 2) return false;
    std::wstring name(length / 2, L'\0');
    std::memcpy(name.data(), buffer.data() + 16 + offset, length);
    if (name.rfind(L"\\??\\", 0) == 0) name = name.rfind(L"\\??\\Volume{", 0) == 0 ? L"\\\\?\\" + name.substr(4) : name.substr(4);
    if (name.empty()) return false;
    target = name;
    return true;
}

bool remove_tree_no_follow(const fs::path& path) {
    const auto full = long_path(path);
    const DWORD attrs = GetFileAttributesW(full.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
    }
    return remove_entry(full, attrs);
}

bool remove_runtime_data(const fs::path& root, std::vector<fs::path>& kept, std::string& error) {
    try {
        const auto base = fs::absolute(root).lexically_normal();
        if (!base.has_root_name() || folded(base).size() <= 3) { error = "Refusing to delete data in a drive root."; return false; }
        bool ok = true;
        // Where select_runtime_storage put the runtime, if anywhere.
        std::optional<fs::path> chosen;
        {
            std::ifstream f(root / "runtime/config/storage-path.txt", std::ios::binary);
            std::string value; std::getline(f, value);
            while (!value.empty() && (value.back() == '\r' || value.back() == ' ')) value.pop_back();
            if (!value.empty()) chosen = fs::u8path(value);
        }
        for (size_t i = 0; i < std::size(kStorageLinks); ++i) {
            const auto link = root / kStorageLinks[i];
            const DWORD attrs = GetFileAttributesW(link.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            fs::path target;
            const bool known = read_junction_target(link, target);
            // Only the exact folder Orchard created; a link elsewhere is someone else's data.
            if (known && chosen && folded(target) == folded(*chosen / kStorageTargets[i])) {
                if (!remove_tree_no_follow(target)) { ok = false; kept.push_back(target); }
            } else if (known) {
                kept.push_back(target);
            }
            if (!remove_entry(link.wstring(), attrs)) ok = false;
        }
        // The chosen folder (normally <picked folder>\Orchard-Runtime) goes only if nothing else is in it.
        if (chosen && folded(*chosen).size() > 3 && directory_opens(*chosen) && !RemoveDirectoryW(chosen->c_str()))
            kept.push_back(*chosen);
        for (const char* folder : {"runtime", "cache", "logs", "fs"})
            if (!remove_tree_no_follow(root / folder)) ok = false;
        if (!ok) error = "Some Orchard files couldn't be deleted. Close every Orchard window and macOS, then delete what is left.";
        return ok;
    } catch (...) {
        error = "Orchard's data couldn't be removed."; return false;
    }
}

std::string strip_extended_path_prefix(const std::string& path) {
    if (path.rfind("\\\\?\\UNC\\", 0) == 0) return "\\\\" + path.substr(8);
    if (path.rfind("\\\\?\\", 0) == 0) return path.substr(4);
    return path;
}
}
