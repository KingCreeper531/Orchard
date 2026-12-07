#pragma once
// The macOS account Orchard signs in to over SSH. Setup creates "orchard". Macs set up before the
// rename have "wsm" until it is renamed at their next start (orchard-rename-account.sh), and keep
// "wsm" as a second name of the account, so a login as "wsm" keeps working afterwards.
// <vm dir>\guest-user.txt records which one this Mac has; without it, a Mac that already exists
// was made before the rename.
#include <filesystem>
#include <fstream>
#include <string>

#include "orchard/ssh_port.hpp"

namespace orchard::runtime {

inline constexpr char kGuestUser[] = "orchard";
inline constexpr char kLegacyGuestUser[] = "wsm";

inline std::string guest_user_file(const std::string& root, const std::string& vm = "wsm-default") {
    return root + "\\runtime\\reims-ctl\\vms\\" + vm + "\\guest-user.txt";
}

inline bool valid_guest_user(const std::string& name) {
    if (name.empty() || name.size() > 32) return false;
    for (char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    return true;
}

inline std::string runtime_guest_user(const std::string& root, const std::string& vm = "wsm-default") {
    std::ifstream in(guest_user_file(root, vm), std::ios::binary);
    std::string name;
    if (in && std::getline(in, name)) {
        while (!name.empty() && (name.back() == '\r' || name.back() == ' ' || name.back() == '\t')) name.pop_back();
        if (valid_guest_user(name)) return name;
    }
    std::error_code ec;
    return std::filesystem::exists(runtime_vm_toml_path(root, vm), ec) ? kLegacyGuestUser : kGuestUser;
}

inline bool save_runtime_guest_user(const std::string& root, const std::string& name,
                                    const std::string& vm = "wsm-default") {
    if (!valid_guest_user(name)) return false;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(guest_user_file(root, vm)).parent_path(), ec);
    std::ofstream out(guest_user_file(root, vm), std::ios::binary | std::ios::trunc);
    out << name << "\n";
    return static_cast<bool>(out);
}

// "<user>@127.0.0.1" for ssh and scp.
inline std::string guest_ssh_target(const std::string& root, const std::string& vm = "wsm-default") {
    return runtime_guest_user(root, vm) + "@127.0.0.1";
}

} // namespace orchard::runtime
