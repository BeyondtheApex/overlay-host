#include <overlay/control_server.h>

#include <nlohmann/json.hpp>

#include <cstring>
#include <memory>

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

namespace overlay {

using nlohmann::json;

namespace {

void close_socket(uintptr_t value) {
#if defined(_WIN32)
    closesocket(static_cast<SOCKET>(value));
#else
    close(static_cast<int>(value));
#endif
}

bool send_text(uintptr_t value, const std::string& text) {
    const std::string line = text + "\n";
    const char* data = line.data();
    size_t remaining = line.size();
    while (remaining > 0) {
#if defined(_WIN32)
        const int sent = send(static_cast<SOCKET>(value), data, static_cast<int>(remaining), 0);
#else
        const int sent = static_cast<int>(send(static_cast<int>(value), data, remaining, 0));
#endif
        if (sent <= 0) return false;
        data += sent;
        remaining -= static_cast<size_t>(sent);
    }
    return true;
}

void shutdown_socket(uintptr_t value) {
#if defined(_WIN32)
    shutdown(static_cast<SOCKET>(value), SD_BOTH);
#else
    shutdown(static_cast<int>(value), SHUT_RDWR);
#endif
}

}

ControlServer::ControlServer(ControlPlane& control_plane) : control_plane_(control_plane) {}

ControlServer::~ControlServer() { stop(); }

bool ControlServer::start(uint16_t port, std::string* error) {
    if (thread_.joinable()) {
        if (error) *error = "control server already running";
        return false;
    }
#if defined(_WIN32)
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        if (error) *error = "WSAStartup failed";
        return false;
    }
#endif
    uintptr_t listener = 0;
#if defined(_WIN32)
    const SOCKET created = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (created == INVALID_SOCKET) {
        if (error) *error = "socket creation failed";
        WSACleanup();
        return false;
    }
    listener = static_cast<uintptr_t>(created);
#else
    const int created = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (created < 0) {
        if (error) *error = "socket creation failed";
        return false;
    }
    listener = static_cast<uintptr_t>(created);
#endif
    int reuse = 1;
#if defined(_WIN32)
    setsockopt(static_cast<SOCKET>(listener), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#else
    setsockopt(static_cast<int>(listener), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#endif
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    const bool listening =
#if defined(_WIN32)
        bind(static_cast<SOCKET>(listener), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
        listen(static_cast<SOCKET>(listener), 16) == 0;
#else
        bind(static_cast<int>(listener), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
        listen(static_cast<int>(listener), 16) == 0;
#endif
    if (!listening) {
        if (error) *error = "bind/listen failed";
        close_socket(listener);
#if defined(_WIN32)
        WSACleanup();
#endif
        return false;
    }
    sockaddr_in actual{};
#if defined(_WIN32)
    int actual_size = sizeof(actual);
#else
    socklen_t actual_size = sizeof(actual);
#endif
#if defined(_WIN32)
    getsockname(static_cast<SOCKET>(listener), reinterpret_cast<sockaddr*>(&actual), &actual_size);
#else
    getsockname(static_cast<int>(listener), reinterpret_cast<sockaddr*>(&actual), &actual_size);
#endif
    listener_.store(listener, std::memory_order_release);
    port_ = ntohs(actual.sin_port);
    stopping_ = false;
    thread_ = std::thread(&ControlServer::run, this);
    return true;
}

void ControlServer::stop() {
    stopping_ = true;
    const uintptr_t listener = listener_.exchange(0, std::memory_order_acq_rel);
    if (listener) {
        close_socket(listener);
    }
    {
        std::lock_guard lock(clients_mutex_);
        for (const auto client : clients_) shutdown_socket(client);
    }
    if (thread_.joinable()) thread_.join();
    std::unique_lock lock(clients_mutex_);
    clients_idle_.wait(lock, [this] { return active_clients_ == 0; });
#if defined(_WIN32)
    WSACleanup();
#endif
}

void ControlServer::run() {
    while (!stopping_) {
#if defined(_WIN32)
        const SOCKET client = accept(static_cast<SOCKET>(listener_.load(std::memory_order_acquire)), nullptr, nullptr);
        if (client == INVALID_SOCKET) break;
        const uintptr_t value = static_cast<uintptr_t>(client);
#else
        const int client = accept(static_cast<int>(listener_.load(std::memory_order_acquire)), nullptr, nullptr);
        if (client < 0) break;
        const uintptr_t value = static_cast<uintptr_t>(client);
#endif
        {
            std::lock_guard lock(clients_mutex_);
            clients_.insert(value);
            ++active_clients_;
            std::thread([this, value] {
                serve_client(value);
                std::lock_guard lock(clients_mutex_);
                clients_.erase(value);
                if (--active_clients_ == 0) clients_idle_.notify_all();
            }).detach();
        }
    }
}

void ControlServer::serve_client(uintptr_t client) {
    std::string input;
    char buffer[4096];
    while (!stopping_) {
#if defined(_WIN32)
        const int received = recv(static_cast<SOCKET>(client), buffer, sizeof(buffer), 0);
#else
        const int received = static_cast<int>(recv(static_cast<int>(client), buffer, sizeof(buffer), 0));
#endif
        if (received <= 0) break;
        input.append(buffer, static_cast<size_t>(received));
        if (input.size() > 1024 * 1024) {
            send_text(client, json{{"code", OVL_INVALID_ARGUMENT},
                {"error", "request line buffer exceeded 1 MiB"}}.dump());
            break;
        }
        size_t newline = 0;
        while ((newline = input.find('\n')) != std::string::npos) {
            const std::string line = input.substr(0, newline);
            input.erase(0, newline + 1);
            std::string response_request_id;
            try {
                const json request = json::parse(line);
                response_request_id = request.value("requestId", "");
                const std::string command = request.at("command").get<std::string>();
                const std::string arguments = request.value("arguments", json::object()).dump();
                const std::string request_id = request.value("requestId", "");
                CommandAllowlist allowed;
                if (request.contains("allowedCommands")) {
                    const auto names = request.at("allowedCommands").get<std::vector<std::string>>();
                    allowed = std::make_shared<const std::unordered_set<std::string>>(names.begin(), names.end());
                }
                CommandScope scope(allowed);
                const std::string fingerprint = command + "\n" + arguments + "\n" + request.value("allowedCommands", json()).dump();
                const std::string response = execute_request(request_id, fingerprint, command, arguments);
                if (!send_text(client, response)) {
                    close_socket(client);
                    return;
                }
            } catch (const std::exception& exception) {
                if (!send_text(client, json{{"requestId", response_request_id},
                    {"code", OVL_INVALID_ARGUMENT}, {"result", ""}, {"error", exception.what()}}.dump())) {
                    close_socket(client);
                    return;
                }
            }
        }
    }
    close_socket(client);
}

std::string ControlServer::execute_request(const std::string& request_id, const std::string& fingerprint,
                                           const std::string& command, const std::string& arguments) {
    std::shared_ptr<IdempotencyEntry> entry;
    if (!request_id.empty()) {
        std::unique_lock lock(idempotency_mutex_);
        const auto found = idempotent_results_.find(request_id);
        if (found != idempotent_results_.end()) {
            entry = found->second;
            if (entry->fingerprint != fingerprint)
                return json{{"requestId", request_id}, {"code", OVL_INVALID_ARGUMENT}, {"result", ""},
                            {"error", "requestId was already used for a different command"}}.dump();
            entry->changed.wait(lock, [&entry] { return entry->done; });
            return entry->response;
        }
        if (in_flight_requests_ >= 128)
            return json{{"requestId", request_id}, {"code", OVL_BUSY}, {"result", ""}, {"error", "too many in-flight idempotent requests"}}.dump();
        entry = std::make_shared<IdempotencyEntry>();
        entry->fingerprint = fingerprint;
        idempotent_results_.emplace(request_id, entry);
        idempotent_order_.push_back(request_id);
        ++in_flight_requests_;
    }
    std::string response;
    try {
        const CommandResult result = control_plane_.execute_on_main(command, arguments);
        response = json{{"requestId", request_id}, {"code", result.code}, {"result", result.json}, {"error", result.error}}.dump();
    } catch (const std::exception& exception) {
        response = json{{"requestId", request_id}, {"code", OVL_INTERNAL_ERROR}, {"result", ""}, {"error", exception.what()}}.dump();
    }
    if (!request_id.empty()) {
        std::lock_guard lock(idempotency_mutex_);
        entry->response = response;
        entry->done = true;
        if (in_flight_requests_ > 0) --in_flight_requests_;
        entry->changed.notify_all();
        constexpr size_t kIdempotencyLimit = 1024;
        while (idempotent_order_.size() > kIdempotencyLimit) {
            const auto oldest = idempotent_order_.front();
            const auto old = idempotent_results_.find(oldest);
            if (old == idempotent_results_.end() || old->second->done) {
                idempotent_results_.erase(oldest);
                idempotent_order_.pop_front();
            } else {
                break;
            }
        }
    }
    return response;
}

}
