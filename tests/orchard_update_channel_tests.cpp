// Update channels: which GitHub release the stable and beta channels offer, read from fixture JSON
// shaped like GitHub's API (no network), and the beta setting kept on disk.
#include "orchard/updater.hpp"

#include <windows.h>

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace orchard::runtime;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "Update channel test failed at " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

static const std::string kDl = "https://github.com/KingCreeper531/Orchard/releases/download/";

// One asset as GitHub writes it, nested uploader (with its own "url") and all.
static std::string asset(const std::string& tag, const std::string& name, unsigned long long size, const std::string& sha = "") {
    return "{\n  \"url\": \"https://api.github.com/repos/KingCreeper531/Orchard/releases/assets/1\",\n"
           "  \"id\": 1,\n  \"name\": \"" + name + "\",\n  \"label\": \"\",\n"
           "  \"uploader\": {\n    \"login\": \"KingCreeper531\",\n    \"url\": \"https://api.github.com/users/KingCreeper531\",\n"
           "    \"html_url\": \"https://github.com/KingCreeper531\"\n  },\n"
           "  \"content_type\": \"application/octet-stream\",\n  \"state\": \"uploaded\",\n"
           "  \"size\": " + std::to_string(size) + ",\n" +
           (sha.empty() ? std::string() : "  \"digest\": \"sha256:" + sha + "\",\n") +
           "  \"download_count\": 3,\n"
           "  \"browser_download_url\": \"" + kDl + tag + "/" + name + "\"\n}";
}

// The installer and its .sig, as every signed Orchard release carries them.
static std::vector<std::string> signed_assets(const std::string& version, unsigned long long size, const std::string& sha) {
    const std::string tag = "v" + version, exe = "Orchard-Setup-" + version + ".exe";
    return {asset(tag, exe, size, sha), asset(tag, exe + ".sig", 88)};
}

static std::string release(const std::string& tag, bool draft, bool prerelease, const std::vector<std::string>& assets,
                           const std::string& body = "Fixes.") {
    std::string a;
    for (const auto& x : assets) a += (a.empty() ? "" : ",\n") + x;
    return "{\n\"url\": \"https://api.github.com/repos/KingCreeper531/Orchard/releases/9\",\n"
           "\"author\": {\"login\": \"KingCreeper531\", \"url\": \"https://api.github.com/users/KingCreeper531\"},\n"
           "\"tag_name\": \"" + tag + "\",\n\"name\": \"Orchard " + tag + "\",\n"
           "\"draft\": " + (draft ? "true" : "false") + ",\n\"prerelease\": " + (prerelease ? "true" : "false") + ",\n"
           "\"assets\": [\n" + a + "\n],\n"
           "\"tarball_url\": \"https://api.github.com/repos/KingCreeper531/Orchard/tarball/" + tag + "\",\n"
           "\"body\": \"" + body + "\"\n}";
}

static std::string list(const std::vector<std::string>& releases) {
    std::string s = "[\n";
    for (size_t i = 0; i < releases.size(); ++i) s += (i ? ",\n" : "") + releases[i];
    return s + "\n]\n";
}

static const std::string kShaA(64, 'a'), kShaB(64, 'b'), kShaC(64, 'c'), kShaD(64, 'd');

