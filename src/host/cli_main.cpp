#include <nlohmann/json.hpp>

#include <cstdint>
#include <iostream>
#include <string_view>
#include <string>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "Ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

void close_socket(uintptr_t socket) {
#if defined(_WIN32)
    closesocket(static_cast<SOCKET>(socket));
#else
    close(socket);
#endif
}

bool send_all(uintptr_t socket, std::string_view data) {
    while (!data.empty()) {
#if defined(_WIN32)
        const int sent = send(static_cast<SOCKET>(socket), data.data(), static_cast<int>(data.size()), 0);
#else
        const int sent = static_cast<int>(send(static_cast<int>(socket), data.data(), data.size(), 0));
#endif
        if (sent <= 0) return false;
        data.remove_prefix(static_cast<size_t>(sent));
    }
    return true;
}

}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: overlay_cli <command> [json-arguments] [port] [request-id]\n";
        return 2;
    }
    const std::string command = argv[1];
    const std::string arguments = argc >= 3 ? argv[2] : "{}";
    const uint16_t port = argc >= 4 ? static_cast<uint16_t>(std::stoi(argv[3])) : 43127;
    const std::string request_id = argc >= 5 ? argv[4] : "";

#if defined(_WIN32)
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 3;
#endif
    uintptr_t socket_handle = 0;
#if defined(_WIN32)
    const SOCKET created = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (created == INVALID_SOCKET) return 3;
    socket_handle = static_cast<uintptr_t>(created);
#else
    const int created = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (created < 0) return 3;
    socket_handle = static_cast<uintptr_t>(created);
#endif
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    const bool connected =
#if defined(_WIN32)
        connect(static_cast<SOCKET>(socket_handle), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
#else
        connect(static_cast<int>(socket_handle), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
#endif
    if (!connected) {
        close_socket(socket_handle);
#if defined(_WIN32)
        WSACleanup();
#endif
        std::cerr << "unable to connect to overlay host\n";
        return 4;
    }

    nlohmann::json request{{"command", command}, {"arguments", nlohmann::json::parse(arguments)}};
    if (!request_id.empty()) request["requestId"] = request_id;
    const std::string line = request.dump() + "\n";
    if (!send_all(socket_handle, line)) {
        close_socket(socket_handle);
#if defined(_WIN32)
        WSACleanup();
#endif
        return 5;
    }
    std::string response;
    char buffer[8192];
    bool received_any = false;
    while (response.size() <= 4 * 1024 * 1024) {
#if defined(_WIN32)
        const int received = recv(static_cast<SOCKET>(socket_handle), buffer, sizeof(buffer), 0);
#else
        const int received = static_cast<int>(recv(static_cast<int>(socket_handle), buffer, sizeof(buffer), 0));
#endif
        if (received <= 0) break;
        received_any = true;
        response.append(buffer, static_cast<size_t>(received));
        if (response.find('\n') != std::string::npos) break;
    }
    if (received_any) std::cout << response;
    close_socket(socket_handle);
#if defined(_WIN32)
    WSACleanup();
#endif
    return received_any && response.find('\n') != std::string::npos ? 0 : 5;
}
