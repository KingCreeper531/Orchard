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
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace orchard::runtime::covered {

// Base64 of one image, at most.
inline constexpr size_t kMaxImageB64 = 8u * 1024 * 1024;
// "<wid> <w> <h> " in front of it.
inline constexpr size_t kMaxImagePayload = kMaxImageB64 + 64;
inline constexpr size_t kMaxReasonPayload = 256;
// Hard limits, whatever the guest says (its screen size, its window sizes): a 4K screen.
inline constexpr int kMaxW = 3840;
inline constexpr int kMaxH = 2400;
inline constexpr uint64_t kMaxPixels = static_cast<uint64_t>(kMaxW) * kMaxH;   // 9.2 MP
// Images kept at once (the reporter sends at most 4 windows), and their decoded bytes in all.
inline constexpr size_t kMaxStored = 6;
inline constexpr size_t kMaxStoredBytes = 64u * 1024 * 1024;
// Images accepted for decoding per second at most; more are dropped (a broken or hostile guest).
inline constexpr int kMaxDecodesPerSecond = 12;

// <root>\runtime\config\experimental-covered-windows exists.
bool enabled(const std::string& orchard_root);

// The reporter extension (JXA, see compose_reporter_script).
const std::string& reporter_jxa();

// Strict base64 (A-Z a-z 0-9 + /, '=' padding only at the end, length a multiple of 4).
bool b64_decode_strict(const std::string& in, std::string& out);

struct ImageLine {
    uint32_t wid = 0;
    int w = 0, h = 0;
    std::string jpeg;   // decoded bytes
};
// Parses "<wid> <w> <h> <b64>". wid 1..2^32-1, w/h 1..min(max_w, kMaxW) / min(max_h, kMaxH),
// w*h <= kMaxPixels, base64 at most kMaxImageB64 and strict, a JPEG (starts FF D8 FF).
// `why` says what was wrong. parse_image_header checks the same without decoding anything.
bool parse_image_payload(const std::string& payload, int max_w, int max_h, ImageLine& out, std::string* why = nullptr);
bool parse_image_header(const std::string& payload, int max_w, int max_h, uint32_t& wid, int& w, int& h, std::string* why = nullptr);

// Printable ASCII of an "Icap" reason, at most 120 characters, for the log.
std::string sanitize_reason(const std::string& payload);

// Decodes a JPEG with WIC to BGRA (alpha 255). Fails unless the decoded size is exactly
// expect_w x expect_h (both within the caps above, checked before anything is allocated). COM is initialised for the call if needed.
bool decode_jpeg_bgra(const std::string& jpeg, int expect_w, int expect_h, std::vector<uint8_t>& bgra, std::string* why = nullptr);

// The image fits a window of win_w x win_h points: the same size, within 2 px (the reporter
// asks for nominal resolution: one pixel a point).
bool image_fits(int img_w, int img_h, int win_w, int win_h);

struct Rect { int x0, y0, x1, y1; };
// Copies rect `r` (crop-relative pixels) of a crop (crop_w x crop_h, BGRA) from `img`
// (img_w x img_h BGRA, the whole window). The crop starts (off_x, off_y) pixels into the
// window, whose whole extent is win_px_w x win_px_h framebuffer pixels (it may hang off the
// screen: then off_x/off_y > 0 or the crop is narrower). Nearest pixel scaling. Rect parts
// outside the crop are ignored.
void composite_rect(uint8_t* crop, int crop_w, int crop_h, int off_x, int off_y, int win_px_w, int win_px_h,
                    const uint8_t* img, int img_w, int img_h, const Rect& r);

// Images per window. The reporter's reader (watch thread) only checks a line's header and
// queues it; a worker thread decodes (newest line per window wins, at most kMaxStored windows
// waiting); the capture loop fills from what is stored.
class ImageStore {
public:
    struct Image { int w = 0, h = 0; std::vector<uint8_t> bgra; };
    enum class Status { Queued, Rejected, Throttled };
    using Log = std::function<void(const std::string&)>;
    // The window's size in points from the window list; false for a window not in it.
    using WindowSize = std::function<bool(uint32_t wid, int& w, int& h)>;
    // log: lines worth logging (first image, first few rejections, Icap), from either thread.
    // on_stored: an image was stored (wake the capture loop). worker=false: nothing decodes
    // until process_pending() is called (tests).
    explicit ImageStore(Log log = {}, std::function<void()> on_stored = {}, bool worker = true);
    ~ImageStore();
    ImageStore(const ImageStore&) = delete;
    ImageStore& operator=(const ImageStore&) = delete;
    // Stops the worker; nothing is decoded or reported after it returns.
    void shutdown();
    // An "I" line: header checked (the window must be in the list; the image no bigger than it
    // nor than kMaxW x kMaxH), then queued for decoding.
    Status on_image_line(const std::string& payload, const WindowSize& window_size, int64_t now_ms);
    // Decodes what is queued; returns how many were stored. The worker's loop.
    size_t process_pending();
    // An "Icap" line: stored images dropped; a log line the first time.
    void on_cap_line(const std::string& payload);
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
    size_t bytes() const { std::lock_guard<std::mutex> lk(mu_); return bytes_; }
    size_t pending() const { std::lock_guard<std::mutex> lk(mu_); return pending_.size(); }
    // Test hook: store a decoded image directly.
    void put(uint32_t wid, Image img);
private:
    struct Pending { std::string payload; int max_w = 0, max_h = 0; };
    mutable std::mutex mu_;
    std::condition_variable cv_;
    Log log_;
    std::function<void()> on_stored_;
    bool use_worker_ = true, stopping_ = false;
    std::thread worker_;
    std::map<uint32_t, Image> images_;
    std::deque<uint32_t> order_;      // oldest first, for eviction
    size_t bytes_ = 0;
    std::map<uint32_t, bool> fresh_;
    std::map<uint32_t, Pending> pending_;
    std::deque<uint32_t> pending_order_;
    std::deque<int64_t> accepted_;    // times of recently queued lines (rate limit)
    bool logged_first_ = false, logged_cap_ = false;
    int rejections_logged_ = 0;
    void store_locked(uint32_t wid, Image img);
    void erase_locked(uint32_t wid);
    void reject(const std::string& why);
    void say(const std::string& line) { if (log_ && !line.empty()) log_(line); }
};

} // namespace orchard::runtime::covered
