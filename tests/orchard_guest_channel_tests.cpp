#include "orchard/guest_channel.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace orchard::runtime;

#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; return __LINE__; } } while (0)

int main() {
    // Lines across reads, CRLF, and a line that never ends.
    {
        ReporterLineSplitter s(16);
        std::vector<std::string> lines;
        CHECK(s.feed("K\nW 1|2", 7, lines) && lines == std::vector<std::string>{"K"});
        lines.clear();
        CHECK(s.feed("|3\r\nS 8 9\n", 10, lines) && lines.size() == 2 && lines[0] == "W 1|2|3" && lines[1] == "S 8 9");
        lines.clear();
        CHECK(s.feed("0123456789", 10, lines) && lines.empty());
        CHECK(!s.feed("0123456789", 10, lines));                       // 20 bytes without a newline
        lines.clear();
        CHECK(s.feed("K\n", 2, lines) && lines == std::vector<std::string>{"K"});   // starts clean again
        lines.clear();
        const std::string exact(16, 'x');
        CHECK(s.feed((exact + "\n").data(), 17, lines) && lines.size() == 1);
        lines.clear();
        CHECK(!s.feed((exact + "y\n").data(), 18, lines));            // one byte over, in one read
    }
    // Routing.
    {
        GuestLineRouter r;
        std::vector<std::string> got;
        CHECK(r.empty());
        CHECK(r.add("N", 10, [&](const std::string& p) { got.push_back("N:" + p); }));
        CHECK(r.add("Img2", 100, [&](const std::string& p) { got.push_back("I:" + p); }));
        CHECK(!r.add("N", 10, [](const std::string&) {}));             // taken
        for (const char* bad : {"", "W", "C", "S", "K", "A", "TOOLONGTAG", "a b", "x-y", "\xc3\xa9"})
            CHECK(!r.add(bad, 10, [](const std::string&) {}));
        CHECK(!r.add("Z", 10, nullptr));
        CHECK(r.dispatch("N hello") == GuestLineRouter::Result::Handled);
        CHECK(r.dispatch("N") == GuestLineRouter::Result::Handled);
        CHECK(r.dispatch("N 01234567890") == GuestLineRouter::Result::TooLong);
        CHECK(r.dispatch("Img2 a b c") == GuestLineRouter::Result::Handled);
        CHECK(r.dispatch("NN x") == GuestLineRouter::Result::Unknown && r.dispatch("") == GuestLineRouter::Result::Unknown);
        CHECK((got == std::vector<std::string>{"N:hello", "N:", "I:a b c"}));
        CHECK(r.add("T", 10, [](const std::string&) { throw std::runtime_error("bad payload"); }));
        CHECK(r.dispatch("T x") == GuestLineRouter::Result::Handled);  // contained
    }
    // Extensions go where the reporter marks them, each in its own try.
    {
        const std::string base = "var orchardTick = [];\n/*ORCHARD_EXTENSIONS*/\nloop();";
        const std::string s = compose_reporter_script(base, {"orchardTick.push(a);", "orchardTick.push(b);"});
        CHECK(s.find("/*ORCHARD_EXTENSIONS*/") == std::string::npos);
        CHECK(s.find("try {\norchardTick.push(a);\n} catch (e) {}\ntry {\norchardTick.push(b);") != std::string::npos);
        CHECK(s.find("var orchardTick = [];\n") == 0 && s.size() > base.size() && s.rfind("loop();") == s.size() - 7);
        CHECK(compose_reporter_script(base, {}) == "var orchardTick = [];\n\nloop();");
        CHECK(compose_reporter_script("no marker", {"x"}) == "no marker");
    }
    std::cout << "PASS: reporter lines capped, tags routed, extensions placed\n";
    return 0;
}
