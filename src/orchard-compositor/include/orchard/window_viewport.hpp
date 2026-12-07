#pragma once
#include <algorithm>
#include <cmath>

namespace orchard::compositor {
struct WindowViewport { float x = 0, y = 0, width = 0, height = 0; };
inline WindowViewport window_viewport(int client_w, int client_h, int source_w, int source_h, bool fullscreen) {
    if (client_w <= 0 || client_h <= 0 || source_w <= 0 || source_h <= 0) return {};
    if (!fullscreen) return {0, 0, static_cast<float>(client_w), static_cast<float>(client_h)};
    const float scale = std::min(static_cast<float>(client_w) / source_w, static_cast<float>(client_h) / source_h);
    const float w = source_w * scale, h = source_h * scale;
    return {(client_w - w) / 2, (client_h - h) / 2, w, h};
}
inline bool viewport_point(WindowViewport view, int source_w, int source_h, int& x, int& y) {
    if (view.width <= 0 || view.height <= 0 || source_w <= 0 || source_h <= 0) return false;
    const bool inside = x >= view.x && y >= view.y && x < view.x + view.width && y < view.y + view.height;
    x = std::clamp(static_cast<int>(std::floor((x - view.x) * source_w / view.width)), 0, source_w - 1);
    y = std::clamp(static_cast<int>(std::floor((y - view.y) * source_h / view.height)), 0, source_h - 1);
    return inside;
}

// Runtime points a frame really shows: its pixels / density, never more than the window (a
// window partly outside the runtime's screen only has that part's pixels). No frame yet: the window.
inline float drawn_points(int bounds, unsigned surface, float density) {
    if (!surface || density <= 0) return static_cast<float>(std::max(bounds, 0));
    const float pts = surface / density;
    return bounds > 0 ? std::min(pts, static_cast<float>(bounds)) : pts;
}

// The size (runtime points) a Mac window takes in Orchard's fullscreen (#134): what the monitor shows
// at the UI scale, so the app looks exactly as big as in its window and its sheets, panels and
// menus (placed at the UI scale) line up. Only where the runtime's screen below its menu bar
// (`area`) is smaller than that is it the limit: then the picture is enlarged to fill the
// monitor, since macOS has no more points to give.
struct PointSize { int width = 0, height = 0; };
inline PointSize fullscreen_target(int monitor_w, int monitor_h, float ui_scale, int area_w, int area_h) {
    if (monitor_w <= 0 || monitor_h <= 0 || area_w <= 0 || area_h <= 0) return {std::max(area_w, 0), std::max(area_h, 0)};
    const float k = std::max(ui_scale, 0.25f);
    return {std::min(static_cast<int>(std::lround(monitor_w / k)), area_w),
            std::min(static_cast<int>(std::lround(monitor_h / k)), area_h)};
}

// A fullscreen window's frame in the monitor: fitted and centred, but never enlarged beyond the
// scale its fullscreen target (`limit`, see fullscreen_target) gets there. A frame smaller than
// the target (an app with a fixed or maximum size, or the old frame before the Mac window has
// been dragged to its new size) is shown centred at that scale instead of being blown up to
// fill the monitor; no limit (0): plain fit, as before.
inline WindowViewport fullscreen_viewport(int client_w, int client_h, float source_w, float source_h,
                                          float limit_w = 0, float limit_h = 0) {
    if (client_w <= 0 || client_h <= 0 || source_w <= 0 || source_h <= 0) return {};
    float scale = std::min(client_w / source_w, client_h / source_h);
    if (limit_w > 0 && limit_h > 0) scale = std::min(scale, std::min(client_w / limit_w, client_h / limit_h));
    const float w = source_w * scale, h = source_h * scale;
    return {(client_w - w) / 2, (client_h - h) / 2, w, h};
}

// Pixels per runtime point of a view showing `source_w` points across.
inline float viewport_scale(WindowViewport view, float source_w) {
    return source_w > 0 ? view.width / source_w : 0.0f;
}

// The Mac desktop window's first client area (#109): the runtime's screen at the UI scale,
// shrunk to `fraction` of the work area if it doesn't fit, aspect kept, centred in it.
struct PixelRect { long left = 0, top = 0, right = 0, bottom = 0; };
inline PixelRect desktop_client_rect(PixelRect work, int source_w, int source_h, float ui_scale, float fraction = 0.85f) {
    const float ww = static_cast<float>(work.right - work.left), wh = static_cast<float>(work.bottom - work.top);
    if (ww <= 0 || wh <= 0 || source_w <= 0 || source_h <= 0) return work;
    const float scale = std::min(std::max(ui_scale, 0.25f), std::min(ww * fraction / source_w, wh * fraction / source_h));
    const long w = std::lround(source_w * scale), h = std::lround(source_h * scale);
    const long x = work.left + std::lround((ww - w) / 2), y = work.top + std::lround((wh - h) / 2);
    return {x, y, x + w, y + h};
}

}
