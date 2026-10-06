#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>
#include <windows.h>
#include <winhttp.h>

namespace captions {
// Windows' built-in HTTP/WebSocket transport. One request per instance; cancel
// closes the active handle to release a blocked receiver during plugin unload.
class Network {
public:
  Network() = default;
  ~Network();
  Network(const Network &) = delete;
  void cancel();
  std::string post(const std::string &url, const std::string &key, const std::string &type,
                   const std::string &body, int timeoutMs);
  void websocket(const std::string &url, const std::string &key, int timeoutMs);
  void send(const void *data, size_t bytes, bool text);
  std::string receive(int timeoutMs = 0);

private:
  void open(const std::string &url, const std::string &key, int timeoutMs, bool ws);
  void close();
  HINTERNET session_{}, connection_{};
  std::atomic<HINTERNET> request_{}, socket_{};
  std::atomic<bool> cancelled_{};
};
void validate_endpoint(const std::string &url, bool websocket);
std::string protect_secret(const std::string &value);
std::string unprotect_secret(const std::string &value);
} // namespace captions
