#include "network.h"
#include <algorithm>
#include <condition_variable>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <wincrypt.h>

namespace captions {
namespace {
std::jthread deadline(Network *net, int ms) {
  return std::jthread([net, ms](std::stop_token stop) {
    std::mutex mutex;
    std::condition_variable_any wake;
    std::unique_lock lock(mutex);
    wake.wait_for(lock, stop, std::chrono::milliseconds(ms), [] { return false; });
    if (!stop.stop_requested())
      net->cancel();
  });
}
std::wstring wide(const std::string &s) {
  if (s.empty())
    return {};
  int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
  if (!n)
    throw std::runtime_error("服务地址不是有效 UTF-8");
  std::wstring out(n, 0);
  MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
  return out;
}
void ok(BOOL v, const char *what) {
  if (!v)
    throw std::runtime_error(std::string(what) + " (" + std::to_string(GetLastError()) + ")");
}
struct Url {
  std::wstring host, path;
  INTERNET_PORT port{};
  bool tls{};
};
Url parse(std::string url, bool ws) {
  if (url.size() > 4096 || url.find_first_of("\r\n") != std::string::npos)
    throw std::runtime_error("服务地址无效");
  if (ws) {
    if (url.starts_with("wss://"))
      url.replace(0, 6, "https://");
    else if (url.starts_with("ws://"))
      url.replace(0, 5, "http://");
    else
      throw std::runtime_error("实时 ASR 地址需要 ws:// 或 wss://");
  }
  auto u = wide(url);
  URL_COMPONENTS c{};
  c.dwStructSize = sizeof(c);
  c.dwHostNameLength = c.dwUrlPathLength = c.dwExtraInfoLength = c.dwUserNameLength =
      c.dwPasswordLength = DWORD(-1);
  ok(WinHttpCrackUrl(u.c_str(), DWORD(u.size()), 0, &c), "无法解析服务地址");
  if (c.dwUserNameLength || c.dwPasswordLength)
    throw std::runtime_error("请把密钥填入密钥字段，不要放在 URL 中");
  Url out{std::wstring(c.lpszHostName, c.dwHostNameLength),
          std::wstring(c.lpszUrlPath, c.dwUrlPathLength), c.nPort,
          c.nScheme == INTERNET_SCHEME_HTTPS};
  if (c.dwExtraInfoLength)
    out.path.append(c.lpszExtraInfo, c.dwExtraInfoLength);
  if (out.path.empty())
    out.path = L"/";
  if (!out.tls &&
      (c.nScheme != INTERNET_SCHEME_HTTP || (out.host != L"localhost" && out.host != L"127.0.0.1" &&
                                             out.host != L"[::1]" && out.host != L"::1")))
    throw std::runtime_error("远程服务必须使用 TLS；仅本机允许 HTTP/WS");
  return out;
}
void check_status(HINTERNET h, DWORD expected = 200) {
  DWORD code = 0, n = sizeof(code);
  ok(WinHttpQueryHeaders(h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code,
                         &n, nullptr),
     "读取 HTTP 状态失败");
  if (code != expected)
    throw std::runtime_error("服务返回 HTTP " + std::to_string(code) +
                             "，请检查协议、地址、模型和密钥");
}
} // namespace
void validate_endpoint(const std::string &url, bool ws) { parse(url, ws); }
Network::~Network() { close(); }
void Network::cancel() {
  cancelled_ = true;
  if (auto s = socket_.exchange(nullptr))
    WinHttpCloseHandle(s);
  if (auto r = request_.exchange(nullptr))
    WinHttpCloseHandle(r);
}
void Network::close() {
  cancel();
  if (connection_)
    WinHttpCloseHandle(std::exchange(connection_, nullptr));
  if (session_)
    WinHttpCloseHandle(std::exchange(session_, nullptr));
}
void Network::open(const std::string &url, const std::string &key, int ms, bool ws) {
  if (cancelled_)
    throw std::runtime_error("请求已取消");
  if (key.find_first_of("\r\n") != std::string::npos)
    throw std::runtime_error("密钥包含非法换行");
  auto u = parse(url, ws);
  session_ = WinHttpOpen(L"LiveCaptions/1.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  ok(session_ != nullptr, "无法建立网络会话");
  WinHttpSetTimeouts(session_, ms, ms, ms, ms);
  connection_ = WinHttpConnect(session_, u.host.c_str(), u.port, 0);
  ok(connection_ != nullptr, "无法连接服务");
  auto h = WinHttpOpenRequest(connection_, ws ? L"GET" : L"POST", u.path.c_str(), nullptr,
                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                              u.tls ? WINHTTP_FLAG_SECURE : 0);
  ok(h != nullptr, "无法建立请求");
  request_ = h;
  DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
  WinHttpSetOption(h, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable));
  DWORD policy = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
  WinHttpSetOption(h, WINHTTP_OPTION_AUTOLOGON_POLICY, &policy, sizeof(policy));
  if (!key.empty()) {
    auto auth = wide("Authorization: Bearer " + key + "\r\n");
    ok(WinHttpAddRequestHeaders(h, auth.c_str(), DWORD(-1), WINHTTP_ADDREQ_FLAG_ADD),
       "设置鉴权失败");
  }
  if (cancelled_) {
    cancel();
    throw std::runtime_error("请求已取消");
  }
}
std::string Network::post(const std::string &url, const std::string &key, const std::string &type,
                          const std::string &body, int ms) {
  auto timer = deadline(this, ms);
  open(url, key, ms, false);
  auto h = request_.load();
  auto headers = wide("Content-Type: " + type + "\r\nAccept: application/json\r\n");
  ok(WinHttpSendRequest(h, headers.c_str(), DWORD(-1), const_cast<char *>(body.data()),
                        DWORD(body.size()), DWORD(body.size()), 0),
     "发送请求失败");
  ok(WinHttpReceiveResponse(h, nullptr), "等待服务响应失败");
  check_status(h);
  std::string out;
  char buf[16384];
  DWORD n = 0;
  do {
    ok(WinHttpReadData(h, buf, sizeof(buf), &n), "读取服务响应失败");
    out.append(buf, n);
    if (out.size() > 2 * 1024 * 1024)
      throw std::runtime_error("服务响应超过 2 MiB 限制");
  } while (n);
  return out;
}
void Network::websocket(const std::string &url, const std::string &key, int ms) {
  auto timer = deadline(this, ms);
  open(url, key, ms, true);
  auto h = request_.load();
  ok(WinHttpSetOption(h, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0), "无法建立 WebSocket");
  ok(WinHttpSendRequest(h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0),
     "发送握手失败");
  ok(WinHttpReceiveResponse(h, nullptr), "WebSocket 握手失败");
  check_status(h, 101);
  socket_ = WinHttpWebSocketCompleteUpgrade(h, 0);
  ok(socket_.load() != nullptr, "WebSocket 升级失败");
  if (auto r = request_.exchange(nullptr))
    WinHttpCloseHandle(r);
  if (cancelled_) {
    cancel();
    throw std::runtime_error("请求已取消");
  }
}
void Network::send(const void *data, size_t n, bool text) {
  auto h = socket_.load();
  if (!h)
    throw std::runtime_error("连接已关闭");
  auto e = WinHttpWebSocketSend(h,
                                text ? WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE
                                     : WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE,
                                const_cast<void *>(data), DWORD(n));
  if (e)
    throw std::runtime_error("WebSocket 发送失败 (" + std::to_string(e) + ")");
}
std::string Network::receive(int timeoutMs) {
  std::unique_ptr<std::jthread> timer;
  if (timeoutMs > 0)
    timer = std::make_unique<std::jthread>(deadline(this, timeoutMs));
  std::string out;
  char buf[16384];
  for (;;) {
    auto h = socket_.load();
    if (!h)
      throw std::runtime_error("连接已关闭");
    DWORD n = 0;
    WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
    auto e = WinHttpWebSocketReceive(h, buf, sizeof(buf), &n, &type);
    if (e)
      throw std::runtime_error("WebSocket 接收失败 (" + std::to_string(e) + ")");
    if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE)
      throw std::runtime_error("服务关闭了连接");
    out.append(buf, n);
    if (out.size() > 2 * 1024 * 1024)
      throw std::runtime_error("WebSocket 消息过大");
    if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
        type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE)
      return out;
  }
}
std::string protect_secret(const std::string &value) {
  if (value.empty())
    return {};
  DATA_BLOB in{DWORD(value.size()), reinterpret_cast<BYTE *>(const_cast<char *>(value.data()))},
      out{};
  ok(CryptProtectData(&in, L"Live captions service key", nullptr, nullptr, nullptr,
                      CRYPTPROTECT_UI_FORBIDDEN, &out),
     "密钥加密失败");
  std::string hex;
  const char *chars = "0123456789abcdef";
  for (DWORD i = 0; i < out.cbData; ++i) {
    hex += chars[out.pbData[i] >> 4];
    hex += chars[out.pbData[i] & 15];
  }
  LocalFree(out.pbData);
  return hex;
}
std::string unprotect_secret(const std::string &value) {
  if (value.empty())
    return {};
  if (value.size() % 2)
    throw std::runtime_error("保存的密钥损坏");
  std::vector<BYTE> bytes;
  auto digit = [](char c) -> int {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
    throw std::runtime_error("保存的密钥损坏");
  };
  for (size_t i = 0; i < value.size(); i += 2)
    bytes.push_back(BYTE((digit(value[i]) << 4) | digit(value[i + 1])));
  DATA_BLOB in{DWORD(bytes.size()), bytes.data()}, out{};
  ok(CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out),
     "无法解密密钥，请在当前 Windows 用户下重新填写");
  std::string result(reinterpret_cast<char *>(out.pbData), out.cbData);
  SecureZeroMemory(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return result;
}
} // namespace captions
