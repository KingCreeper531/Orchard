#include "orchard/app_compat.hpp"

#include <cstdint>
#include <fstream>
#include <vector>

namespace orchard::runtime {

namespace {

constexpr uint32_t kCpuX86_64 = 0x01000007u;
constexpr uint32_t kCpuArm64  = 0x0100000Cu;

uint32_t le32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }
uint32_t be32(const unsigned char* p) { return (uint32_t(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }

BinaryArch combine(bool x64, bool arm) {
    if (x64 && arm) return BinaryArch::Universal;
    if (x64) return BinaryArch::X86_64;
    if (arm) return BinaryArch::Arm64;
    return BinaryArch::Unknown;
}

// ---- XML plist ----

std::string xml_unescape(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') { o += s[i]; continue; }
        static const struct { const char* ent; char c; } k[] = {
            {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
        bool hit = false;
        for (const auto& e : k) {
            const size_t n = std::char_traits<char>::length(e.ent);
            if (s.compare(i, n, e.ent) == 0) { o += e.c; i += n - 1; hit = true; break; }
        }
        if (!hit) o += '&';
    }
    return o;
}

std::string xml_plist_string(const std::string& xml, const std::string& key) {
    const std::string needle = "<key>" + key + "</key>";
    auto pos = xml.find(needle);
    if (pos == std::string::npos) return {};
    pos += needle.size();
    while (pos < xml.size() && (xml[pos] == ' ' || xml[pos] == '\t' || xml[pos] == '\r' || xml[pos] == '\n')) ++pos;
    // The value must follow the key: a <true/> or <array> there is not this key's string.
    if (xml.compare(pos, 8, "<string>") != 0) return {};
    const auto close = xml.find("</string>", pos + 8);
    if (close == std::string::npos) return {};
    return xml_unescape(xml.substr(pos + 8, close - (pos + 8)));
}

// ---- binary plist (bplist00): Xcode writes Info.plist this way by default ----

void append_utf8(std::string& o, uint32_t cp) {
    if (cp < 0x80) o += static_cast<char>(cp);
    else if (cp < 0x800) { o += static_cast<char>(0xC0 | (cp >> 6)); o += static_cast<char>(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        o += static_cast<char>(0xE0 | (cp >> 12)); o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        o += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        o += static_cast<char>(0xF0 | (cp >> 18)); o += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); o += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

struct Bplist {
    const std::string& d;
    size_t off_size = 0, ref_size = 0;
    uint64_t count = 0, top = 0, table = 0;

    explicit Bplist(const std::string& data) : d(data) {}

    bool uint_at(uint64_t pos, size_t n, uint64_t& v) const {
        if (n == 0 || n > 8 || pos > d.size() || d.size() - pos < n) return false;
        v = 0;
        for (size_t i = 0; i < n; ++i) v = (v << 8) | static_cast<unsigned char>(d[static_cast<size_t>(pos) + i]);
        return true;
    }
    bool open() {
        if (d.size() < 8 + 32 || d.compare(0, 8, "bplist00") != 0) return false;
        const size_t t = d.size() - 32;   // trailer: 6 unused, offset size, ref size, 3 x uint64
        off_size = static_cast<unsigned char>(d[t + 6]);
        ref_size = static_cast<unsigned char>(d[t + 7]);
        if (!uint_at(t + 8, 8, count) || !uint_at(t + 16, 8, top) || !uint_at(t + 24, 8, table)) return false;
        if (off_size == 0 || off_size > 8 || ref_size == 0 || ref_size > 8) return false;
        if (count == 0 || count > d.size() || top >= count || table >= t) return false;
        return (t - table) / off_size >= count;
    }
    bool object(uint64_t ref, size_t& pos) const {
        uint64_t off = 0;
        if (ref >= count || !uint_at(table + ref * off_size, off_size, off)) return false;
        if (off < 8 || off >= d.size() - 32) return false;
        pos = static_cast<size_t>(off);
        return true;
    }
    // Length of the object at pos (low nibble, or a following int object when it is 0xF);
    // pos moves to the object's data.
    bool length(size_t& pos, uint64_t& n) const {
        const unsigned char m = static_cast<unsigned char>(d[pos]);
        ++pos;
        if ((m & 0x0F) != 0x0F) { n = m & 0x0F; return true; }
        if (pos >= d.size()) return false;
        const unsigned char im = static_cast<unsigned char>(d[pos]);
        if ((im & 0xF0) != 0x10 || (im & 0x0F) > 3) return false;
        const size_t bytes = size_t(1) << (im & 0x0F);
        if (!uint_at(pos + 1, bytes, n)) return false;
        pos += 1 + bytes;
        return true;
    }
    bool string(uint64_t ref, std::string& out) const {
        size_t pos = 0;
        uint64_t n = 0;
        if (!object(ref, pos)) return false;
        const unsigned char kind = static_cast<unsigned char>(d[pos]) & 0xF0;
        if (kind != 0x50 && kind != 0x60) return false;
        if (!length(pos, n)) return false;
        const uint64_t bytes = kind == 0x60 ? n * 2 : n;
        if (n > d.size() || pos > d.size() || d.size() - pos < bytes) return false;
        out.clear();
        if (kind == 0x50) { out.assign(d, pos, static_cast<size_t>(n)); return true; }
        for (uint64_t i = 0; i < n; ++i) {   // UTF-16BE
            uint32_t u = (static_cast<unsigned char>(d[pos + 2 * i]) << 8) | static_cast<unsigned char>(d[pos + 2 * i + 1]);
            if (u >= 0xD800 && u < 0xDC00 && i + 1 < n) {
                const uint32_t lo = (static_cast<unsigned char>(d[pos + 2 * i + 2]) << 8) | static_cast<unsigned char>(d[pos + 2 * i + 3]);
                if (lo >= 0xDC00 && lo < 0xE000) { u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00); ++i; }
            }
            append_utf8(out, u);
        }
        return true;
    }
    std::string top_string(const std::string& key) const {
        size_t pos = 0;
        uint64_t n = 0;
        if (!object(top, pos) || (static_cast<unsigned char>(d[pos]) & 0xF0) != 0xD0) return {};
        if (!length(pos, n) || n > count) return {};
        if (pos > d.size() || (d.size() - pos) / ref_size < 2 * n) return {};
        for (uint64_t i = 0; i < n; ++i) {
            uint64_t kref = 0, vref = 0;
            std::string k, v;
            if (!uint_at(pos + i * ref_size, ref_size, kref) || !string(kref, k) || k != key) continue;
            if (uint_at(pos + (n + i) * ref_size, ref_size, vref) && string(vref, v)) return v;
            return {};
        }
        return {};
    }
};

bool parse_version(const std::string& s, std::vector<long>& out) {
    out.clear();
    size_t i = 0, end = s.size();
    while (i < end && (s[i] == ' ' || s[i] == '\t')) ++i;
    while (end > i && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) --end;
    if (i == end) return false;
    long cur = 0;
    bool digit = false;
    for (; i < end; ++i) {
        const char c = s[i];
        if (c >= '0' && c <= '9') {
            if (cur > 100000) return false;
            cur = cur * 10 + (c - '0');
            digit = true;
        } else if (c == '.' && digit) {
            out.push_back(cur); cur = 0; digit = false;
        } else {
            return false;
        }
    }
    if (!digit) return false;
    out.push_back(cur);
    return true;
}

} // namespace

BinaryArch macho_arch_from_bytes(const unsigned char* p, size_t n) {
    if (!p || n < 8) return BinaryArch::Unknown;
    if (le32(p) == 0xFEEDFACFu) {           // MH_MAGIC_64, little-endian on x86-64 and arm64
        const uint32_t cpu = le32(p + 4);
        if (cpu == kCpuX86_64) return BinaryArch::X86_64;
        if (cpu == kCpuArm64) return BinaryArch::Arm64;
        return BinaryArch::Unknown;
    }
    const uint32_t magic = be32(p);         // fat headers are big-endian on disk
    if (magic != 0xCAFEBABEu && magic != 0xCAFEBABFu) return BinaryArch::Unknown;
    const size_t entry = magic == 0xCAFEBABFu ? 32 : 20;
    const uint32_t nfat = be32(p + 4);
    // A Java class file starts with 0xCAFEBABE too; its "count" is a class version (>= 45).
    if (nfat == 0 || nfat > 16) return BinaryArch::Unknown;
    bool x64 = false, arm = false;
    for (uint32_t i = 0; i < nfat; ++i) {
        const size_t off = 8 + i * entry;
        if (off + 4 > n) break;
        const uint32_t cpu = be32(p + off);
        if (cpu == kCpuX86_64) x64 = true;
        if (cpu == kCpuArm64) arm = true;
    }
    return combine(x64, arm);
}

BinaryArch macho_arch_of_file(const std::filesystem::path& file) {
    std::ifstream f(file, std::ios::binary);
    if (!f) return BinaryArch::Unknown;
    unsigned char buf[8 + 16 * 32] = {};
    f.read(reinterpret_cast<char*>(buf), sizeof(buf));
    return macho_arch_from_bytes(buf, static_cast<size_t>(f.gcount()));
}

BinaryArch arch_from_names(const std::string& names) {
    bool x64 = false, arm = false;
    std::string tok;
    auto flush = [&] {
        if (tok == "x86_64" || tok == "x86_64h") x64 = true;
        else if (tok == "arm64" || tok == "arm64e") arm = true;
        tok.clear();
    };
    for (char c : names) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',' || c == ':' || c == '[' || c == ']') flush();
        else tok += c;
    }
    flush();
    return combine(x64, arm);
}

std::string plist_string(const std::string& plist, const std::string& key) {
    if (plist.compare(0, 8, "bplist00") == 0) {
        Bplist b(plist);
        return b.open() ? b.top_string(key) : std::string();
    }
    return xml_plist_string(plist, key);
}

bool macos_older_than(const std::string& have, const std::string& need) {
    std::vector<long> h, n;
    if (!parse_version(have, h) || !parse_version(need, n)) return false;
    for (size_t i = 0; i < h.size(); ++i) {
        const long want = i < n.size() ? n[i] : 0;
        if (h[i] < want) return true;
        if (h[i] > want) return false;
    }
    return false;
}

AppVerdict app_verdict(BinaryArch arch, const std::string& min_macos, const std::string& runtime_macos) {
    if (arch == BinaryArch::Arm64) return AppVerdict::NeedsAppleSilicon;
    if (!min_macos.empty() && macos_older_than(runtime_macos, min_macos)) return AppVerdict::NeedsNewerMacos;
    return AppVerdict::Ok;
}

const char* verdict_code(AppVerdict v) {
    switch (v) {
        case AppVerdict::NeedsAppleSilicon: return "arm64";
        case AppVerdict::NeedsNewerMacos:   return "needs-macos";
        default:                            return "";
    }
}

std::string verdict_message(AppVerdict v, const std::string& app_name, const std::string& min_macos,
                            const std::string& runtime_macos) {
    const std::string who = app_name.empty() ? "This app" : app_name;
    switch (v) {
        case AppVerdict::NeedsAppleSilicon:
            return who + " needs a Mac with Apple silicon and can't run in Orchard's Intel macOS.";
        case AppVerdict::NeedsNewerMacos:
            return who + " needs macOS " + min_macos + " or later and can't run in Orchard's macOS " + runtime_macos + ".";
        default:
            return {};
    }
}

} // namespace orchard::runtime
