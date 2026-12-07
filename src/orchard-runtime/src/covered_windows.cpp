#include "orchard/covered_windows.hpp"

#include <windows.h>
#include <wincodec.h>

#include <algorithm>

namespace orchard::runtime::covered {

namespace {

// The reporter extension. Runs inside the reporter's loop (kWindowScript), so it must never
// block for long (the host reconnects after 15 s without output) and never throw out of tick.
// Its worst outcome on a macOS where window capture doesn't work is "no images": one "Icap"
// line and the extension switches itself off; the window list is unaffected.
//
// Unverified on a real Mac (no macOS here): whether $.CGWindowListCreateImage bridges in
// JXA on macOS 26, the struct argument, the ownership of the returned CGImage, and whether the
// explicit autorelease pool keeps osascript's memory flat. See the test checklist.
const char* const kJxa = R"JXA(
(function () {
  "use strict";
  var MAX_WINDOWS = 4;              // windows captured, at most
  var MIN_MS = 333;                 // per window: at most ~3 images a second
  var BACKOFF_MS = 2000;            // an unchanged window is captured at least this often
  var HEARTBEAT_MS = 4000;          // and sent again although unchanged (the host may have dropped it)
  var MAX_B64 = 8 * 1024 * 1024;    // the host's limit too
  var DUTY = 9;                     // after a capture of t ms wait 9t: capture is ~10% of the time at most
  var st = { off: false, said: false, checked: false, hist: {}, next: 0, ok: 0, fails: 0, slow: 0 };
  function say(why) { if (!st.said) { st.said = true; out("Icap " + String(why).replace(/[^ -~]/g, "?").slice(0, 120)); } }
  function stop(why) { st.off = true; say(why); }
  function appLayer(L) { return L >= 0 && L < 20; }
  function nil(o) {
    try { return o === null || o === undefined || (typeof o.isNil === "function" && o.isNil()); } catch (e) { return true; }
  }
  // The reporter's own filters (kWindowScript), front to back.
  function scan(raw, skipOwners, sw, sh, bundleOf) {
    var res = [];
    for (var i = 0; i < raw.length; i++) {
      var w = raw[i], L = w.kCGWindowLayer, o = w.kCGWindowOwnerName || "", b = w.kCGWindowBounds;
      if (typeof L !== "number" || L < 0 || L >= 500 || L == 20 || L == 24 || L == 25) continue;
      if ((skipOwners && skipOwners[o]) || w.kCGWindowAlpha === 0 || !b) continue;
      if (!(b.Width >= 24 && b.Height >= 16) || b.Width > 2 * sw || b.Height > 2 * sh) continue;
      if (bundleOf && bundleOf(w.kCGWindowOwnerPID) === "__ORCHARD_RESTORE_PLACEHOLDER__") continue;
      res.push({ wid: w.kCGWindowNumber, pid: w.kCGWindowOwnerPID, layer: L, x: Math.round(b.X),
                 y: Math.round(b.Y), w: Math.round(b.Width), h: Math.round(b.Height) });
    }
    return res;
  }
  // App windows that a window of another app, or its shadow, overlaps (the host's rule), front
  // to back, at most MAX_WINDOWS. Windows bigger than the screen (or 3840x2400) keep today's fill.
  function pick(list, sw, sh) {
    var res = [];
    for (var i = 1; i < list.length && res.length < MAX_WINDOWS; i++) {
      var a = list[i];
      if (!appLayer(a.layer) || a.w > sw || a.h > sh || a.w > 3840 || a.h > 2400) continue;   // the host's caps
      for (var j = 0; j < i; j++) {
        var c = list[j];
        if (c.pid === a.pid) continue;
        var side = appLayer(c.layer) ? 28 : 12, below = appLayer(c.layer) ? 44 : 16;
        if (c.x - side < a.x + a.w && a.x < c.x + c.w + side && c.y - side < a.y + a.h && a.y < c.y + c.h + below) {
          res.push(a);
          break;
        }
      }
    }
    return res;
  }
  function hash(s) {
    var h = 2166136261;
    for (var i = 0; i < s.length; i++) { h ^= s.charCodeAt(i); h = Math.imul(h, 16777619); }
    return (h >>> 0).toString(16) + ":" + s.length;
  }
  // Fully transparent, or only the runtime's desktop colour: what capture gives without the
  // Screen Recording permission. Undecided (sampling failed) counts as not blank.
  function blank(rep, w, h) {
    try {
      var seen = 0;
      for (var yi = 1; yi <= 3; yi++) for (var xi = 1; xi <= 3; xi++) {
        var c = rep.colorAtXY(Math.floor(w * xi / 4), Math.floor(h * yi / 4));
        if (nil(c)) continue;
        seen++;
        if (Number(c.alphaComponent) === 0) continue;
        var cr = Math.round(Number(c.redComponent) * 255), cg = Math.round(Number(c.greenComponent) * 255),
            cb = Math.round(Number(c.blueComponent) * 255);
        if (Math.abs(cr - 18) > 2 || Math.abs(cg - 20) > 2 || Math.abs(cb - 22) > 2) return false;
      }
      return seen > 0;
    } catch (e) { return false; }
  }
  // Captures window `a` by itself; prints it when send(key) says so. Everything ObjC lives in
  // its own autorelease pool: the reporter's loop never returns to one.
  function grab(a, send) {
    var pool = $.NSAutoreleasePool.alloc.init;
    try {
      var img = $.CGWindowListCreateImage({ origin: { x: a.x, y: a.y }, size: { width: a.w, height: a.h } },
                                          8 /* IncludingWindow */, a.wid, 1 | 16 /* IgnoreFraming | Nominal */);
      if (nil(img)) return { fail: "null-image", fatal: true };
      var rep = $.NSBitmapImageRep.alloc.initWithCGImage(img);
      if (nil(rep)) return { fail: "no-bitmap", fatal: true };
      var w = Number(rep.pixelsWide), h = Number(rep.pixelsHigh);
      if (!(w > 0 && h > 0) || w > a.w + 2 || h > a.h + 2) return { fail: "size" };   // the host takes 1x only
      if (blank(rep, w, h)) return { fail: "blank-image", fatal: true };
      var jpg = rep.representationUsingTypeProperties(3 /* JPEG */, $({ NSImageCompressionFactor: 0.7 }));
      if (nil(jpg)) return { fail: "no-jpeg", fatal: true };
      if (Number(jpg.length) * 4 / 3 + 4 > MAX_B64) return { fail: "too-big" };
      var b64 = ObjC.unwrap(jpg.base64EncodedStringWithOptions(0));
      if (typeof b64 !== "string" || b64.length === 0 || b64.length > MAX_B64) return { fail: "too-big" };
      var r = { w: w, h: h, key: w + "x" + h + ":" + hash(b64), sent: false };
      if (send(r.key)) { out("I " + a.wid + " " + w + " " + h + " " + b64); r.sent = true; }
      return r;
    } finally {
      pool.drain;
    }
  }
  function windows() {
    var pool = $.NSAutoreleasePool.alloc.init;
    try {
      var raw = ObjC.deepUnwrap(ObjC.castRefToObject($.CGWindowListCopyWindowInfo(1 | 16, 0))) || [];
      var sw = f.size.width, sh = f.size.height;
      return pick(scan(raw, typeof skip === "object" ? skip : null, sw, sh, typeof bid === "function" ? bid : null), sw, sh);
    } finally {
      pool.drain;
    }
  }
  function tick(t) {
    if (st.off || t % 2) return;          // every other loop: ~10 looks a second at most
    var now = Date.now();
    if (now < st.next) return;
    if (!st.checked) {
      st.checked = true;
      var fn, pre;
      try { fn = $.CGWindowListCreateImage; } catch (e) {}
      if (fn === undefined || fn === null) return stop("unavailable");
      try { pre = $.CGPreflightScreenCaptureAccess; } catch (e) {}
      // Asking (CGRequestScreenCaptureAccess) would put a dialog on macOS's hidden screen.
      if (pre !== undefined && pre !== null) {
        var granted = true;
        try { granted = $.CGPreflightScreenCaptureAccess(); } catch (e) {}
        if (granted === false) return stop("no-screen-recording-permission");
      }
    }
    var t0 = Date.now(), cov = windows(), look = Date.now() - t0;
    // Windows no longer covered are forgotten: covered again, they are captured and sent at once.
    var live = {}, i;
    for (i = 0; i < cov.length; i++) live[cov[i].wid] = true;
    for (var k in st.hist) if (!live[k]) delete st.hist[k];
    var due = null;
    for (i = 0; i < cov.length; i++) {
      var c = cov[i], hs = st.hist[c.wid];
      if (!hs) hs = st.hist[c.wid] = { at: 0, key: "", sent: 0, same: 0, w: c.w, h: c.h };
      if (hs.w !== c.w || hs.h !== c.h) { hs.w = c.w; hs.h = c.h; hs.at = 0; hs.key = ""; }   // resized: at once
      if (hs.at <= now && (!due || hs.at < st.hist[due.wid].at)) due = c;
    }
    if (!due) {
      // Next look: when the first covered window is due (but within 500 ms, for newly covered
      // ones); reading the window list counts against the duty cycle too.
      var soonest = now + (cov.length ? 500 : 300);
      for (i = 0; i < cov.length; i++) soonest = Math.min(soonest, st.hist[cov[i].wid].at);
      st.next = Math.max(soonest, now + 100, Date.now() + DUTY * look);
      return;
    }
    var h = st.hist[due.wid], r;
    t0 = Date.now();
    try {
      r = grab(due, function (key) { return key !== h.key || now - h.sent >= HEARTBEAT_MS; });
    } catch (e) {
      r = { fail: "error " + e, fatal: true };
    }
    var spent = Date.now() - t0;
    st.next = Date.now() + Math.max(100, DUTY * (spent + look));
    if (spent > 1500) { if (++st.slow >= 3) return stop("slow " + spent + "ms"); } else st.slow = 0;
    if (r.fail) {
      h.at = now + BACKOFF_MS;
      // Never one image yet: capture doesn't work on this Mac (permission, API gone).
      if (r.fatal && !st.ok && ++st.fails >= 3) stop(r.fail);
      return;
    }
    st.ok++; st.fails = 0;
    if (r.sent) { h.key = r.key; h.sent = now; h.same = 0; h.at = now + MIN_MS; }
    else { h.same++; h.at = now + Math.min(BACKOFF_MS, MIN_MS * (1 + h.same)); }
  }
  if (typeof orchardCovTest === "object" && orchardCovTest) orchardCovTest.api = { scan: scan, pick: pick, hash: hash, tick: tick, st: st };
  orchardTick.push(tick);
})();
)JXA";

const char* const kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

bool parse_uint(const std::string& s, uint64_t max, uint64_t& v) {
    if (s.empty() || s.size() > 10) return false;
    v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<uint64_t>(c - '0');
    }
    return v <= max;
}

