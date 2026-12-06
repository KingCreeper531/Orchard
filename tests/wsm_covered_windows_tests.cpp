// Covered windows (covered_windows.hpp): what macOS's "I"/"Icap" lines may carry, decoding,
// and filling covered parts of a crop from a window's image. With --print-jxa it prints the
// reporter extension instead (wsm_covered_windows_jxa_test.js runs it under node).
#include "wsm/covered_windows.hpp"
#include "wsm/guest_channel.hpp"

#include <windows.h>
#include <wincodec.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace wsm::runtime;
using namespace wsm::runtime::covered;

#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; return __LINE__; } } while (0)

namespace {

std::string b64(const std::string& in) {
    const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out; int val = 0, bits = -6;
    for (unsigned char c : in) {
        val = (val << 8) + c; bits += 8;
        while (bits >= 0) { out.push_back(a[(val >> bits) & 0x3F]); bits -= 6; }
    }
    if (bits > -6) out.push_back(a[((val << 8) >> (bits + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}

// A JPEG made by WIC's own encoder: left half red, right half blue (BGRA in).
std::string make_jpeg(int w, int h) {
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 4];
            if (x < w / 2) { p[0] = 0; p[1] = 0; p[2] = 255; } else { p[0] = 255; p[1] = 0; p[2] = 0; }
            p[3] = 255;
        }
    std::string out;
    IWICImagingFactory* f = nullptr;
    IStream* stream = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* fr = nullptr;
    IPropertyBag2* props = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
        SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) &&
        SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &enc)) &&
        SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(enc->CreateNewFrame(&fr, &props)) && SUCCEEDED(fr->Initialize(props)) &&
        SUCCEEDED(fr->SetSize(w, h))) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
        fr->SetPixelFormat(&fmt);
        std::vector<uint8_t> src;
        const bool bgr = IsEqualGUID(fmt, GUID_WICPixelFormat24bppBGR) != 0;
        if (bgr) {
            for (size_t i = 0; i < px.size(); i += 4) { src.push_back(px[i]); src.push_back(px[i + 1]); src.push_back(px[i + 2]); }
        }
        if (bgr && SUCCEEDED(fr->WritePixels(h, w * 3, static_cast<UINT>(src.size()), src.data())) &&
            SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit())) {
            HGLOBAL g = nullptr;
            if (SUCCEEDED(GetHGlobalFromStream(stream, &g))) {
                STATSTG stat{};
                stream->Stat(&stat, STATFLAG_NONAME);
                const char* p = static_cast<const char*>(GlobalLock(g));
                if (p) { out.assign(p, static_cast<size_t>(stat.cbSize.QuadPart)); GlobalUnlock(g); }
            }
        }
    }
    if (props) props->Release();
    if (fr) fr->Release();
    if (enc) enc->Release();
    if (stream) stream->Release();
    if (f) f->Release();
    return out;
}

