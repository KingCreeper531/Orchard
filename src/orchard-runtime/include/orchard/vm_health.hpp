#pragma once
#include <cctype>
#include <string>
namespace orchard::runtime {
inline std::string qmp_status_name(const std::string& json) {
    auto pos = json.find("\"status\"");
    if (pos == std::string::npos || (pos = json.find(':', pos + 8)) == std::string::npos) return {};
    do { ++pos; } while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])));
    if (pos >= json.size() || json[pos] != '"') return {};
    const auto end = json.find('"', ++pos);
    return end == std::string::npos ? std::string{} : json.substr(pos, end - pos);
}
inline bool unexpected_setup_stop(const std::string& state) {
    return state == "paused" || state == "internal-error" || state == "io-error" || state == "guest-panicked";
}
}
