#include "orchard/guest_channel.hpp"

namespace orchard::runtime {

bool ReporterLineSplitter::feed(const char* data, size_t n, std::vector<std::string>& lines) {
    size_t start = 0;
    for (size_t i = 0; i < n; ++i) {
        if (data[i] != '\n') continue;
        if (acc_.size() + (i - start) > max_line_) { acc_.clear(); return false; }
        acc_.append(data + start, i - start);
        if (!acc_.empty() && acc_.back() == '\r') acc_.pop_back();
        lines.push_back(std::move(acc_));
        acc_.clear();
        start = i + 1;
    }
    if (acc_.size() + (n - start) > max_line_) { acc_.clear(); return false; }
    acc_.append(data + start, n - start);
    return true;
}

bool reporter_builtin_tag(const std::string& tag) {
    return tag == "S" || tag == "W" || tag == "K" || tag == "C" || tag == "A";
}

bool GuestLineRouter::add(const std::string& tag, size_t max_payload, Handler handler) {
    if (tag.empty() || tag.size() > 8 || !handler || reporter_builtin_tag(tag) || routes_.count(tag)) return false;
    for (char c : tag)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    routes_[tag] = Route{max_payload, std::move(handler)};
    return true;
}

GuestLineRouter::Result GuestLineRouter::dispatch(const std::string& line) const {
    const size_t sp = line.find(' ');
    const std::string tag = line.substr(0, sp);
    const auto it = routes_.find(tag);
    if (it == routes_.end()) return Result::Unknown;
    const std::string payload = sp == std::string::npos ? std::string() : line.substr(sp + 1);
    if (payload.size() > it->second.max_payload) return Result::TooLong;
    try {
        it->second.handler(payload);
    } catch (...) {
    }
    return Result::Handled;
}

std::string compose_reporter_script(const std::string& base, const std::vector<std::string>& extensions) {
    static const std::string marker = "/*ORCHARD_EXTENSIONS*/";
    const size_t at = base.find(marker);
    if (at == std::string::npos) return base;
    std::string ext;
    for (const auto& e : extensions) ext += "try {\n" + e + "\n} catch (e) {}\n";
    return base.substr(0, at) + ext + base.substr(at + marker.size());
}

} // namespace orchard::runtime
