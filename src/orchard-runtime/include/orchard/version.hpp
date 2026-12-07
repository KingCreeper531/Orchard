#pragma once
// Orchard's own version. packaging\build-release.ps1 -Version and packaging\Orchard-Setup.iss use the
// same number; the updater compares it with the newest GitHub release.
namespace orchard {
// Orchard's version. Each release bumps it: the updater offers a GitHub release only when its
// tag is newer (compare_versions), and WSM 0.2.x installs see Orchard as an upgrade.
inline constexpr const char* kOrchardVersion = "0.3.2";
}
