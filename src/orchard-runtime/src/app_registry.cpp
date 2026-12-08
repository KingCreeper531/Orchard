#include "orchard/paths.hpp"
#include "orchard/app_registry.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace orchard::runtime {

namespace {

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

// Info.plist string values, XML or binary (app_compat.cpp)
std::string extract_plist_string(const std::string& plist, const std::string& key) {
    return plist_string(plist, key);
}

} // namespace

BinaryArch inspect_macho_architecture(const std::string& file_path) {
    return macho_arch_of_file(std::filesystem::path(file_path));
}

std::string arch_to_string(BinaryArch a) {
    switch (a) {
        case BinaryArch::X86_64:    return "x86_64";
        case BinaryArch::Arm64:     return "arm64";
        case BinaryArch::Universal: return "universal (x86_64+arm64)";
        default:                    return "unknown";
    }
}

namespace {

bool inspect_macos_app_unchecked(const std::string& path, AppBundleInfo& out, std::string& err) {
    namespace fs = std::filesystem;
    if (!fs::exists(path)) {
        err = "Path does not exist: " + path;
        return false;
    }

    out = AppBundleInfo{};
    out.bundle_path = fs::weakly_canonical(path).string();

    if (fs::is_directory(path)) {
        fs::path plist = fs::path(path) / "Contents" / "Info.plist";
        if (!fs::exists(plist)) {
            err = "Not a valid .app bundle (missing Contents/Info.plist)";
            return false;
        }
        std::ifstream pf(plist, std::ios::binary);
        std::ostringstream ss;
        ss << pf.rdbuf();
        std::string xml = ss.str();

        out.id = extract_plist_string(xml, "CFBundleIdentifier");
        out.name = extract_plist_string(xml, "CFBundleDisplayName");
        if (out.name.empty()) out.name = extract_plist_string(xml, "CFBundleName");
        if (out.name.empty()) out.name = fs::path(path).stem().string();
        if (out.id.empty()) out.id = "local.wsm." + out.name;   // kept from before the rename: saved apps have it

        out.version = extract_plist_string(xml, "CFBundleShortVersionString");
        out.min_macos = extract_plist_string(xml, "LSMinimumSystemVersion");

        // Only the executable the bundle names decides its architecture. A script launcher or
        // an unreadable file stays Unknown: Contents/MacOS may also hold helpers, and an
        // arm64-only helper must not get a runnable app refused (#62).
        std::string exec_name = extract_plist_string(xml, "CFBundleExecutable");
        if (!exec_name.empty() && exec_name.find_first_of("\\/:") == std::string::npos) {
            fs::path exec_p = fs::path(path) / "Contents" / "MacOS" / exec_name;
            out.executable_path = exec_p.string();
            out.arch = inspect_macho_architecture(out.executable_path);
        }

        // No executable named: show the first Mach-O in Contents/MacOS as the path, without
        // taking its architecture for the app's.
        if (out.executable_path.empty()) {
            std::error_code ec;
            fs::directory_iterator it(fs::path(path) / "Contents" / "MacOS", ec), end;
            for (; !ec && it != end; it.increment(ec)) {
                std::error_code fec;
                if (!it->is_regular_file(fec) || macho_arch_of_file(it->path()) == BinaryArch::Unknown) continue;
                try { out.executable_path = it->path().string(); } catch (...) { continue; }  // non-ANSI name
                break;
            }
        }

        std::string icon_name = extract_plist_string(xml, "CFBundleIconFile");
        if (!icon_name.empty()) {
            if (icon_name.find('.') == std::string::npos) icon_name += ".icns";
            fs::path icon_p = fs::path(path) / "Contents" / "Resources" / icon_name;
            if (fs::exists(icon_p)) out.icon_path = icon_p.string();
        }
        if (out.icon_path.empty()) {
            std::error_code ec;
            fs::directory_iterator it(fs::path(path) / "Contents" / "Resources", ec), end;
            for (; !ec && it != end; it.increment(ec)) {
                std::error_code fec;
                if (!it->is_regular_file(fec) || it->path().extension() != ".icns") continue;
                try { out.icon_path = it->path().string(); } catch (...) { continue; }  // non-ANSI name
                break;
            }
        }
    } else {
        out.name = fs::path(path).filename().string();
        out.id = "local.macho." + out.name;
        out.executable_path = out.bundle_path;
        out.arch = inspect_macho_architecture(out.executable_path);
        if (out.arch == BinaryArch::Unknown) {
            err = "File is not a recognized Mach-O executable or .app bundle.";
            return false;
        }
    }

    out.requires_arm64_translation = (out.arch == BinaryArch::Arm64);
    return true;
}

} // namespace

