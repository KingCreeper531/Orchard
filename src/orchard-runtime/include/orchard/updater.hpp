#pragma once
// Updates for Orchard itself.
//
// Once a day (and when Settings asks) the newest release of the build's release source is read
// (ORCHARD_RELEASE_REPO in updater.cpp). This fork has none: it never checks, offers or installs
// anything, because an upstream release installs over it (same installer AppId).
// Installing an update:
//   - Orchard installed with winget: `winget upgrade --id mxhm11cr.WSM` (winget verifies the
//     installer against its manifest);
//   - otherwise the release's Orchard-Setup-<version>.exe is downloaded, its size and (when GitHub
//     publishes one) SHA-256 digest are checked, and it runs silently as an upgrade of this
//     installation (/VERYSILENT /UPGRADE=1).
// The digest only catches a damaged download: whoever can publish a release can publish its
// digest too. So the installer's Authenticode signature, when it has one, must also be valid,
// and a build with an update key (kUpdatePublicKey in updater.cpp, see packaging\sign-update.ps1
// and SECURITY.md) installs only releases carrying <installer>.sig made with that key. Without a
// key or publisher pin (upstream today) unsigned installers stay allowed.
// Either way the installer replaces Orchard's program files only; the macOS runtime, apps and
// settings stay. The runtime has to be stopped first (the installer refuses otherwise), and
// Orchard Manager is opened again afterwards.
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace orchard::runtime {

// -1, 0 or 1 like strcmp, for dotted versions such as "0.2.4" or "v0.10.1" (non-digits ignored).
// A pre-release ("0.2.7-dev", "0.3.0-beta") is older than the same version without one.
// Pre-releases of one version with the same label are ordered by their number ("0.3.2-beta1" <
// "0.3.2-beta3"), so a beta tester is offered the next beta; different labels ("dev", "rc1")
// stay equal.
int compare_versions(const std::string& a, const std::string& b);

// ---- update channels
//
// Stable (the default) reads GitHub's /releases/latest, which never names a pre-release. Beta
// (opted into in Settings, kept as runtime\config\update-beta) reads the newest releases and takes
// the highest version among them, pre-release or not, so a beta tester still gets 0.3.2 once it is
// newer than 0.3.2-beta3. Either way an update is only offered when it is newer than what is
// installed, so going back from beta to stable never installs an older version.

// One release's installer, as read from GitHub's release JSON.
struct ReleaseInfo {
    std::string version;            // the tag without a leading "v"
    std::string installer_url;      // its Orchard-Setup-*.exe, empty when it has none
    uint64_t installer_size = 0;
    std::string installer_sha256;   // lowercase hex, empty when GitHub has none
    std::string installer_sig_url;  // its "<installer>.sig" asset, empty when the release has none
    bool draft = false;
    std::string notes;              // the release notes (Markdown), at most 4000 characters
};
// The fields of one release object (the answer of /releases/latest, or one entry of /releases).
// `exact_installer`: the installer must be named Orchard-Setup-<version>.exe; otherwise the first
// Orchard-Setup-*.exe counts, as the stable channel has always done.
ReleaseInfo parse_release(const std::string& release_json, bool exact_installer = false);
// The beta channel's pick from a /releases answer: the highest version that is not a draft and has
// both Orchard-Setup-<version>.exe and its .sig. False when no release qualifies.
bool pick_beta_release(const std::string& releases_json, ReleaseInfo& out);
// Whether `release` is an update for a build at `current`: strictly newer and with an installer.
bool update_offered(const ReleaseInfo& release, const std::string& current);
// The "body" (release notes) of one release object, unescaped (UTF-8) and cut at `max` bytes.
std::string release_notes(const std::string& release_json, size_t max = 4000);

// ---- update signatures
//
// A release signature is ECDSA P-256 with SHA-256 (raw r||s, base64) over
// update_signed_message(): the installer's file name, which carries its version, and its
// SHA-256, so an older signed installer can't be passed off as a newer release. Keys are base64
// of the raw public point X||Y (64 bytes). Ed25519 would be nicer, but CNG doesn't have it
// everywhere Orchard runs.
std::string update_signed_message(const std::string& asset_name, const std::string& sha256_hex);
bool verify_update_signature(const std::string& asset_name, const std::string& sha256_hex,
                             const std::string& signature_b64, const std::string& public_key_b64, std::string& error);

enum class Authenticode { Unsigned, Trusted, Untrusted };
// WinVerifyTrust on a file, offline (no revocation or certificate download, so an update never
// hangs on a network check). `publisher`: the signer's name when Trusted.
Authenticode check_authenticode(const std::wstring& file, std::string& publisher, std::string& detail);

struct UpdateTrust {
    std::string public_key_b64;   // empty: no release signature required
    std::string publisher;        // empty: any valid Authenticode signature, or none
};
// Every check a downloaded installer must pass beyond its size and digest. `signature_b64` is
// the content of its .sig asset (empty when the release has none).
bool verify_installer(const std::wstring& file, const std::string& asset_name, const std::string& signature_b64,
                      const UpdateTrust& trust, std::string& error);
// What this build pins (both empty unless a fork sets them).
UpdateTrust update_trust();

// The GitHub "owner/name" releases come from; empty when this build has none (updates off).
std::string release_source();
bool release_source_valid(const std::string& repo);
inline constexpr const char* kUpdatesOffMessage =
    "This development build doesn't install updates. Install new versions of this fork yourself.";

struct UpdateState {
    bool enabled = false;        // the build has a release source
    std::string current;
    std::string latest;          // newest release version, without a leading "v"
    std::string installer_url;   // its Orchard-Setup-*.exe
    uint64_t installer_size = 0;
    std::string installer_sha256;  // lowercase hex, empty when GitHub has none
    std::string installer_sig_url; // its "<installer>.sig" asset, empty when the release has none
    std::string notes;           // the latest release's notes, for Settings > Updates > What's new
    bool available = false;
    bool checking = false;
    bool installing = false;
    bool automatic = false;      // install by itself when an update is found and macOS is stopped
    bool beta = false;           // beta channel: pre-releases count too (see "update channels")
    bool winget = false;        // this installation is managed by winget
    std::string error;
    int64_t checked_at = 0;      // seconds since 1970, 0 = never
};

class Updater {
public:
    explicit Updater(std::string orchard_root);
    ~Updater();

    UpdateState state() const;
    std::string state_json() const;
    void check_async();                       // no-op while a check runs
    void set_automatic(bool on);
    bool beta_channel() const;
    // Switches channel and forgets what the other channel found, so an update offered there is
    // never installed from here. Doesn't check by itself (the caller follows with check_async()).
    bool set_beta_channel(bool on, std::string& error);
    // Starts the update in a process of its own (it outlives orchardd, which the installer closes).
    // The runtime must already be stopped.
    bool install(std::string& error);
    // Called periodically by orchardd: checks once a day; with automatic updates on, installs when
    // `runtime_stopped`.
    void tick(bool runtime_stopped);

private:
    bool check_now();   // false when the channel changed meanwhile and the answer was dropped
    bool detect_winget() const;

    std::string root_;
    mutable std::mutex mu_;
    UpdateState st_;
    std::thread worker_;
    std::atomic<bool> busy_{false};
};

} // namespace orchard::runtime
