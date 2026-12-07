#include "orchard/compositor.hpp"
#include "orchard/window_viewport.hpp"
#include <windows.h>
#include <windowsx.h>
#include <atomic>
#include <iostream>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::cerr << "Fullscreen test failed at " << __LINE__ << ": " #x "\n"; return 1; } } while (0)
bool same_rect(RECT a, RECT b) { return EqualRect(&a, &b) != FALSE; }
bool approx(float a, float b) { return std::abs(a - b) < 0.01f; }
bool same_view(orchard::compositor::WindowViewport a, orchard::compositor::WindowViewport b) {
    return approx(a.x, b.x) && approx(a.y, b.y) && approx(a.width, b.width) && approx(a.height, b.height);
}

// #134: the size a Mac window takes in fullscreen and how its frame is fitted to the monitor.
int geometry_tests() {
    using namespace orchard::compositor;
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

    // #109: the Mac desktop window's first client area. A 1920 x 1080 runtime screen on a 1080p
    // work area: 85 % of it, aspect kept, centred.
    auto d = desktop_client_rect({0, 0, 1920, 1040}, 1920, 1080, 1.0f);
    CHECK(d.bottom - d.top == 884 && std::abs((d.right - d.left) - 1572) <= 1);
    CHECK(std::abs(d.left - (1920 - d.right)) <= 1 && d.top == 78);
    // Room to spare: the runtime's screen at the UI scale, no larger.
    d = desktop_client_rect({0, 0, 2560, 1400}, 1280, 800, 1.0f);
    CHECK(d.left == 640 && d.top == 300 && d.right == 1920 && d.bottom == 1100);
    d = desktop_client_rect({100, 50, 2660, 1450}, 1280, 800, 2.0f);   // 2x wouldn't fit: 85 % of the height
    CHECK(d.bottom - d.top == 1190 && d.right - d.left == 1904 && d.left == 100 + 328 && d.top == 50 + 105);
    d = desktop_client_rect({0, 0, 1920, 1040}, 0, 0, 1.0f);           // no runtime screen yet
    CHECK(d.left == 0 && d.top == 0 && d.right == 1920 && d.bottom == 1040);
    return 0;
}