int main() {
    // ---- release notes (Settings > Updates > What's new)
    {
        const std::string rel = release("v0.3.3", false, false, signed_assets("0.3.3", 1000, kShaA),
                                        "## Orchard 0.3.3\\r\\n\\n- Faster \\\"Mac\\\" apps\\n- caf\\u00e9 \\ud83c\\udf4e \\\\ done");
        CHECK(release_notes(rel) == "## Orchard 0.3.3\n\n- Faster \"Mac\" apps\n- caf\xC3\xA9 \xF0\x9F\x8D\x8E \\ done");
        CHECK(parse_release(rel).notes == release_notes(rel));
        CHECK(release_notes(rel, 10) == "## Orchard");
        CHECK(release_notes("{\"tag_name\": \"v1\", \"body\": null}").empty());
        CHECK(release_notes("{\"tag_name\": \"v1\"}").empty());
        ReleaseInfo picked;
        CHECK(pick_beta_release(list({release("v0.3.3-beta1", false, true, signed_assets("0.3.3-beta1", 9, kShaB), "Beta {notes}")}), picked));
        CHECK(picked.notes == "Beta {notes}");
    }
    // ---- version order the channels rely on
    CHECK(compare_versions("0.3.2-beta1", "0.3.2") == -1 && compare_versions("0.3.2", "0.3.2-beta3") == 1);
    CHECK(compare_versions("0.3.2-beta1", "0.3.2-beta3") == -1 && compare_versions("v0.3.2-beta10", "0.3.2-beta9") == 1);
    CHECK(compare_versions("0.3.2-beta", "0.3.2-beta1") == -1 && compare_versions("0.3.2-Beta.2", "0.3.2-beta-2") == 0);
    CHECK(compare_versions("0.3.2-beta3", "0.3.2-beta3") == 0 && compare_versions("0.3.2-beta3+abc", "0.3.2-beta3") == 0);
    CHECK(compare_versions("0.2.7-dev", "0.2.7-rc1") == 0);   // different labels: no order, as before
    CHECK(compare_versions("0.3.3-beta1", "0.3.2") == 1 && compare_versions("0.3.1", "0.3.2-beta1") == -1);

    // ---- stable: /releases/latest, read exactly as before
    {
        const std::string latest = release("v0.3.1", false, false,
            {asset("v0.3.1", "Orchard-0.3.1-win64.zip", 500, kShaD), asset("v0.3.1", "Orchard-Setup-0.3.1.exe", 123456789, kShaA),
             asset("v0.3.1", "Orchard-Setup-0.3.1.exe.sig", 88)});
        const ReleaseInfo r = parse_release(latest);
        CHECK(r.version == "0.3.1" && !r.draft);
        CHECK(r.installer_url == kDl + "v0.3.1/Orchard-Setup-0.3.1.exe");
        CHECK(r.installer_size == 123456789 && r.installer_sha256 == kShaA);
        CHECK(r.installer_sig_url == kDl + "v0.3.1/Orchard-Setup-0.3.1.exe.sig");
        CHECK(update_offered(r, "0.3.0") && !update_offered(r, "0.3.1") && !update_offered(r, "0.3.2-beta1"));
        CHECK(update_offered(r, "0.3.1-beta2"));   // a beta tester back on stable gets the release of its version

        // Stable takes the first Orchard-Setup-*.exe whatever its name, and a release without a
        // .sig or digest still parses (install() then refuses it under a pinned key).
        const ReleaseInfo loose = parse_release(release("v0.3.5", false, false, {asset("v0.3.5", "Orchard-Setup-0.3.5-x64.exe", 42)}));
        CHECK(loose.installer_url == kDl + "v0.3.5/Orchard-Setup-0.3.5-x64.exe" && loose.installer_size == 42);
        CHECK(loose.installer_sha256.empty() && loose.installer_sig_url.empty());
        CHECK(parse_release(release("v0.3.5", false, false, {asset("v0.3.5", "Orchard-Setup-0.3.5-x64.exe", 42)}), true).installer_url.empty());

        // Assets outside github.com are never taken.
        std::string elsewhere = release("v0.3.6", false, false, signed_assets("0.3.6", 1, kShaA));
        for (size_t p; (p = elsewhere.find("https://github.com/KingCreeper531")) != std::string::npos;)
            elsewhere.replace(p, 19, "https://example.com/");
        CHECK(parse_release(elsewhere).installer_url.empty());
        CHECK(!update_offered(parse_release(elsewhere), "0.3.1"));
    }

    // ---- beta: the highest signed release among /releases, pre-release or not
    {
        // A pre-release newer than the latest stable release wins. Release notes may hold braces,
        // quotes and even the key names; they must not confuse the split into releases.
        const std::string tricky = "Fixed {\\\"draft\\\": true} and }}} in \\\"tag_name\\\": \\\"v9.9.9\\\" notes\\\\";
        const std::string releases = list({
            release("v0.3.2-beta1", false, true, signed_assets("0.3.2-beta1", 2000, kShaB), tricky),
            release("v0.3.1", false, false, signed_assets("0.3.1", 1000, kShaA)),
            release("v0.3.0", false, false, signed_assets("0.3.0", 900, kShaC)),
        });
        ReleaseInfo r;
        CHECK(pick_beta_release(releases, r));
        CHECK(r.version == "0.3.2-beta1" && !r.draft);
        CHECK(r.installer_url == kDl + "v0.3.2-beta1/Orchard-Setup-0.3.2-beta1.exe");
        CHECK(r.installer_sig_url == r.installer_url + ".sig");
        CHECK(r.installer_size == 2000 && r.installer_sha256 == kShaB);
        CHECK(update_offered(r, "0.3.1") && !update_offered(r, "0.3.2-beta1") && !update_offered(r, "0.3.2"));
    }
    {
        // The full release wins once it is newer than its betas, whatever order GitHub lists them in.
        const std::string releases = list({
            release("v0.3.2-beta3", false, true, signed_assets("0.3.2-beta3", 3, kShaC)),
            release("v0.3.2", false, false, signed_assets("0.3.2", 4, kShaD)),
            release("v0.3.2-beta2", false, true, signed_assets("0.3.2-beta2", 2, kShaB)),
        });
        ReleaseInfo r;
        CHECK(pick_beta_release(releases, r));
        CHECK(r.version == "0.3.2" && r.installer_sha256 == kShaD && r.installer_size == 4);
        CHECK(update_offered(r, "0.3.2-beta3"));
    }
    {
        // Betas of one version are ordered by number, so beta1 is offered beta3, not beta2.
        const std::string releases = list({
            release("v0.3.2-beta2", false, true, signed_assets("0.3.2-beta2", 2, kShaB)),
            release("v0.3.2-beta3", false, true, signed_assets("0.3.2-beta3", 3, kShaC)),
            release("v0.3.2-beta1", false, true, signed_assets("0.3.2-beta1", 1, kShaA)),
        });
        ReleaseInfo r;
        CHECK(pick_beta_release(releases, r) && r.version == "0.3.2-beta3" && update_offered(r, "0.3.2-beta1"));
    }
    {
        // Drafts are skipped, even complete and newer ones.
        const std::string releases = list({
            release("v0.4.0", true, false, signed_assets("0.4.0", 9, kShaD)),
            release("v0.3.2-beta1", false, true, signed_assets("0.3.2-beta1", 1, kShaA)),
        });
        ReleaseInfo r;
        CHECK(pick_beta_release(releases, r) && r.version == "0.3.2-beta1");
        CHECK(parse_release(release("v0.4.0", true, false, {})).draft);
    }
    {
        // A release missing its .sig, or whose installer isn't named after its tag, is skipped.
        const std::string releases = list({
            release("v0.3.3-beta1", false, true, {asset("v0.3.3-beta1", "Orchard-Setup-0.3.3-beta1.exe", 5, kShaD)}),
            release("v0.3.3-beta2", false, true, signed_assets("0.3.2", 6, kShaC)),   // 0.3.2's installer under a newer tag
            release("v0.3.2", false, false, signed_assets("0.3.2", 4, kShaB)),
        });
        ReleaseInfo r;
        CHECK(pick_beta_release(releases, r) && r.version == "0.3.2" && r.installer_sha256 == kShaB);
    }
    {
        // Nothing qualifies: no pick, nothing offered.
        ReleaseInfo r;
        CHECK(!pick_beta_release("[]", r) && !pick_beta_release("", r) && !pick_beta_release("{\"message\": \"Not Found\"}", r));
        CHECK(!pick_beta_release(list({release("v0.3.3-beta1", false, true, {})}), r));
        CHECK(!update_offered(r, "0.3.1"));
    }

    // ---- going back from beta to stable never offers an older version
    {
        ReleaseInfo stable = parse_release(release("v0.3.1", false, false, signed_assets("0.3.1", 1, kShaA)));
        CHECK(!update_offered(stable, "0.3.2-beta3"));
        stable = parse_release(release("v0.3.2", false, false, signed_assets("0.3.2", 1, kShaA)));
        CHECK(update_offered(stable, "0.3.2-beta3") && !update_offered(stable, "0.3.2"));
    }

    // ---- the setting: runtime\config\update-beta, read back by a new Updater (no checks here:
    // they would go to the network)
    {
        const auto root = fs::temp_directory_path() / ("orchard-update-channel-test-" + std::to_string(GetCurrentProcessId()));
        std::error_code ec;
        fs::remove_all(root, ec);
        const fs::path marker = root / "runtime" / "config" / "update-beta";
        {
            Updater u(root.string());
            CHECK(!u.beta_channel() && !u.state().beta);
            CHECK(u.state_json().find("\"beta\":false") != std::string::npos);
            std::string err;
            CHECK(u.set_beta_channel(true, err) && err.empty());
            CHECK(fs::exists(marker) && u.beta_channel() && u.state().beta);
            CHECK(u.state_json().find("\"beta\":true") != std::string::npos);
            CHECK(!u.state().available && u.state().checked_at == 0);   // forgets the other channel, checks again soon
        }
        {
            Updater u(root.string());
            CHECK(u.beta_channel());
            std::string err;
            CHECK(u.set_beta_channel(false, err) && err.empty());
            CHECK(!fs::exists(marker) && !u.beta_channel());
            CHECK(u.set_beta_channel(false, err));   // already stable: fine
            CHECK(!u.install(err) && err == "Orchard is up to date.");
        }
        {
            Updater u(root.string());
            CHECK(!u.beta_channel());
        }
        fs::remove_all(root, ec);
    }

    if (failures) { std::cerr << failures << " update channel check(s) failed\n"; return 1; }
    std::cout << "update channel tests passed\n";
    return 0;
}
