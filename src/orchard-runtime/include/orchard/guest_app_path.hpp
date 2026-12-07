#pragma once
#include <string>

namespace orchard::runtime {

// App Store apps are already installed in one of these locations. Treat the path as UTF-8;
// do not interpret it as a Windows filesystem path.
inline bool is_guest_app_path(const std::string& path) {
    if (path.rfind("/Applications/", 0) != 0 && path.rfind("/System/Applications/", 0) != 0 &&
        path != "/System/Library/CoreServices/Finder.app") return false;
    if (path.size() < 5 || path.compare(path.size() - 4, 4, ".app") != 0) return false;
    for (unsigned char c : path) if (c < 32 || c == 127) return false;
    size_t begin = 1;
    while (begin < path.size()) {
        size_t end = path.find('/', begin);
        if (end == std::string::npos) end = path.size();
        const auto part = path.substr(begin, end - begin);
        if (part.empty() || part == "." || part == "..") return false;
        begin = end + 1;
    }
    return true;
}

inline std::string guest_app_name(const std::string& path) {
    const auto slash = path.rfind('/');
    std::string name = path.substr(slash == std::string::npos ? 0 : slash + 1);
    if (name.size() >= 4 && name.compare(name.size() - 4, 4, ".app") == 0) name.resize(name.size() - 4);
    return name;
}

inline std::string guest_shell_quote(const std::string& text) {
    std::string result = "'";
    for (char c : text) result += c == '\'' ? "'\\''" : std::string(1, c);
    return result + "'";
}

inline std::string guest_command_base64(const std::string& input) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string result;
    unsigned int val = 0; int bits = -6;
    for (unsigned char c : input) {
        val = (val << 8) | c; bits += 8;
        while (bits >= 0) { result += alphabet[(val >> bits) & 63]; bits -= 6; }
    }
    if (bits > -6) result += alphabet[((val << 8) >> (bits + 8)) & 63];
    while (result.size() % 4) result += '=';
    return result;
}

} // namespace orchard::runtime
