#include "wsm/compositor.hpp"
#include "wsm/window_viewport.hpp"
#include <windows.h>
#include <windowsx.h>
#include <atomic>
#include <iostream>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::cerr << "Fullscreen test failed at " << __LINE__ << ": " #x "\n"; return 1; } } while (0)
bool same_rect(RECT a, RECT b) { return EqualRect(&a, &b) != FALSE; }
bool approx(float a, float b) { return std::abs(a - b) < 0.01f; }
bool same_view(wsm::compositor::WindowViewport a, wsm::compositor::WindowViewport b) {
    return approx(a.x, b.x) && approx(a.y, b.y) && approx(a.width, b.width) && approx(a.height, b.height);
}

// #134: the size a Mac window takes in fullscreen and how its frame is fitted to the monitor.
int geometry_tests() {
    using namespace wsm::compositor;
    // The monitor at the UI scale: 1080p at 150 % gets 1280 x 720 points, shown at 1.5x like the
    // app's window (the whole runtime screen made it 1.0x there: smaller than windowed).
    auto t = fullscreen_target(1920, 1080, 1.5f, 1920, 1050);
    CHECK(t.width == 1280 && t.height == 720);
    // A 1440p monitor at 100 % wants more points than the runtime has: its screen is the limit.
    t = fullscreen_target(2560, 1440, 1.0f, 1920, 1050);
    CHECK(t.width == 1920 && t.height == 1050);
    t = fullscreen_target(3840, 2160, 2.0f, 1920, 1050);
    CHECK(t.width == 1920 && t.height == 1050);
    t = fullscreen_target(0, 0, 1.5f, 1920, 1050);   // monitor unknown: the runtime's screen
    CHECK(t.width == 1920 && t.height == 1050);

    // A window that reached its target fills the monitor at the UI scale.
    CHECK(same_view(fullscreen_viewport(1920, 1080, 1280, 720, 1280, 720), {0, 0, 1920, 1080}));
    // The old 800 x 600 frame right after the toggle (or an app that can't grow) is centred at
    // that same scale, not blown up to 1.8x to fill the monitor's height.
    CHECK(same_view(fullscreen_viewport(1920, 1080, 800, 600, 1280, 720), {360, 90, 1200, 900}));
    // Larger than the target (an app's minimum size): fitted down.
    CHECK(same_view(fullscreen_viewport(1920, 1080, 1500, 900, 1280, 720), {60, 0, 1800, 1080}));
    // Runtime screen smaller than the monitor at the UI scale: enlarged to fill, aspect kept.
    CHECK(same_view(fullscreen_viewport(2560, 1440, 1920, 1050, 1920, 1050), {0, 20, 2560, 1400}));
    // No runtime screen known yet: plain fit, as before.
    CHECK(same_view(fullscreen_viewport(1920, 1080, 800, 600), window_viewport(1920, 1080, 800, 600, true)));
    CHECK(same_view(fullscreen_viewport(1920, 1080, 0, 600, 1280, 720), {}));

    // Points a frame shows: its pixels / density, cut to the window.
    CHECK(approx(drawn_points(800, 1600, 2.0f), 800));
    CHECK(approx(drawn_points(800, 1000, 2.0f), 500));   // the window runs past the runtime's screen
    CHECK(approx(drawn_points(800, 0, 2.0f), 800));      // no frame yet
    CHECK(approx(drawn_points(0, 1000, 2.0f), 500));

    // Drawing and input share one transform: a frame cut to 500 x 600 points maps the view's
    // centre to the centre of those points, not of the 800-point-wide window.
    const float pw = drawn_points(800, 1000, 2.0f), ph = drawn_points(600, 1200, 2.0f);
    const auto cut = fullscreen_viewport(1920, 1080, pw, ph, 1280, 720);
    CHECK(approx(viewport_scale(cut, pw), 1.5f));
    int x = static_cast<int>(cut.x + cut.width / 2), y = static_cast<int>(cut.y + cut.height / 2);
    CHECK(viewport_point(cut, static_cast<int>(pw), static_cast<int>(ph), x, y) && x == 250 && y == 300);
    // Another window of the app 100 x 80 points from the fullscreen one lands at that scale.
    CHECK(approx(cut.x + 100 * viewport_scale(cut, pw), cut.x + 150));
    return 0;
}

