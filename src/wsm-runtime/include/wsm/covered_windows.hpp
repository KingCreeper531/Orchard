#pragma once
// Covered windows (experimental, off unless <root>\runtime\config\experimental-covered-windows
// exists): real pixels for the parts of a Mac window that another app's window hides.
//
// The host crops each window out of the one shared framebuffer, so where another app's window
// lies on top, the framebuffer holds that app's pixels. WindowStreamer masks those parts with the
// window's last clean pixels or a guessed background. With this on, the window reporter
// (guest_channel.hpp) also works out which app windows are covered, captures each by itself
// inside macOS (CGWindowListCreateImage, the window alone), and prints it at a low rate:
//     I <wid> <w> <h> <base64 JPEG>      the window's image, w x h pixels
//     Icap <reason>                      capture doesn't work here (once); covered parts keep
//                                        today's fill
// The host decodes the JPEG (WIC, JPEG decoder only) and uses it for the covered parts only;
// visible parts still come from the framebuffer. Nothing goes from the host to the guest.
//
// Every line is untrusted: sizes, dimensions and the window id are checked here, and the image
// is only used for a window whose current size it matches.
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace wsm::runtime::covered {

// Base64 of one image, at most.
inline constexpr size_t kMaxImageB64 = 8u * 1024 * 1024;
// "<wid> <w> <h> " in front of it.
inline constexpr size_t kMaxImagePayload = kMaxImageB64 + 64;
inline constexpr size_t kMaxReasonPayload = 256;
// Hard limits, whatever the guest says its screen is.
inline constexpr int kMaxDim = 8192;
inline constexpr uint64_t kMaxPixels = 16ull * 1024 * 1024;
// Images kept at once (the reporter sends at most 4 windows).
inline constexpr size_t kMaxStored = 6;
// Images decoded per second at most; more are dropped (a broken or hostile guest).
inline constexpr int kMaxDecodesPerSecond = 12;

// <root>\runtime\config\experimental-covered-windows exists.
bool enabled(const std::string& wsm_root);

// The reporter extension (JXA, see compose_reporter_script).
const std::string& reporter_jxa();

// Strict base64 (A-Z a-z 0-9 + /, '=' padding only at the end, length a multiple of 4).
bool b64_decode_strict(const std::string& in, std::string& out);

struct ImageLine {
    uint32_t wid = 0;
    int w = 0, h = 0;
    std::string jpeg;   // decoded bytes
};
// Parses "<wid> <w> <h> <b64>". wid 1..2^32-1, w/h 1..min(max_w, kMaxDim) / min(max_h, kMaxDim),
// w*h <= kMaxPixels, base64 at most kMaxImageB64 and strict, a JPEG (starts FF D8 FF).
// `why` says what was wrong.
bool parse_image_payload(const std::string& payload, int max_w, int max_h, ImageLine& out, std::string* why = nullptr);

// Printable ASCII of an "Icap" reason, at most 120 characters, for the log.
std::string sanitize_reason(const std::string& payload);

// Decodes a JPEG with WIC to BGRA (alpha 255). Fails unless the decoded size is exactly
// expect_w x expect_h (both within the caps above). COM is initialised for the call if needed.
bool decode_jpeg_bgra(const std::string& jpeg, int expect_w, int expect_h, std::vector<uint8_t>& bgra, std::string* why = nullptr);

// The image fits a window of win_w x win_h points: the same size (within 2 px), or twice it.
bool image_fits(int img_w, int img_h, int win_w, int win_h);

struct Rect { int x0, y0, x1, y1; };
// Copies rect `r` (crop-relative pixels) of a crop (crop_w x crop_h, BGRA) from `img`
// (img_w x img_h BGRA, the whole window). The crop starts (off_x, off_y) pixels into the
// window, whose whole extent is win_px_w x win_px_h framebuffer pixels (it may hang off the
// screen: then off_x/off_y > 0 or the crop is narrower). Nearest pixel scaling. Rect parts
// outside the crop are ignored.
void composite_rect(uint8_t* crop, int crop_w, int crop_h, int off_x, int off_y, int win_px_w, int win_px_h,
                    const uint8_t* img, int img_w, int img_h, const Rect& r);

// Decoded images per window, shared by the reporter's reader (watch thread) and the capture loop.
class ImageStore {
public:
    struct Image { int w = 0, h = 0; std::vector<uint8_t> bgra; };
    enum class Status { Stored, Rejected, Throttled };
    // An "I" line: validated, decoded, stored. `log` gets a line worth logging (first image,
    // first few rejections) or stays empty.
    Status on_image_line(const std::string& payload, int screen_w, int screen_h, int64_t now_ms, std::string& log);
    // An "Icap" line: a log line the first time, empty after.
    std::string on_cap_line(const std::string& payload);
    // A new image arrived for this window since the last call (clears the flag).
    bool take_fresh(uint32_t wid);
    // The window rendered with nothing covering it: its image is dropped, so after it is covered
    // again the newer clean pixels are used until the next image.
    void uncovered(uint32_t wid);
    // Fills every rect of `rects` (anything with x0, y0, x1, y1, crop-relative pixels) from the
    // window's image. False, and nothing written, without an image or when it doesn't fit the
    // window's current size (win_w x win_h points).
    template <class Rects>
    bool fill(uint32_t wid, int win_w, int win_h, uint8_t* crop, int crop_w, int crop_h, int off_x, int off_y,
              int win_px_w, int win_px_h, const Rects& rects) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = images_.find(wid);
        if (it == images_.end() || !image_fits(it->second.w, it->second.h, win_w, win_h)) return false;
        for (const auto& rc : rects)
            composite_rect(crop, crop_w, crop_h, off_x, off_y, win_px_w, win_px_h,
                           it->second.bgra.data(), it->second.w, it->second.h, Rect{rc.x0, rc.y0, rc.x1, rc.y1});
        return true;
    }
    size_t size() const { std::lock_guard<std::mutex> lk(mu_); return images_.size(); }
    // Test hook: store a decoded image directly.
    void put(uint32_t wid, Image img);
private:
    mutable std::mutex mu_;
    std::map<uint32_t, Image> images_;
    std::deque<uint32_t> order_;      // oldest first, for eviction
    std::map<uint32_t, bool> fresh_;
    std::deque<int64_t> decodes_;     // times of recent decodes (rate limit)
    bool logged_first_ = false, logged_cap_ = false;
    int rejections_logged_ = 0;
    void store_locked(uint32_t wid, Image img);
};

} // namespace wsm::runtime::covered