bool close_to(const uint8_t* p, int b, int g, int r) {
    return std::abs(p[0] - b) < 40 && std::abs(p[1] - g) < 40 && std::abs(p[2] - r) < 40 && p[3] == 255;
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--print-jxa") == 0) {
        std::cout << reporter_jxa();
        return 0;
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    // Strict base64.
    {
        std::string o;
        CHECK(b64_decode_strict("aGVsbG8=", o) && o == "hello");
        CHECK(b64_decode_strict("aGk=", o) && o == "hi");
        CHECK(b64_decode_strict("aA==", o) && o == "h");
        CHECK(b64_decode_strict("aGVs", o) && o == "hel");
        for (const char* bad : {"", "a", "aGVsbG8", "aGV sbG8=", "aG=k", "a===", "====", "aGk-", "aB==", "aGl=", "aGVsbG8=\n"})
            CHECK(!b64_decode_strict(bad, o) && o.empty());
    }

    // "I" payloads.
    const std::string jpeg = make_jpeg(40, 30);
    CHECK(jpeg.size() > 100 && static_cast<unsigned char>(jpeg[0]) == 0xFF && static_cast<unsigned char>(jpeg[1]) == 0xD8);
    const std::string data = b64(jpeg);
    {
        ImageLine l;
        std::string why;
        CHECK(parse_image_payload("77 40 30 " + data, 1920, 1080, l, &why) && l.wid == 77 && l.w == 40 && l.h == 30 && l.jpeg == jpeg);
        CHECK(parse_image_payload("4294967295 40 30 " + data, 1920, 1080, l));
        const char* bad_heads[] = {"0 40 30 ", "4294967296 40 30 ", "-1 40 30 ", "+7 40 30 ", "x 40 30 ", " 40 30 ",
                                   "7 0 30 ", "7 40 0 ", "7 1921 30 ", "7 40 1081 ", "7 -40 30 ", "7 40 30.5 ",
                                   "7 40  30 ", "7 99999999999 30 "};
        for (const char* h : bad_heads) CHECK(!parse_image_payload(h + data, 1920, 1080, l, &why));
        CHECK(!parse_image_payload("7 40 30", 1920, 1080, l, &why));
        CHECK(!parse_image_payload("7 40 30 ", 1920, 1080, l, &why));
        CHECK(!parse_image_payload("7 40 30 " + data + "!", 1920, 1080, l, &why));
        CHECK(!parse_image_payload("7 40 30 " + b64("GIF89a not a jpeg"), 1920, 1080, l, &why) && why == "not a JPEG");
        // The guest's screen size is no cap of its own: kMaxDim and kMaxPixels hold whatever it says.
        CHECK(!parse_image_payload("7 9000 30 " + data, 65535, 65535, l, &why));
        CHECK(!parse_image_payload("7 8192 8192 " + data, 65535, 65535, l, &why) && why == "too many pixels");
        CHECK(parse_image_payload("7 4096 4096 " + data, 65535, 65535, l, &why));   // header OK; decoding checks the size
        CHECK(!parse_image_payload("7 40 30 " + data, 0, 0, l, &why));               // no screen yet
        // Over the base64 limit.
        const std::string huge(kMaxImageB64 + 4, 'A');
        CHECK(!parse_image_payload("7 40 30 " + huge, 1920, 1080, l, &why));
        static_assert(kMaxImagePayload > kMaxImageB64 && kMaxImagePayload < kMaxReporterLine);
    }

    // Decoding: the size must be the one on the line; only JPEG.
    {
        std::vector<uint8_t> px;
        std::string why;
        CHECK(decode_jpeg_bgra(jpeg, 40, 30, px, &why) && px.size() == 40u * 30 * 4);
        CHECK(close_to(&px[(5 * 40 + 3) * 4], 0, 0, 255) && close_to(&px[(5 * 40 + 36) * 4], 255, 0, 0));
        CHECK(!decode_jpeg_bgra(jpeg, 41, 30, px, &why) && why == "size differs from the line");
        CHECK(!decode_jpeg_bgra(jpeg, 4096, 4096, px, &why));
        CHECK(!decode_jpeg_bgra(jpeg, 9000, 1, px, &why) && why == "bad size");
        std::string broken = jpeg.substr(0, 20);
        CHECK(!decode_jpeg_bgra(broken, 40, 30, px, &why));
        std::string garbage = "\xFF\xD8\xFF" + std::string(500, '\x37');
        CHECK(!decode_jpeg_bgra(garbage, 40, 30, px, &why));
        // A PNG is refused even though WIC could read one.
        CHECK(!decode_jpeg_bgra(std::string("\x89PNG\r\n\x1a\n", 8) + std::string(64, '\0'), 40, 30, px, &why));
    }

    // Fit to the window's current size (points); 1x or 2x.
    CHECK(image_fits(400, 300, 400, 300) && image_fits(401, 298, 400, 300) && image_fits(800, 600, 400, 300));
    CHECK(!image_fits(420, 300, 400, 300) && !image_fits(400, 300, 380, 300) && !image_fits(0, 0, 0, 0) && !image_fits(600, 450, 400, 300));

    // Compositing: a 10x10 point window at 2 framebuffer pixels per point, hanging 2 points
    // off the left of the screen: crop 16 px wide, starting 4 px into the window.
    {
        std::vector<uint8_t> img(10 * 10 * 4);
        for (int y = 0; y < 10; ++y)
            for (int x = 0; x < 10; ++x) { uint8_t* p = &img[(y * 10 + x) * 4]; p[0] = static_cast<uint8_t>(x); p[1] = static_cast<uint8_t>(y); p[2] = 9; p[3] = 0; }
        std::vector<uint8_t> crop(16 * 20 * 4, 200);
        composite_rect(crop.data(), 16, 20, 4, 0, 20, 20, img.data(), 10, 10, Rect{0, 0, 2, 2});
        const uint8_t* p = &crop[0];
        CHECK(p[0] == 2 && p[1] == 0 && p[2] == 9 && p[3] == 255);           // crop x 0 = window px 4 = point 2
        p = &crop[(1 * 16 + 1) * 4];
        CHECK(p[0] == 2 && p[1] == 0);                                        // px 5 -> point 2, row 1 -> point 0
        p = &crop[(0 * 16 + 2) * 4];
        CHECK(p[0] == 200 && p[3] == 200);                                    // outside the rect: untouched
        // A rect reaching past the crop is clipped; bottom-right maps to the last point.
        composite_rect(crop.data(), 16, 20, 4, 0, 20, 20, img.data(), 10, 10, Rect{10, 10, 100, 100});
        p = &crop[(19 * 16 + 15) * 4];
        CHECK(p[0] == 9 && p[1] == 9);
        p = &crop[(10 * 16 + 10) * 4];
        CHECK(p[0] == 7 && p[1] == 5);
        composite_rect(crop.data(), 16, 20, 4, 0, 20, 20, img.data(), 10, 10, Rect{-5, -5, 0, 0});   // empty: nothing
        composite_rect(nullptr, 16, 20, 4, 0, 20, 20, img.data(), 10, 10, Rect{0, 0, 1, 1});        // no crash
        // Window hanging off the top, 1:1.
        std::vector<uint8_t> c2(10 * 6 * 4, 1);
        composite_rect(c2.data(), 10, 6, 0, 4, 10, 10, img.data(), 10, 10, Rect{0, 0, 10, 6});
        CHECK(c2[0] == 0 && c2[1] == 4 && c2[(5 * 10 + 9) * 4] == 9 && c2[(5 * 10 + 9) * 4 + 1] == 9);
    }

    // The store: lines in, fresh flags, fill, drops, limits.
    {
        ImageStore s;
        std::string log;
        CHECK(s.on_image_line("5 40 30 " + data, 1920, 1080, 1000, log) == ImageStore::Status::Stored);
        CHECK(log.find("first image") != std::string::npos);
        CHECK(s.on_image_line("5 40 30 " + data, 1920, 1080, 1010, log) == ImageStore::Status::Stored && log.empty());
        CHECK(s.take_fresh(5) && !s.take_fresh(5) && !s.take_fresh(6));
        struct R { int x0, y0, x1, y1; };
        std::vector<R> rects{{0, 0, 4, 4}, {36, 26, 40, 30}};
        std::vector<uint8_t> crop(40 * 30 * 4, 0);
        CHECK(s.fill(5, 40, 30, crop.data(), 40, 30, 0, 0, 40, 30, rects));
        CHECK(close_to(&crop[0], 0, 0, 255) && close_to(&crop[(29 * 40 + 39) * 4], 255, 0, 0));
        CHECK(crop[(10 * 40 + 10) * 4 + 3] == 0);                         // not in a rect
        CHECK(!s.fill(5, 60, 30, crop.data(), 40, 30, 0, 0, 40, 30, rects)); // window resized since
        CHECK(!s.fill(6, 40, 30, crop.data(), 40, 30, 0, 0, 40, 30, rects)); // no image
        s.uncovered(5);
        CHECK(s.size() == 0 && !s.fill(5, 40, 30, crop.data(), 40, 30, 0, 0, 40, 30, rects));
        // Rejections are logged a few times, then quietly.
        int logged = 0;
        for (int i = 0; i < 8; ++i) {
            CHECK(s.on_image_line("5 41 30 " + data, 1920, 1080, 5000 + i * 200, log) == ImageStore::Status::Rejected);
            logged += !log.empty();
        }
        CHECK(logged == 5 && s.size() == 0);
        // Rate limit: decodes per second.
        int stored = 0, throttled = 0;
        for (int i = 0; i < 30; ++i) {
            auto r = s.on_image_line(std::to_string(100 + i % 3) + " 40 30 " + data, 1920, 1080, 20000, log);
            stored += r == ImageStore::Status::Stored;
            throttled += r == ImageStore::Status::Throttled;
        }
        CHECK(stored == kMaxDecodesPerSecond && throttled == 30 - kMaxDecodesPerSecond);
        CHECK(s.on_image_line("100 40 30 " + data, 1920, 1080, 21000, log) == ImageStore::Status::Stored);
        // Eviction: at most kMaxStored windows.
        for (uint32_t w = 1; w <= 10; ++w) s.put(w + 1000, ImageStore::Image{1, 1, {1, 2, 3, 255}});
        CHECK(s.size() == kMaxStored);
        CHECK(!s.take_fresh(1001) && s.take_fresh(1010));
        // Icap: once, and no stored image is used after it.
        CHECK(s.on_cap_line("no-screen-recording-permission").find("no-screen-recording-permission") != std::string::npos);
        CHECK(s.size() == 0 && !s.take_fresh(1010));
        CHECK(s.on_cap_line("again").empty());
        CHECK(sanitize_reason(std::string("a\x01\xff" "b", 4)) == "a??b" && sanitize_reason("") == "unknown" &&
              sanitize_reason(std::string(500, 'x')).size() == 120);
    }

    // The routes WindowStreamer registers fit the channel.
    {
        GuestLineRouter r;
        CHECK(r.add("I", kMaxImagePayload, [](const std::string&) {}));
        CHECK(r.add("Icap", kMaxReasonPayload, [](const std::string&) {}));
        CHECK(r.dispatch("I 5 40 30 " + data) == GuestLineRouter::Result::Handled);
        CHECK(r.dispatch("I " + std::string(kMaxImagePayload + 1, 'A')) == GuestLineRouter::Result::TooLong);
        CHECK(r.dispatch("Icap " + std::string(kMaxReasonPayload + 1, 'x')) == GuestLineRouter::Result::TooLong);
    }

    // The extension goes into the reporter and pushes onto wsmTick.
    {
        const std::string& jxa = reporter_jxa();
        CHECK(jxa.find("wsmTick.push(tick)") != std::string::npos && jxa.find("CGWindowListCreateImage") != std::string::npos);
        const std::string s = compose_reporter_script("var wsmTick = [];\n/*WSM_EXTENSIONS*/\n", {jxa});
        CHECK(s.find(jxa) != std::string::npos);
    }

    // Off unless the flag file exists.
    {
        namespace fs = std::filesystem;
        const fs::path root = fs::current_path() / "covered_windows_test_root";
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "runtime" / "config", ec);
        CHECK(!enabled(root.string()));
        std::ofstream(root / "runtime" / "config" / "experimental-covered-windows") << "";
        CHECK(enabled(root.string()));
        fs::remove_all(root, ec);
        CHECK(!enabled(root.string()));
    }

    std::cout << "PASS: covered-window images validated, decoded, fitted and composited\n";
    return 0;
}
