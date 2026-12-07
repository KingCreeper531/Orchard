#include "orchard/qmp_unix.hpp"
#include <winsock2.h>
#include <afunix.h>
#include <windows.h>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

static bool read_line(SOCKET socket, std::string& out) {
    out.clear(); char c;
    while (recv(socket, &c, 1, 0) == 1) {
        if (c == '\n') return true;
        if (c != '\r') out += c;
    }
    return false;
}
static void respond(SOCKET socket, const char* text) {
    send(socket, text, static_cast<int>(std::strlen(text)), 0);
}

int main() {
    WSADATA winsock{};
    if (WSAStartup(MAKEWORD(2, 2), &winsock)) return 1;
    const auto path = (std::filesystem::temp_directory_path() /
        ("orchard-qmp-input-test-" + std::to_string(GetCurrentProcessId()) + ".sock")).string();
    if (std::filesystem::exists(path) || path.size() >= sizeof(SOCKADDR_UN{}.sun_path)) return 1;
    SOCKET listener = socket(AF_UNIX, SOCK_STREAM, 0);
    SOCKADDR_UN address{}; address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    if (listener == INVALID_SOCKET || bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(listener, 1)) return 1;
    bool pressed = false, rejected_release = false, retried_release = false;
    std::thread server([&] {
        SOCKET client = accept(listener, nullptr, nullptr);
        DWORD timeout = 3000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        respond(client, "{\"QMP\":{}}\n");
        std::string request;
        if (read_line(client, request)) respond(client, "{\"return\":{}}\n");
        if (read_line(client, request)) {
            pressed = request.find("\"down\":true") != std::string::npos;
            respond(client, "{\"return\":{}}\n");
        }
        if (read_line(client, request)) {
            rejected_release = request.find("\"down\":false") != std::string::npos;
            respond(client, "{\"error\":{\"class\":\"GenericError\",\"desc\":\"simulated\"}}\n");
        }
        retried_release = read_line(client, request) && request.find("\"down\":false") != std::string::npos;
        if (retried_release) respond(client, "{\"return\":{}}\n");
        closesocket(client);
    });
    const bool result = orchard::core::QmpUnixClient(path).send_key_combo({"ctrl", "c"}, 0);
    server.join(); closesocket(listener);
    std::error_code ec; std::filesystem::remove(path, ec);
    WSACleanup();
    if (!pressed || !rejected_release || !retried_release || result) return 1;
    std::cout << "QMP retries a rejected key release and reports the original error.\n";
}
