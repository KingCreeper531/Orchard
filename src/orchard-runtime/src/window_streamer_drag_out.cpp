// WindowStreamer's part of drag out (experimental, see drag_out.hpp): kept out of
// window_streamer.cpp, which only calls in from start(), on_mouse_move and on_mouse_button.
#include "orchard/drag_out.hpp"
#include "orchard/window_streamer.hpp"

#include <cctype>
#include <fstream>

namespace orchard::runtime {

void WindowStreamer::start_drag_out() {
    if (drag_out_ || !drag_out_enabled(root_)) return;
    DragOutController::Hooks h;
    // Not while macOS isn't up: every click would wait for an ssh connect.
    h.quick = [this](const std::string& cmd, std::string* out, uint32_t timeout_ms) {
        return running_.load() && watching_.load() ? quick(cmd, out, timeout_ms) : -1;
    };
    // `remote_rel` is a name chosen by the controller (hex and digits), never a guest path.
    h.fetch_command = [this](const std::string& remote_rel) {
        for (char c : remote_rel)
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '/') return std::string();
        return ssh_base() + "\"cat -- ~/" + remote_rel + "\"";
    };
    // The share as it is right now: what it serves, nothing while sharing is off.
    h.shared_path = [this](const std::wstring& path) {
        std::function<std::wstring(const std::wstring&)> f;
        bool on = false;
        {
            std::lock_guard<std::mutex> lk(share_mu_);
            on = share_on_ && !share_url_.empty();
            f = share_path_;
        }
        return on && f ? f(path) : std::wstring();
    };
    h.cancel_guest_drag = [this](int x, int y) { cancel_guest_drag(x, y); };
    h.host_drag = [this](uint64_t id, std::vector<std::wstring> files, std::function<bool()> start,
                         std::function<void(bool, bool)> done) {
        return compositor_.begin_file_drag(id, std::move(files), std::move(start), std::move(done));
    };
    h.log = [this](const std::string& s) { std::ofstream(root_ + "\\logs\\window-stream.log", std::ios::app) << s << "\n"; };
    drag_out_ = std::make_unique<DragOutController>(root_, std::move(h));
}

void WindowStreamer::on_drag_exit(uint64_t host_window_id) {
    if (drag_out_) drag_out_->on_pointer_left(host_window_id);
}

// The Mac drag is called off: back to where the button went down, Escape (cancels an
// NSDraggingSession), then the button comes up there. Should Escape not end it, the release
// drops the items where they were picked up, which Finder and most apps treat as no change.
// OLE takes the real release on Windows, so the left button is marked up here.
void WindowStreamer::cancel_guest_drag(int x, int y) {
    queue_abs(x, y);
    queue_events("E{\"type\":\"key\",\"data\":{\"down\":true,\"key\":{\"type\":\"qcode\",\"data\":\"esc\"}}}");
    queue_events("E{\"type\":\"key\",\"data\":{\"down\":false,\"key\":{\"type\":\"qcode\",\"data\":\"esc\"}}}");
    {
        std::lock_guard<std::mutex> lk(held_mu_);
        held_buttons_ &= ~1u;
    }
    queue_events("E{\"type\":\"btn\",\"data\":{\"down\":false,\"button\":\"left\"}}");
}

} // namespace orchard::runtime