int main(int argc, char** argv) {
    using namespace orchard::compositor;
    if (geometry_tests()) return 1;
    const auto view = window_viewport(1920, 1080, 800, 600, true);
    CHECK(view.x == 240 && view.y == 0 && view.width == 1440 && view.height == 1080);
    int x = 960, y = 540;
    CHECK(viewport_point(view, 800, 600, x, y) && x == 400 && y == 300);
    x = 10; y = 540; CHECK(!viewport_point(view, 800, 600, x, y));
    RootlessCompositor compositor;
    std::atomic<int> pointer_x{-1}, pointer_y{-1}, mouse_presses{0};
    std::atomic<int> last_button{-1}, last_clicks{0};
    std::atomic<int> desktop_closes{0}, desktop_resizes{0};
    InputCallbacks callbacks;
    callbacks.on_window_action = [&](const orchard::proto::WindowActionEvent& event) {
        if (event.window_id != 99) return;
        if (event.action == static_cast<uint32_t>(orchard::proto::WindowActionKind::Close)) ++desktop_closes;
        if (event.action == static_cast<uint32_t>(orchard::proto::WindowActionKind::Resize)) ++desktop_resizes;
    };
    callbacks.on_mouse_move = [&](const orchard::proto::InputMouseMoveEvent& event) { pointer_x = event.x; pointer_y = event.y; };
    callbacks.on_mouse_button = [&](const orchard::proto::InputMouseButtonEvent& event) {
        last_button = event.button; last_clicks = event.clicks;
        if (event.pressed) ++mouse_presses;
    };
    std::string error;
    CHECK(compositor.start(callbacks, error));
    const auto title = "Orchard fullscreen test " + std::to_string(GetCurrentProcessId());
    orchard::proto::WindowDescriptor descriptor{};
    descriptor.window_id = 77; descriptor.pid = GetCurrentProcessId(); descriptor.visible = 1;
    descriptor.style_flags = 1u << 3; descriptor.bounds = {80, 70, 800, 600};
    CHECK(compositor.create_or_update_window(descriptor, title));
    HWND hwnd = nullptr;
    for (int i = 0; i < 100 && !hwnd; ++i) { Sleep(10); hwnd = FindWindowA("OrchardRootlessWindowClass", title.c_str()); }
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
    HWND menu_hwnd = FindWindowA("OrchardRootlessWindowClass", (title + " menu").c_str()); CHECK(menu_hwnd != nullptr);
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

    // The Mac desktop window (#109): a normal Windows window showing the whole runtime screen,
    // fitted to whatever size the user gives it, input in runtime screen points.
    orchard::proto::WindowDescriptor desk{};
    desk.window_id = 99; desk.visible = 1; desk.style_flags = kStyleScaleToFit; desk.bounds = {0, 0, 1600, 1000};
    const auto desk_title = title + " desktop";
    CHECK(compositor.create_or_update_window(desk, desk_title));
    HWND desk_hwnd = nullptr;
    for (int i = 0; i < 100 && !desk_hwnd; ++i) { Sleep(10); desk_hwnd = FindWindowA("OrchardRootlessWindowClass", desk_title.c_str()); }
    CHECK(desk_hwnd != nullptr);
    const LONG desk_style = GetWindowLongW(desk_hwnd, GWL_STYLE);
    CHECK((desk_style & WS_CAPTION) == WS_CAPTION && (desk_style & WS_THICKFRAME) && !(desk_style & WS_POPUP));
    RECT desk_client{}; GetClientRect(desk_hwnd, &desk_client);
    CHECK(std::abs(desk_client.right * 1000 - desk_client.bottom * 1600) <= 1600 * 2);   // opened at the screen's aspect
    std::vector<uint32_t> desk_pixels(1600 * 1000, 0xff336699);
    CHECK(compositor.present_bgra_frame(99, 1600, 1000, 1600 * 4, reinterpret_cast<uint8_t*>(desk_pixels.data())));
    SetWindowPos(desk_hwnd, nullptr, 60, 60, 1100, 420, SWP_NOZORDER | SWP_NOACTIVATE);   // the user makes it wide
    RECT desk_rect{}; GetWindowRect(desk_hwnd, &desk_rect);
    GetClientRect(desk_hwnd, &desk_client);
    CHECK(desktop_resizes == 0);   // its size is the user's, not one for the runtime to take
    const auto desk_view = window_viewport(desk_client.right, desk_client.bottom, 1600, 1000, true);
    CHECK(desk_view.x > 20);
    SendMessageW(desk_hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(desk_client.right / 2, desk_client.bottom / 2));
    CHECK(std::abs(pointer_x.load() - 800) <= 2 && std::abs(pointer_y.load() - 500) <= 2);
    SendMessageW(desk_hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(static_cast<int>(desk_view.x + desk_view.width) - 1, 0));
    CHECK(pointer_x.load() > 1590 && pointer_x.load() <= 1599 && pointer_y.load() == 0);   // the menu bar's corner (~4 points a pixel)
    const int desk_presses = mouse_presses.load();
    SendMessageW(desk_hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(3, desk_client.bottom / 2));   // the black bar
    SendMessageW(desk_hwnd, WM_LBUTTONUP, 0, MAKELPARAM(3, desk_client.bottom / 2));
    CHECK(mouse_presses == desk_presses);
    // Runtime geometry updates leave it where the user put it.
    desk.bounds = {300, 300, 1600, 1000};
    CHECK(compositor.create_or_update_window(desk, desk_title)); Sleep(100);
    RECT desk_after{}; GetWindowRect(desk_hwnd, &desk_after); CHECK(same_rect(desk_after, desk_rect));
    // Its close button closes the desktop (the runtime goes back to app windows).
    SendMessageW(desk_hwnd, WM_CLOSE, 0, 0);
    CHECK(desktop_closes == 1);
    CHECK(compositor.destroy_window(99));
    compositor.stop();
    std::cout << "PASS: F11/green button fullscreen, Escape restore, input scaling, menus, geometry stability and the Mac desktop window\n";
}