bool inspect_macos_app(const std::string& path, AppBundleInfo& out, std::string& err) {
    // std::filesystem throws for unreadable entries and names outside the ANSI code page; the
    // callers (orchardd's HTTP thread among them) expect an error, not an exception.
    try {
        return inspect_macos_app_unchecked(path, out, err);
    } catch (const std::exception& e) {
        err = std::string("The app couldn't be read: ") + e.what();
        return false;
    }
}

AppRegistry::AppRegistry(std::string storage_file) : storage_file_(std::move(storage_file)) {}

bool AppRegistry::load() {
    apps_.clear();
    std::ifstream f(storage_file_);
    if (!f) return true;
    // Simple line-oriented reload for our structured JSON entries
    std::string line;
    AppBundleInfo cur{};
    bool in_obj = false;
    auto extract_val = [](const std::string& l) -> std::string {
        auto colon = l.find(':');
        if (colon == std::string::npos) return {};
        auto q1 = l.find('"', colon + 1);
        if (q1 == std::string::npos) return {};
        std::string value;
        for (size_t i = q1 + 1; i < l.size(); ++i) {
            char c = l[i];
            if (c == '"') return value;
            if (c == '\\' && i + 1 < l.size()) {
                c = l[++i];
                if (c == 'n') c = '\n';
                else if (c == 'r') c = '\r';
                else if (c == 't') c = '\t';
            }
            value += c;
        }
        return {};
    };
    while (std::getline(f, line)) {
        const auto start = line.find_first_not_of(" \t\r\n");
        if (start != std::string::npos && line[start] == '{') { cur = AppBundleInfo{}; in_obj = true; }
        else if (start != std::string::npos && line[start] == '}' && in_obj) {
            if (!cur.id.empty()) apps_.push_back(cur);
            in_obj = false;
        } else if (in_obj) {
            if (line.find("\"id\"") != std::string::npos) cur.id = extract_val(line);
            else if (line.find("\"name\"") != std::string::npos) cur.name = extract_val(line);
            else if (line.find("\"version\"") != std::string::npos) cur.version = extract_val(line);
            else if (line.find("\"min_macos\"") != std::string::npos) cur.min_macos = extract_val(line);
            else if (line.find("\"bundle_path\"") != std::string::npos) cur.bundle_path = extract_val(line);
            else if (line.find("\"executable_path\"") != std::string::npos) cur.executable_path = extract_val(line);
            else if (line.find("\"arch\"") != std::string::npos) {
                std::string a = extract_val(line);
                if (a == "x86_64") cur.arch = BinaryArch::X86_64;
                else if (a == "arm64") cur.arch = BinaryArch::Arm64;
                else if (a.find("universal") != std::string::npos) cur.arch = BinaryArch::Universal;
                cur.requires_arm64_translation = (cur.arch == BinaryArch::Arm64);
            }
        }
    }
    return true;
}

bool AppRegistry::save() const {
    std::filesystem::create_directories(std::filesystem::path(storage_file_).parent_path());
    std::ofstream f(storage_file_, std::ios::trunc);
    if (!f) return false;
    f << to_json();
    return true;
}