template <class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

} // namespace

bool enabled(const std::string& orchard_root) {
    // Runs for everyone at WindowStreamer's construction: the same narrow path as the other
    // runtime\config checks, and nothing that can throw.
    try {
        const DWORD a = GetFileAttributesA((orchard_root + "\\runtime\\config\\experimental-covered-windows").c_str());
        return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
    } catch (...) {
        return false;
    }
}

const std::string& reporter_jxa() {
    static const std::string s = kJxa;
    return s;
}

bool b64_decode_strict(const std::string& in, std::string& out) {
    out.clear();
    if (in.empty() || in.size() % 4) return false;
    static int T[256];
    static const bool init = [] {
        for (int& v : T) v = -1;
        for (int i = 0; i < 64; ++i) T[static_cast<unsigned char>(kB64[i])] = i;
        return true;
    }();
    (void)init;
    size_t pad = 0;
    if (in[in.size() - 1] == '=') ++pad;
    if (in[in.size() - 2] == '=') ++pad;
    out.reserve(in.size() / 4 * 3);
    uint32_t val = 0;
    int bits = 0;
    for (size_t i = 0; i < in.size() - pad; ++i) {
        const int d = T[static_cast<unsigned char>(in[i])];
        if (d < 0) { out.clear(); return false; }
        val = (val << 6) | static_cast<uint32_t>(d);
        bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back(static_cast<char>((val >> bits) & 0xFF)); }
    }
    // Padding: exactly what the length needs, and the leftover bits zero.
    if ((pad == 1 && bits != 2) || (pad == 2 && bits != 4) || (pad == 0 && bits != 0) ||
        (val & ((1u << bits) - 1)) != 0) { out.clear(); return false; }
    return true;
}