int main(int argc, char** argv) {
    using namespace wsm::compositor;
    if (geometry_tests()) return 1;
    const auto view = window_viewport(1920, 1080, 800, 600, true);
    CHECK(view.x == 240 && view.y == 0 && view.width == 1440 && view.height == 1080);
    int x = 960, y = 540;
    CHECK(viewport_point(view, 800, 600, x, y) && x == 400 && y == 300);
    x = 10; y = 540; CHECK(!viewport_point(view, 800, 600, x, y));
    RootlessCompositor compositor;
    std::atomic<int> pointer_x{-1}, pointer_y{-1}, mouse_presses{0};
    std::atomic<int> last_button{-1}, last_clicks{0};
    InputCallbacks callbacks;
    callbacks.on_mouse_move = [&](const wsm::proto::InputMouseMoveEvent& event) { pointer_x = event.x; pointer_y = event.y; };
    callbacks.on_mouse_button = [&](const wsm::proto::InputMouseButtonEvent& event) {
        last_button = event.button; last_clicks = event.clicks;
        if (event.pressed) ++mouse_presses;
    };
    std::string error;
    CHECK(compositor.start(callbacks, error));
    const auto title = "WSM fullscreen test " + std::to_string(GetCurrentProcessId());
    wsm::proto::WindowDescriptor descriptor{};
    descriptor.window_id = 77; descriptor.pid = GetCurrentProcessId(); descriptor.visible = 1;
    descriptor.style_flags = 1u << 3; descriptor.bounds = {80, 70, 800, 600};
    CHECK(compositor.create_or_update_window(descriptor, title));
    HWND hwnd = nullptr;
    for (int i = 0; i < 100 && !hwnd; ++i) { Sleep(10); hwnd = FindWindowA("WsmRootlessWindowClass", title.c_str()); }
    CHECK(hwnd != nullptr);
    std::vector<uint32_t> pixels(800 * 600, 0xffb45a1e);
    CHECK(compositor.present_bgra_frame(77, 800, 600, 800 * 4, reinterpret_cast<uint8_t*>(pixels.data())));
    RECT original{}; GetWindowRect(hwnd, &original);
    MONITORINFO monitor{sizeof(monitor)}; CHECK(GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor));
    SendMessageW(hwnd, WM_KEYDOWN, VK_F11, 0);
    RECT full{}; GetWindowRect(hwnd, &full); CHECK(same_rect(full, monitor.rcMonitor));
    SendMessageW(hwnd, WM_KEYUP, VK_F11, 0);
    CHECK(compositor.present_bgra_frame(77, 800, 600, 800 * 4, reinterpret_cast<uint8_t*>(pixels.data())));
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM((full.right-full.left)/2, (full.bottom-full.top)/2));
    CHECK(std::abs(pointer_x.load() - 400) <= 1 && std::abs(pointer_y.load() - 300) <= 1);
    if (argc > 1 && std::string(argv[1]) == "--inspect") { std::cout << title << std::endl; Sleep(60000); compositor.stop(); return 0; }
    const auto actual_view = window_viewport(full.right-full.left, full.bottom-full.top, 800, 600, true);
    if (actual_view.x > 20) {
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, (full.bottom-full.top)/2));
        SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(5, (full.bottom-full.top)/2));
        CHECK(mouse_presses == 0);
    }
    // Runtime geometry updates must not shrink a fullscreen host window.
    descriptor.bounds.x = 250; descriptor.bounds.y = 200;
    CHECK(compositor.create_or_update_window(descriptor, title)); Sleep(100);
    RECT updated{}; GetWindowRect(hwnd, &updated); CHECK(same_rect(updated, full));
    // Guest menus follow the fullscreen transform and still map clicks to guest points.
    auto menu = descriptor; menu.window_id = 78; menu.style_flags |= 1u << 6; menu.bounds = {350, 280, 180, 120};
    CHECK(compositor.create_or_update_window(menu, title + " menu")); Sleep(100);
    HWND menu_hwnd = FindWindowA("WsmRootlessWindowClass", (title + " menu").c_str()); CHECK(menu_hwnd != nullptr);
    RECT menu_rect{}; GetWindowRect(menu_hwnd, &menu_rect);
    const float scale = actual_view.width / 800;
    CHECK(std::abs(menu_rect.left - (full.left + actual_view.x + 100 * scale)) <= 1);
    CHECK(std::abs(menu_rect.top - (full.top + actual_view.y + 80 * scale)) <= 1);
    CHECK(compositor.destroy_window(78)); Sleep(50);
    // A monitor change while fullscreen (resolution, scaling, another monitor): it covers the
    // monitor again instead of keeping a stale rectangle (#134).
    SetWindowPos(hwnd, nullptr, full.left + 100, full.top + 100, 640, 480, SWP_NOZORDER | SWP_NOACTIVATE);
    SendMessageW(hwnd, WM_DISPLAYCHANGE, 32, MAKELPARAM(full.right - full.left, full.bottom - full.top));
    GetWindowRect(hwnd, &updated); CHECK(same_rect(updated, full));
    // Meanwhile the runtime filled its screen with the Mac window. Leaving fullscreen goes back
    // to the window's own size, not that size x UI scale (#134: bigger than the monitor).
    descriptor.bounds.width = 1500; descriptor.bounds.height = 1000;
    CHECK(compositor.create_or_update_window(descriptor, title)); Sleep(100);
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0); SendMessageW(hwnd, WM_KEYUP, VK_ESCAPE, 0);
    RECT restored{}; GetWindowRect(hwnd, &restored); CHECK(same_rect(restored, original));
    descriptor.bounds.width = 800; descriptor.bounds.height = 600;
    CHECK(compositor.create_or_update_window(descriptor, title)); Sleep(100);
    GetWindowRect(hwnd, &original);
    // The guest green traffic-light button uses the same fullscreen path.
    SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTMAXBUTTON, 0);
    GetWindowRect(hwnd, &updated); CHECK(same_rect(updated, full));
    SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTMAXBUTTON, 0);
    GetWindowRect(hwnd, &updated); CHECK(same_rect(updated, original));
    const int presses_before = mouse_presses.load();
    SendMessageW(hwnd, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(200, 100));
    SendMessageW(hwnd, WM_RBUTTONUP, 0, MAKELPARAM(200, 100));
    CHECK(last_button == 1 && mouse_presses == presses_before + 1);
    SendMessageW(hwnd, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(200, 100));
    CHECK(last_button == 0 && last_clicks == 2 && mouse_presses == presses_before + 2);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(200, 100));
    SendMessageW(hwnd, WM_NCRBUTTONDOWN, HTCAPTION, MAKELPARAM(original.left + 200, original.top + 15));
    SendMessageW(hwnd, WM_NCRBUTTONUP, HTCAPTION, MAKELPARAM(original.left + 200, original.top + 15));
    CHECK(last_button == 1 && mouse_presses == presses_before + 3);
    compositor.stop();
    std::cout << "PASS: F11/green button fullscreen, Escape restore, input scaling, menus and geometry stability\n";
}