bool AppRegistry::register_app(const std::string& raw_path, AppBundleInfo& out, std::string& err) {
    namespace fs = std::filesystem;
    // Trim whitespace and optional surrounding quotes from pasted Windows Explorer paths
    std::string path = raw_path;
    while (!path.empty() && (path.front() == ' ' || path.front() == '"' || path.front() == '\r' || path.front() == '\n')) path.erase(path.begin());
    while (!path.empty() && (path.back() == ' ' || path.back() == '"' || path.back() == '\r' || path.back() == '\n')) path.pop_back();

    if (!fs::exists(path)) {
        err = "File or directory does not exist: " + path;
        return false;
    }

    std::string target_path = path;

    auto run_7z = [](const std::string& archive, const fs::path& out_dir) -> int {
        std::error_code ec;
        fs::create_directories(out_dir, ec);
        // Use CreateProcessA directly (never std::system / cmd.exe quote mangling!)
        std::string cmd = "\"C:\\Program Files\\7-Zip\\7z.exe\" x -y -o\"" + out_dir.string() + "\" \"" + archive + "\"";
        STARTUPINFOA si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessA("C:\\Program Files\\7-Zip\\7z.exe", cmd.data(),
                            nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            return 99;
        }
        WaitForSingleObject(pi.hProcess, 120000);
        DWORD exit_code = 0;
        GetExitCodeProcess(pi.hProcess, &exit_code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return static_cast<int>(exit_code);
    };

    // Finds a genuine top-level .app bundle (valid Info.plist + MacOS executable, ignoring nested Frameworks/*.app helpers and __MACOSX)
    auto find_best_app_bundle = [](const fs::path& root, std::string& found_path) -> bool {
        std::error_code ec;
        size_t best_depth = 9999;
        bool found = false;
        for (const auto& entry : fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec)) {
            if (!entry.is_directory(ec)) continue;
            if (entry.path().extension() != ".app") continue;
            std::string s = entry.path().string();
            if (s.find("__MACOSX") != std::string::npos) continue;
            if (s.find("\\Contents\\Frameworks\\") != std::string::npos) continue;
            if (s.find("\\Contents\\Library\\") != std::string::npos) continue;
            if (!fs::exists(entry.path() / "Contents" / "Info.plist", ec)) continue;
            if (!fs::exists(entry.path() / "Contents" / "MacOS", ec)) continue;

            // Prefer shallowest genuine .app bundle
            size_t depth = std::distance(entry.path().begin(), entry.path().end());
            if (depth < best_depth) {
                best_depth = depth;
                found_path = s;
                found = true;
            }
        }
        return found;
    };

    // Content-based + extension-based detection of extractable containers
    auto is_nested_container = [](const fs::path& p) -> bool {
        std::string name = p.filename().string();
        std::string ext = p.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name == "Payload" || name == "Payload~") return true;
        if (ext == ".apfs" || ext == ".hfs" || ext == ".hfsx" || ext == ".dmg" ||
            ext == ".pkg" || ext == ".mpkg" || ext == ".xar" || ext == ".cpio" ||
            ext == ".zip" || ext == ".tar" || ext == ".gz" || ext == ".tgz" ||
            ext == ".xz" || ext == ".bz2" || ext == ".img" || ext == ".iso") {
            return true;
        }
        // Sniff magic bytes for extensionless containers (e.g. XAR, GZIP, ZIP, APFS/HFS)
        std::ifstream f(p, std::ios::binary);
        if (!f) return false;
        uint8_t mag[8] = {};
        f.read(reinterpret_cast<char*>(mag), sizeof(mag));
        if (f.gcount() >= 4) {
            if (std::memcmp(mag, "xar!", 4) == 0) return true;
            if (mag[0] == 0x1F && mag[1] == 0x8B) return true; // gzip
            if (mag[0] == 'P' && mag[1] == 'K' && mag[2] == 0x03 && mag[3] == 0x04) return true; // zip
            if (std::memcmp(mag, "070701", 6) == 0 || std::memcmp(mag, "070707", 6) == 0) return true; // cpio
        }
        return false;
    };

    if (fs::is_regular_file(path)) {
        // Also stage original package into W:\Applications (F:\Orchard\fs\Applications) for native guest-side installation
        std::error_code copy_ec;
        fs::create_directories(orchard::core::resolve_orchard_root() + "\\fs\\Applications", copy_ec);
        fs::copy_file(path, fs::path(orchard::core::resolve_orchard_root() + "\\fs\\Applications") / fs::path(path).filename(),
                      fs::copy_options::overwrite_existing, copy_ec);

        if (is_nested_container(path)) {
            std::string stem = fs::path(path).stem().string();
            fs::path extract_dir = fs::path(orchard::core::resolve_orchard_root() + "\\runtime\\apps\\extracted") / stem;
            std::error_code ec;
            fs::remove_all(extract_dir, ec);

            // Stage 0: outer container (.dmg, .pkg, .zip, .tar.gz, etc.)
            // Note: 7-Zip returns code 2 if macOS symlinks inside APFS/HFS cannot be created without Developer Mode,
            // even though all regular files and Info.plist/Mach-O binaries extracted cleanly.
            int rc = run_7z(path, extract_dir);
            if (rc == 99) {
                err = "7-Zip executable not found at C:\\Program Files\\7-Zip\\7z.exe";
                return false;
            }
            if (rc >= 2 && fs::is_empty(extract_dir, ec)) {
                err = "Failed to extract archive with 7-Zip (code " + std::to_string(rc) + ")";
                return false;
            }

            bool found_app = find_best_app_bundle(extract_dir, target_path);

            // Multi-stage recursive unpacking (handles UDIF DMG -> 4.apfs / HFS+ -> .app,
            // DMG -> .pkg -> Payload -> gzip -> cpio -> .app, and .tar.gz -> .tar -> .app)
            std::vector<fs::path> processed;
            for (int depth = 0; depth < 4 && !found_app; ++depth) {
                std::vector<fs::path> next_containers;
                for (const auto& entry : fs::recursive_directory_iterator(extract_dir, fs::directory_options::skip_permission_denied, ec)) {
                    if (!entry.is_regular_file(ec)) continue;
                    if (std::find(processed.begin(), processed.end(), entry.path()) != processed.end()) continue;
                    if (is_nested_container(entry.path())) {
                        next_containers.push_back(entry.path());
                    }
                }
                if (next_containers.empty()) break;

                for (size_t i = 0; i < next_containers.size() && !found_app; ++i) {
                    processed.push_back(next_containers[i]);
                    fs::path stage_dir = extract_dir / ("_stage_" + std::to_string(depth) + "_" + std::to_string(i));
                    run_7z(next_containers[i].string(), stage_dir);
                    if (find_best_app_bundle(stage_dir, target_path)) {
                        found_app = true;
                        break;
                    }
                }
            }

            if (!found_app) {
                err = "No valid macOS .app bundle found inside extracted package (staged original in W:\\Applications for native macOS installation).";
                return false;
            }
        }
    }

    if (!inspect_macos_app(target_path, out, err)) return false;
    apps_.erase(std::remove_if(apps_.begin(), apps_.end(),
                               [&](const AppBundleInfo& a) { return a.id == out.id; }),
                apps_.end());
    apps_.push_back(out);
    return save();
}