bool parse_image_header(const std::string& payload, int max_w, int max_h, uint32_t& wid_out, int& w_out, int& h_out, std::string* why) {
    auto fail = [&](const char* m) { if (why) *why = m; return false; };
    if (payload.size() > kMaxImagePayload) return fail("too long");
    size_t a = payload.find(' ');
    size_t b = a == std::string::npos ? a : payload.find(' ', a + 1);
    size_t c = b == std::string::npos ? b : payload.find(' ', b + 1);
    if (c == std::string::npos) return fail("not <wid> <w> <h> <data>");
    uint64_t wid = 0, w = 0, h = 0;
    if (!parse_uint(payload.substr(0, a), 0xFFFFFFFFull, wid) || wid == 0) return fail("bad window id");
    const uint64_t cap_w = static_cast<uint64_t>(std::clamp(max_w, 0, kMaxW));
    const uint64_t cap_h = static_cast<uint64_t>(std::clamp(max_h, 0, kMaxH));
    if (!parse_uint(payload.substr(a + 1, b - a - 1), cap_w, w) || w == 0 ||
        !parse_uint(payload.substr(b + 1, c - b - 1), cap_h, h) || h == 0) return fail("bad size");
    if (w * h > kMaxPixels) return fail("too many pixels");
    const size_t n = payload.size() - c - 1;
    if (n == 0 || n > kMaxImageB64 || n % 4) return fail("bad data length");
    wid_out = static_cast<uint32_t>(wid);
    w_out = static_cast<int>(w);
    h_out = static_cast<int>(h);
    return true;
}

