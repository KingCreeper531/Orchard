#pragma once
// WebDavServer — the Windows drives, shared with the macOS runtime (like WSL's /mnt/c).
//
// A small WebDAV (class 1+2) server on 127.0.0.1. Inside the runtime QEMU's user network reaches
// the host's loopback at 10.0.2.2, and macOS mounts the share with its own mount_webdav at
// ~/Windows: ~/Windows/C is C:\, ~/Windows/D is D:\ ... Every request must carry a random token
// as the first path segment; nothing else on the PC can guess it. macOS's AppleDouble ("._*")
// and .DS_Store files are accepted and dropped, so they never litter the Windows drives.
// What is shared (all drives, chosen folders, read-only folders) is a SharePolicy.
#include "orchard/share_settings.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace orchard::runtime {

// HTTP parsing the server relies on, kept apart so it can be tested without sockets.
namespace webdav {
// Content-Length: digits only (an absent header is 0); false for anything else.
bool parse_content_length(std::string_view value, uint64_t& out);
// A chunk-size line: hex digits, optionally ";extensions"; false for anything else or overflow.
bool parse_chunk_size(std::string_view line, uint64_t& out);
enum class RangeKind { Whole, Partial, Unsatisfiable };
struct ByteRange { RangeKind kind = RangeKind::Whole; uint64_t from = 0, to = 0; };
// One "bytes=" range of a file of `size` bytes. Malformed or multiple ranges: Whole (serve 200).
ByteRange parse_byte_range(std::string_view header, uint64_t size);
// The %-decoded path below "/<token>" of a request target or a Destination header (absolute
// or not); query and fragment dropped. False when it isn't under the token.
bool token_subpath(std::string_view target, const std::string& token, std::string& out);
} // namespace webdav

class WebDavServer {
public:
    // Port 0: any free port (tests); port() tells which.
    WebDavServer(uint16_t port, std::string token);
    ~WebDavServer();

    bool start(std::string& err);
    void stop();
    void set_enabled(bool on) { enabled_.store(on); }   // off: every request gets 403
    bool enabled() const { return enabled_.load(); }
    uint16_t port() const { return port_; }
    bool running() const { return running_.load(); }   // false: nothing of ours on port() to mount
    void set_policy(const SharePolicy& p);
    std::shared_ptr<const SharePolicy> policy() const;
    // Drag and drop: the Windows path the share serves `path` at; empty when it isn't shared.
    std::wstring shared_path_of(const std::wstring& path) const;
    // What macOS mounts.
    std::string guest_url() const { return "http://10.0.2.2:" + std::to_string(port_) + "/" + token_ + "/"; }

private:
    void accept_loop();
    void serve(uintptr_t sock);

    uint16_t port_;
    std::string token_;
    uintptr_t listen_ = ~static_cast<uintptr_t>(0);
    std::atomic<bool> running_{false}, enabled_{true};
    std::atomic<int> clients_{0};
    std::thread acceptor_;
    mutable std::mutex policy_mu_;
    std::shared_ptr<const SharePolicy> policy_ = std::make_shared<SharePolicy>();
};

} // namespace orchard::runtime
