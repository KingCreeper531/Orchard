#pragma once
// What kind of drive a Windows volume sits on, for the setup wizard's speed advice. macOS's
// install (and later every app launch) is thousands of small reads and writes: on a USB stick or
// a hard disk the 92 % step took 80 minutes instead of about 25 on NVMe (D: test, 2026-12-05).
#include <windows.h>
#include <winioctl.h>

#include <cstdint>
#include <string>

namespace orchard::runtime {

// "nvme", "ssd", "hdd", "usb" or "" (unknown). drive: "C:" (or a path starting with it).
inline std::string drive_kind(const std::string& drive) {
    if (drive.size() < 2 || drive[1] != ':') return {};
    const std::string device = std::string("\\\\.\\") + drive.substr(0, 2);
    // No access rights needed for storage property queries (works without admin).
    HANDLE h = CreateFileA(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::string kind;
    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId = StorageDeviceProperty;
    q.QueryType = PropertyStandardQuery;
    alignas(8) unsigned char buf[1024] = {};
    DWORD got = 0;
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), buf, sizeof(buf), &got, nullptr) &&
        got >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
        const auto* d = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(buf);
        if (d->BusType == BusTypeUsb || d->BusType == BusTypeSd || d->BusType == BusTypeMmc) kind = "usb";
        else if (d->BusType == BusTypeNvme) kind = "nvme";
    }
    if (kind.empty()) {
        q.PropertyId = StorageDeviceSeekPenaltyProperty;
        DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), &seek, sizeof(seek), &got, nullptr) &&
            got >= sizeof(seek))
            kind = seek.IncursSeekPenalty ? "hdd" : "ssd";
    }
    CloseHandle(h);
    return kind;
}

inline bool drive_kind_is_fast(const std::string& kind) { return kind == "nvme" || kind == "ssd"; }

// The fastest other fixed drive with at least `needed` bytes free ("" if none): NVMe before
// SATA SSD, then the most free space.
inline std::string faster_drive_with_space(const std::string& current, uint64_t needed, std::string* kind_out = nullptr,
                                           uint64_t* free_out = nullptr) {
    std::string best, best_kind;
    uint64_t best_free = 0;
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        const std::string drive = std::string(1, static_cast<char>('A' + i)) + ":";
        if (current.size() >= 2 && (current[0] & ~0x20) == drive[0]) continue;
        if (GetDriveTypeA((drive + "\\").c_str()) != DRIVE_FIXED) continue;
        ULARGE_INTEGER free_bytes{};
        if (!GetDiskFreeSpaceExA((drive + "\\").c_str(), &free_bytes, nullptr, nullptr) || free_bytes.QuadPart < needed) continue;
        const std::string kind = drive_kind(drive);
        if (!drive_kind_is_fast(kind)) continue;
        const bool better = best.empty() || (kind == "nvme" && best_kind != "nvme") ||
                            (kind == best_kind && free_bytes.QuadPart > best_free);
        if (better) { best = drive; best_kind = kind; best_free = free_bytes.QuadPart; }
    }
    if (kind_out) *kind_out = best_kind;
    if (free_out) *free_out = best_free;
    return best;
}

}  // namespace orchard::runtime