bool parse_image_payload(const std::string& payload, int max_w, int max_h, ImageLine& out, std::string* why) {
    auto fail = [&](const char* m) { if (why) *why = m; return false; };
    uint32_t wid = 0;
    int w = 0, h = 0;
    if (!parse_image_header(payload, max_w, max_h, wid, w, h, why)) return false;
    std::string jpeg;
    if (!b64_decode_strict(payload.substr(payload.rfind(' ') + 1), jpeg)) return fail("bad base64");
    if (jpeg.size() < 4 || static_cast<unsigned char>(jpeg[0]) != 0xFF || static_cast<unsigned char>(jpeg[1]) != 0xD8 ||
        static_cast<unsigned char>(jpeg[2]) != 0xFF) return fail("not a JPEG");
    out.wid = wid;
    out.w = w;
    out.h = h;
    out.jpeg = std::move(jpeg);
    return true;
}

std::string sanitize_reason(const std::string& payload) {
    std::string s;
    for (char ch : payload) {
        if (s.size() >= 120) break;
        s.push_back(ch >= 0x20 && ch < 0x7F ? ch : '?');
    }
    return s.empty() ? std::string("unknown") : s;
}

bool decode_jpeg_bgra(const std::string& jpeg, int expect_w, int expect_h, std::vector<uint8_t>& bgra, std::string* why) {
    auto fail = [&](const char* m) { if (why) *why = m; return false; };
    if (expect_w <= 0 || expect_h <= 0 || expect_w > kMaxW || expect_h > kMaxH ||
        static_cast<uint64_t>(expect_w) * static_cast<uint64_t>(expect_h) > kMaxPixels) return fail("bad size");
    if (jpeg.empty() || jpeg.size() > kMaxImageB64) return fail("bad data length");
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninit = SUCCEEDED(co);   // RPC_E_CHANGED_MODE: COM is already up on this thread
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;
    const char* err = "decode failed";
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) { err = "no WIC"; break; }
        if (FAILED(factory->CreateStream(&stream))) break;
        if (FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(jpeg.data())), static_cast<DWORD>(jpeg.size())))) break;
        // The JPEG decoder only: the guest doesn't get to pick which of Windows' codecs parses its bytes.
        if (FAILED(factory->CreateDecoder(GUID_ContainerFormatJpeg, nullptr, &decoder))) break;
        if (FAILED(decoder->Initialize(stream, WICDecodeMetadataCacheOnDemand))) { err = "not a JPEG"; break; }
        UINT frames = 0;
        if (FAILED(decoder->GetFrameCount(&frames)) || frames < 1) break;
        if (FAILED(decoder->GetFrame(0, &frame))) break;
        UINT fw = 0, fh = 0;
        if (FAILED(frame->GetSize(&fw, &fh))) break;
        if (fw != static_cast<UINT>(expect_w) || fh != static_cast<UINT>(expect_h)) { err = "size differs from the line"; break; }
        if (FAILED(factory->CreateFormatConverter(&conv))) break;
        if (FAILED(conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) break;
        const UINT stride = fw * 4;
        bgra.assign(static_cast<size_t>(stride) * fh, 0);
        if (FAILED(conv->CopyPixels(nullptr, stride, static_cast<UINT>(bgra.size()), bgra.data()))) { bgra.clear(); break; }
        for (size_t i = 3; i < bgra.size(); i += 4) bgra[i] = 255;
        ok = true;
    } while (false);
    release(conv); release(frame); release(decoder); release(stream); release(factory);
    if (uninit) CoUninitialize();
    if (!ok && why) *why = err;
    return ok;
}

