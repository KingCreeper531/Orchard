#pragma once
#include "orchard/protocol.hpp"
#include "orchard/compositor.hpp"
#include "orchard/services.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace orchard::runtime {

// Connects Windows host orchardd.exe to macOS guest orchard-guest-agent over TCP (virtio-net/vsock).
// Dispatches guest WindowUpdated/WindowFrame/Clipboard/Audio frames to host subsystems
// and forwards host input/clipboard events back to the guest.
class GuestBridge {
public:
    GuestBridge(compositor::RootlessCompositor& compositor,
                services::ClipboardBridge& clipboard,
                services::WasapiAudioBridge& audio);
    ~GuestBridge();

    GuestBridge(const GuestBridge&) = delete;
    GuestBridge& operator=(const GuestBridge&) = delete;

    void start(const std::string& host = "127.0.0.1", uint16_t port = 4445);
    void stop();

    bool is_connected() const noexcept { return connected_.load(); }
    uint64_t frames_received() const noexcept { return frames_rx_.load(); }
    uint64_t events_sent() const noexcept { return events_tx_.load(); }

    bool send_frame(proto::Channel ch, proto::MsgType type, const void* payload, uint32_t size);

private:
    void io_loop();

    compositor::RootlessCompositor& compositor_;
    services::ClipboardBridge& clipboard_;
    services::WasapiAudioBridge& audio_;

    std::string host_ = "127.0.0.1";
    uint16_t port_ = 4445;
    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    std::atomic<uint64_t> frames_rx_{0};
    std::atomic<uint64_t> events_tx_{0};
    std::atomic<uint32_t> seq_{1};

    std::mutex send_mutex_;
    uintptr_t sock_ = static_cast<uintptr_t>(~0ULL);
    std::thread thread_;
};

} // namespace orchard::runtime
