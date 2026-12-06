#pragma once
// WSM's own version. packaging\build-release.ps1 -Version and packaging\WSM-Setup.iss use the
// same number; the updater compares it with the newest GitHub release.
namespace wsm {
// "-dev": this fork's development builds. Older than the release 0.2.7 (compare_versions), so
// the updater offers that release once it exists; newer than 0.2.6, so it isn't "updated" back.
inline constexpr const char* kWsmVersion = "0.2.7-dev";
}