bool image_fits(int img_w, int img_h, int win_w, int win_h) {
    if (img_w <= 0 || img_h <= 0 || win_w <= 0 || win_h <= 0) return false;
    return std::abs(img_w - win_w) <= 2 && std::abs(img_h - win_h) <= 2;
}

void composite_rect(uint8_t* crop, int crop_w, int crop_h, int off_x, int off_y, int win_px_w, int win_px_h,
                    const uint8_t* img, int img_w, int img_h, const Rect& r) {
    if (!crop || !img || crop_w <= 0 || crop_h <= 0 || win_px_w <= 0 || win_px_h <= 0 || img_w <= 0 || img_h <= 0) return;
    const int x0 = std::max(r.x0, 0), y0 = std::max(r.y0, 0);
    const int x1 = std::min(r.x1, crop_w), y1 = std::min(r.y1, crop_h);
    if (x0 >= x1 || y0 >= y1) return;
    for (int row = y0; row < y1; ++row) {
        const int64_t wy = static_cast<int64_t>(row) + off_y;               // row inside the whole window
        const int sy = static_cast<int>(std::clamp<int64_t>(wy * img_h / win_px_h, 0, img_h - 1));
        const uint8_t* srow = img + static_cast<size_t>(sy) * img_w * 4;
        uint8_t* d = crop + (static_cast<size_t>(row) * crop_w + x0) * 4;
        for (int col = x0; col < x1; ++col, d += 4) {
            const int64_t wx = static_cast<int64_t>(col) + off_x;
            const int sx = static_cast<int>(std::clamp<int64_t>(wx * img_w / win_px_w, 0, img_w - 1));
            const uint8_t* s = srow + static_cast<size_t>(sx) * 4;
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255;
        }
    }
}

ImageStore::ImageStore(Log log, std::function<void()> on_stored, bool worker)
    : log_(std::move(log)), on_stored_(std::move(on_stored)), use_worker_(worker) {}

ImageStore::~ImageStore() { shutdown(); }

void ImageStore::shutdown() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stopping_ = true;
        pending_.clear();
        pending_order_.clear();
    }
    cv_.notify_all();
    if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) worker_.join();
}

void ImageStore::erase_locked(uint32_t wid) {
    auto it = images_.find(wid);
    if (it == images_.end()) return;
    bytes_ -= it->second.bgra.size();
    images_.erase(it);
    order_.erase(std::remove(order_.begin(), order_.end(), wid), order_.end());
    fresh_.erase(wid);
}

void ImageStore::store_locked(uint32_t wid, Image img) {
    erase_locked(wid);
    // Oldest out until the new one fits: at most kMaxStored windows and kMaxStoredBytes.
    while (!order_.empty() && (images_.size() >= kMaxStored || bytes_ + img.bgra.size() > kMaxStoredBytes))
        erase_locked(order_.front());
    if (img.bgra.size() > kMaxStoredBytes) return;
    bytes_ += img.bgra.size();
    order_.push_back(wid);
    images_[wid] = std::move(img);
    fresh_[wid] = true;
}

void ImageStore::put(uint32_t wid, Image img) {
    std::lock_guard<std::mutex> lk(mu_);
    store_locked(wid, std::move(img));
}

