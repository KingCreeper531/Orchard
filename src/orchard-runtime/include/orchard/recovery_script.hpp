#pragma once
#include "orchard/guest_app_path.hpp"
#include <algorithm>
#include <cstdint>
#include <string>

namespace orchard::runtime {
inline uint32_t recovery_script_cksum(const std::string& text) {
    uint32_t crc = 0;
    auto byte = [&](uint8_t value) {
        crc ^= static_cast<uint32_t>(value) << 24;
        for (int i = 0; i < 8; ++i) crc = (crc << 1) ^ ((crc & 0x80000000u) ? 0x04c11db7u : 0);
    };
    for (unsigned char c : text) byte(c);
    for (size_t n = text.size(); n; n >>= 8) byte(static_cast<uint8_t>(n));
    return ~crc;
}

// Uses only Bash 3.2 builtins: Recovery may omit both base64 and cksum executables.
// Keep physical input lines short and verify POSIX CRC/length before execution.
inline std::string recovery_script_transfer(const std::string& script, const std::string& path) {
    const auto destination = guest_shell_quote(path);
    std::string command =
        "orchard_crc(){\n"
        "local LC_ALL=C c b i n=0 v=0 l;\n"
        "while IFS= read -r -n 1 c; do\n"
        "if [ -z \"$c\" ]; then b=10; else printf -v b '%d' \"'$c\"; fi;\n"
        "v=$((v^(b<<24)));\n"
        "for ((i=0;i<8;i++)); do v=$((((v<<1)^((v&2147483648)?79764919:0))&4294967295)); done;\n"
        "n=$((n+1)); done;\n"
        "l=$n; while [ \"$l\" -gt 0 ]; do\n"
        "v=$((v^((l&255)<<24)));\n"
        "for ((i=0;i<8;i++)); do v=$((((v<<1)^((v&2147483648)?79764919:0))&4294967295)); done;\n"
        "l=$((l>>8)); done; printf '%u %u' \"$((~v&4294967295))\" \"$n\";\n"
        "};\n{\n";
    // Open the destination once instead of typing its path for every chunk.
    // Bound the escaped line length as well as the original payload length.
    for (size_t i = 0; i < script.size();) {
        size_t count = std::min<size_t>(320, script.size() - i);
        auto quoted = guest_shell_quote(script.substr(i, count));
        while (quoted.size() > 384) quoted = guest_shell_quote(script.substr(i, --count));
        command += "printf %s " + quoted + " &&\n";
        i += count;
    }
    command += ":\n} > " + destination + " &&\n";
    command += "set -- $(orchard_crc < " + destination + ") &&\n";
    command += "[ \"$1:$2\" = \"" + std::to_string(recovery_script_cksum(script)) + ":" + std::to_string(script.size()) + "\" ] || "
               "{ echo 'Recovery script transfer verification failed; no installer commands were executed.' >&2; false; }";
    return command;
}
}