bool AppRegistry::remove_app(const std::string& id) {
    auto prev = apps_.size();
    apps_.erase(std::remove_if(apps_.begin(), apps_.end(),
                               [&](const AppBundleInfo& a) { return a.id == id; }),
                apps_.end());
    if (apps_.size() == prev) return false;
    return save();
}

std::vector<AppBundleInfo> AppRegistry::list() const { return apps_; }

bool AppRegistry::find(const std::string& id, AppBundleInfo& out) const {
    for (const auto& a : apps_) {
        if (a.id == id) { out = a; return true; }
    }
    return false;
}

std::string AppRegistry::to_json() const {
    std::ostringstream oss;
    oss << "[\n";
    for (size_t i = 0; i < apps_.size(); ++i) {
        const auto& a = apps_[i];
        oss << "  {\n"
            << "    \"id\": \"" << json_escape(a.id) << "\",\n"
            << "    \"name\": \"" << json_escape(a.name) << "\",\n"
            << "    \"version\": \"" << json_escape(a.version) << "\",\n"
            << "    \"min_macos\": \"" << json_escape(a.min_macos) << "\",\n"
            << "    \"bundle_path\": \"" << json_escape(a.bundle_path) << "\",\n"
            << "    \"executable_path\": \"" << json_escape(a.executable_path) << "\",\n"
            << "    \"arch\": \"" << arch_to_string(a.arch) << "\",\n"
            << "    \"requires_arm64_translation\": " << (a.requires_arm64_translation ? "true" : "false") << ",\n";
        // Can't run in the runtime (#62). Derived on every write; load() doesn't read it back.
        const AppVerdict v = app_verdict(a.arch, a.min_macos);
        oss << "    \"unsupported\": \"" << verdict_code(v) << "\",\n"
            << "    \"unsupported_message\": \"" << json_escape(verdict_message(v, a.name, a.min_macos)) << "\"\n"
            << "  }" << (i + 1 < apps_.size() ? "," : "") << "\n";
    }
    oss << "]\n";
    return oss.str();
}

} // namespace orchard::runtime

namespace orchard::runtime {

void AppRegistry::upsert(const AppBundleInfo& info) {
    for (auto& a : apps_) {
        if (a.id == info.id) { a = info; return; }
    }
    apps_.push_back(info);
}

} // namespace orchard::runtime