void ImageStore::reject(const std::string& why) {
    std::string line;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (rejections_logged_ >= 5) return;
        ++rejections_logged_;
        line = "Covered windows: dropped an image from macOS (" + why + ")";
    }
    say(line);
}

ImageStore::Status ImageStore::on_image_line(const std::string& payload, const WindowSize& window_size, int64_t now_ms) {
    uint32_t wid = 0;
    int w = 0, h = 0, win_w = 0, win_h = 0;
    std::string why;
    // The window's own size bounds the image (the line's numbers are checked against it before
    // anything is decoded); the window must be one the host knows.
    if (!parse_image_header(payload, kMaxW, kMaxH, wid, w, h, &why)) { reject(why); return Status::Rejected; }
    if (!window_size || !window_size(wid, win_w, win_h)) { reject("unknown window"); return Status::Rejected; }
    if (w > win_w + 2 || h > win_h + 2) { reject("bigger than its window"); return Status::Rejected; }
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (stopping_) return Status::Rejected;
        while (!accepted_.empty() && now_ms - accepted_.front() >= 1000) accepted_.pop_front();
        if (accepted_.size() >= static_cast<size_t>(kMaxDecodesPerSecond)) return Status::Throttled;
        accepted_.push_back(now_ms);
        // Newest per window wins; at most kMaxStored windows wait (oldest dropped).
        if (!pending_.count(wid)) {
            while (pending_.size() >= kMaxStored && !pending_order_.empty()) {
                pending_.erase(pending_order_.front());
                pending_order_.pop_front();
            }
            pending_order_.push_back(wid);
        }
        pending_[wid] = Pending{payload, std::min(win_w + 2, kMaxW), std::min(win_h + 2, kMaxH)};
        if (use_worker_ && !worker_.joinable()) {
            worker_ = std::thread([this] {
                std::unique_lock<std::mutex> lk2(mu_);
                while (!stopping_) {
                    cv_.wait(lk2, [&] { return stopping_ || !pending_.empty(); });
                    if (stopping_) break;
                    lk2.unlock();
                    process_pending();
                    lk2.lock();
                }
            });
        }
    }
    cv_.notify_one();
    return Status::Queued;
}

size_t ImageStore::process_pending() {
    size_t stored = 0;
    for (;;) {
        uint32_t wid = 0;
        Pending p;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (stopping_ || pending_order_.empty()) break;
            wid = pending_order_.front();
            pending_order_.pop_front();
            auto it = pending_.find(wid);
            if (it == pending_.end()) continue;
            p = std::move(it->second);
            pending_.erase(it);
        }
        ImageLine line;
        std::string why;
        Image img;
        if (!parse_image_payload(p.payload, p.max_w, p.max_h, line, &why) ||
            !decode_jpeg_bgra(line.jpeg, line.w, line.h, img.bgra, &why)) {
            reject(why);
            continue;
        }
        img.w = line.w;
        img.h = line.h;
        std::string first;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (stopping_) break;
            if (!logged_first_) {
                logged_first_ = true;
                first = "Covered windows: first image from macOS (window " + std::to_string(line.wid) + ", " +
                        std::to_string(line.w) + "x" + std::to_string(line.h) + ", " + std::to_string(p.payload.size()) + " bytes)";
            }
            store_locked(line.wid, std::move(img));
        }
        ++stored;
        say(first);
        if (on_stored_) on_stored_();
    }
    return stored;
}

void ImageStore::on_cap_line(const std::string& payload) {
    std::string line;
    {
        std::lock_guard<std::mutex> lk(mu_);
        // The reporter has stopped capturing: no image it sent earlier gets newer, so none is used.
        images_.clear();
        order_.clear();
        fresh_.clear();
        bytes_ = 0;
        pending_.clear();
        pending_order_.clear();
        if (logged_cap_) return;
        logged_cap_ = true;
        line = "Covered windows: macOS can't capture windows (" + sanitize_reason(payload) + "); covered parts keep the old fill";
    }
    say(line);
}

bool ImageStore::take_fresh(uint32_t wid) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = fresh_.find(wid);
    if (it == fresh_.end() || !it->second) return false;
    it->second = false;
    return true;
}

void ImageStore::uncovered(uint32_t wid) {
    std::lock_guard<std::mutex> lk(mu_);
    erase_locked(wid);
}

} // namespace orchard::runtime::covered
