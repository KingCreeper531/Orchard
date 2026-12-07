#pragma once
// WSM's own version. packaging\build-release.ps1 -Version and packaging\WSM-Setup.iss use the
// same number; the updater compares it with the newest GitHub release.
namespace wsm {
// Orchard's version. Each release bumps it: the updater offers a GitHub release only when its
// tag is newer (compare_versions), and WSM 0.2.x installs see Orchard as an upgrade.
inline constexpr const char* kWsmVersion = "0.3.1-beta1";
}
