#include <nlohmann/json.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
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

constexpr uint16_t kDefaultPort = 43127;

void close_socket(uintptr_t socket) {
#if defined(_WIN32)
    closesocket(static_cast<SOCKET>(socket));
#else
    close(static_cast<int>(socket));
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

bool receive_line(uintptr_t socket, std::string& response) {
    response.clear();
    char buffer[8192];
    while (response.size() <= 4 * 1024 * 1024) {
#if defined(_WIN32)
        const int received = recv(static_cast<SOCKET>(socket), buffer, sizeof(buffer), 0);
#else
        const int received = static_cast<int>(recv(static_cast<int>(socket), buffer, sizeof(buffer), 0));
#endif
        if (received <= 0) return false;
        response.append(buffer, static_cast<size_t>(received));
        const size_t newline = response.find('\n');
        if (newline != std::string::npos) {
            response.resize(newline + 1);
            return true;
        }
    }
    return false;
}

bool parse_port(std::string_view text, uint16_t& port) {
    try {
        size_t consumed = 0;
        const std::string value(text);
        const unsigned long parsed = std::stoul(value, &consumed, 10);
        if (consumed != value.size() || parsed > (std::numeric_limits<uint16_t>::max)()) return false;
        port = static_cast<uint16_t>(parsed);
        return port != 0;
    } catch (...) {
        return false;
    }
}

bool connect_to_host(uint16_t port, uintptr_t& socket_handle) {
#if defined(_WIN32)
    const SOCKET created = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (created == INVALID_SOCKET) return false;
    socket_handle = static_cast<uintptr_t>(created);
#else
    const int created = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (created < 0) return false;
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
        socket_handle = 0;
    }
    return connected;
}

int run_stdio(uint16_t port) {
    uintptr_t socket_handle = 0;
    if (!connect_to_host(port, socket_handle)) {
        std::cerr << "unable to connect to overlay host on port " << port << "\n";
        return 4;
    }

    std::string line;
    while (std::getline(std::cin, line)) {
        line.push_back('\n');
        if (!send_all(socket_handle, line)) {
            close_socket(socket_handle);
            std::cerr << "failed to send request to overlay host\n";
            return 5;
        }
        std::string response;
        if (!receive_line(socket_handle, response)) {
            close_socket(socket_handle);
            std::cerr << "overlay host closed the control connection\n";
            return 5;
        }
        std::cout << response;
        std::cout.flush();
    }
    close_socket(socket_handle);
    return 0;
}

}

int main(int argc, char** argv) {
#if defined(_WIN32)
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 3;
#endif
    const auto cleanup = [] {
#if defined(_WIN32)
        WSACleanup();
#endif
    };

    if (argc >= 2 && std::string_view(argv[1]) == "--stdio") {
        uint16_t port = kDefaultPort;
        if (argc >= 3 && !parse_port(argv[2], port)) {
            std::cerr << "invalid port: " << argv[2] << "\n";
            cleanup();
            return 2;
        }
        if (argc > 3) {
            std::cerr << "usage: overlay_cli --stdio [port]\n";
            cleanup();
            return 2;
        }
        const int result = run_stdio(port);
        cleanup();
        return result;
    }

    if (argc < 2 || argc > 5) {
        std::cerr << "usage: overlay_cli <command> [json-arguments] [port] [request-id]\n"
                     "       overlay_cli --stdio [port]\n";
        cleanup();
        return 2;
    }

    const std::string command = argv[1];
    const std::string arguments = argc >= 3 ? argv[2] : "{}";
    uint16_t port = kDefaultPort;
    if (argc >= 4 && !parse_port(argv[3], port)) {
        std::cerr << "invalid port: " << argv[3] << "\n";
        cleanup();
        return 2;
    }
    const std::string request_id = argc >= 5 ? argv[4] : "";

    nlohmann::json parsed_arguments;
    try {
        parsed_arguments = nlohmann::json::parse(arguments);
    } catch (const std::exception& exception) {
        std::cerr << "invalid JSON arguments: " << exception.what() << "\n";
        cleanup();
        return 2;
    }

    uintptr_t socket_handle = 0;
    if (!connect_to_host(port, socket_handle)) {
        std::cerr << "unable to connect to overlay host on port " << port << "\n";
        cleanup();
        return 4;
    }

    nlohmann::json request{{"command", command}, {"arguments", parsed_arguments}};
    if (!request_id.empty()) request["requestId"] = request_id;
    const std::string line = request.dump() + "\n";
    if (!send_all(socket_handle, line)) {
        close_socket(socket_handle);
        cleanup();
        return 5;
    }
    std::string response;
    const bool received = receive_line(socket_handle, response);
    if (received) std::cout << response;
    close_socket(socket_handle);
    cleanup();
    return received ? 0 : 5;
}
