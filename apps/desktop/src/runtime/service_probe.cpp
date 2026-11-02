// Service probe: port occupancy and service availability of one instance.
//
// A live process and a reachable service are two different facts, so both are
// probed: the process can be running while the service still starts, and the
// port can be held by a program this application does not manage. Every probe
// is bounded by a timeout and uses a non blocking connect, so the interface
// stays responsive while an unreachable address is being tried.
//
// Only the loopback or a literal address of the local instance is contacted;
// nothing is sent except one HTTP entry request.

#include "runtime/service_probe.hpp"
#include "runtime/verification_policy.hpp"

#include <chrono>
#include <cstdint>
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>

#include <ws2tcpip.h>

#if defined(_MSC_VER)
#pragma comment(lib, "ws2_32.lib")
#endif
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace stsync::desktop {

namespace {

#if defined(_WIN32)
using SocketHandle = SOCKET;
using SocketLength = int;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
#else
using SocketHandle = int;
using SocketLength = socklen_t;
constexpr SocketHandle kInvalidSocket = -1;
#endif

constexpr std::size_t kMaxResponseHeaders = 8192;

// Winsock needs one process wide start up. The same type is a no-op elsewhere,
// so the rest of the file does not need a platform branch.
struct NetworkRuntime {
    bool ready{true};

#if defined(_WIN32)
    NetworkRuntime() {
        WSADATA data{};
        ready = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
    ~NetworkRuntime() {
        if (ready) {
            WSACleanup();
        }
    }
#endif
};

NetworkRuntime& network_runtime() {
    static NetworkRuntime runtime;
    return runtime;
}

int last_socket_error() {
#if defined(_WIN32)
    return WSAGetLastError();
#else
    return errno;
#endif
}

bool error_would_block(int error) {
#if defined(_WIN32)
    return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
#else
    return error == EWOULDBLOCK || error == EINPROGRESS;
#endif
}

bool error_refused(int error) {
#if defined(_WIN32)
    return error == WSAECONNREFUSED;
#else
    return error == ECONNREFUSED;
#endif
}

void close_socket(SocketHandle handle) {
#if defined(_WIN32)
    closesocket(handle);
#else
    ::close(handle);
#endif
}

void set_non_blocking(SocketHandle handle) {
#if defined(_WIN32)
    u_long mode = 1;
    ioctlsocket(handle, FIONBIO, &mode);
#else
    const int flags = fcntl(handle, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(handle, F_SETFL, flags | O_NONBLOCK);
    }
#endif
}

timeval timeout_value(std::uint32_t timeout_ms) {
    timeval value{};
    value.tv_sec = static_cast<decltype(value.tv_sec)>(timeout_ms / 1000);
    value.tv_usec = static_cast<decltype(value.tv_usec)>((timeout_ms % 1000) * 1000);
    return value;
}

enum class ConnectOutcome : std::uint8_t {
    kConnected = 0,
    kRefused,
    kFailed,
};

std::string describe_socket_error(int error) {
    return "错误码 " + std::to_string(error);
}

ConnectOutcome connect_address(SocketHandle handle, const sockaddr* address, int length,
                               std::uint32_t timeout_ms, std::string* error) {
    set_non_blocking(handle);
    const int immediate = ::connect(handle, address, static_cast<SocketLength>(length));
    if (immediate == 0) {
        return ConnectOutcome::kConnected;
    }
    const int first_error = last_socket_error();
    if (!error_would_block(first_error)) {
        if (error_refused(first_error)) {
            return ConnectOutcome::kRefused;
        }
        *error = "连接失败（" + describe_socket_error(first_error) + "）。";
        return ConnectOutcome::kFailed;
    }

    // A non blocking connect reports its outcome through the write set on
    // POSIX, but a failed connect marks the socket in the exception set on
    // Windows, so both sets are watched and SO_ERROR decides the result.
    fd_set writable;
    fd_set failed;
    FD_ZERO(&writable);
    FD_ZERO(&failed);
    FD_SET(handle, &writable);
    FD_SET(handle, &failed);
    timeval timeout = timeout_value(timeout_ms);
    const int selected =
        select(static_cast<int>(handle) + 1, nullptr, &writable, &failed, &timeout);
    if (selected < 0) {
        *error = "无法等待连接结果。";
        return ConnectOutcome::kFailed;
    }
    if (selected == 0) {
        *error = "连接等待超时。";
        return ConnectOutcome::kFailed;
    }

    int socket_error = 0;
    SocketLength size = static_cast<SocketLength>(sizeof(socket_error));
    if (getsockopt(handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&socket_error), &size) !=
        0) {
        *error = "无法读取连接结果。";
        return ConnectOutcome::kFailed;
    }
    if (socket_error == 0) {
        return ConnectOutcome::kConnected;
    }
    if (error_refused(socket_error)) {
        return ConnectOutcome::kRefused;
    }
    *error = "连接失败（" + describe_socket_error(socket_error) + "）。";
    return ConnectOutcome::kFailed;
}

bool parse_ipv4(const std::string& host, in_addr* address) {
    if (host == "localhost") {
        address->s_addr = htonl(INADDR_LOOPBACK);
        return true;
    }
    return inet_pton(AF_INET, host.c_str(), address) == 1;
}

struct ParsedUrl {
    std::string host;
    std::uint16_t port{80};
    std::string path{"/"};
};

bool parse_http_url(const std::string& url, ParsedUrl* parsed) {
    constexpr const char* kScheme = "http://";
    if (url.rfind(kScheme, 0) != 0) {
        return false;
    }
    const std::string rest = url.substr(std::char_traits<char>::length(kScheme));
    const std::size_t slash = rest.find('/');
    std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    parsed->path = slash == std::string::npos ? "/" : rest.substr(slash);
    if (authority.empty()) {
        return false;
    }

    if (authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string::npos) {
            return false;
        }
        parsed->host = authority.substr(1, close - 1);
        if (close + 1 < authority.size() && authority[close + 1] == ':') {
            parsed->port = static_cast<std::uint16_t>(std::stoi(authority.substr(close + 2)));
        }
        return !parsed->host.empty();
    }

    const std::size_t colon = authority.rfind(':');
    if (colon != std::string::npos) {
        parsed->host = authority.substr(0, colon);
        try {
            parsed->port = static_cast<std::uint16_t>(std::stoi(authority.substr(colon + 1)));
        } catch (...) {
            return false;
        }
    } else {
        parsed->host = authority;
    }
    return !parsed->host.empty();
}

std::string port_text(std::uint16_t port) { return std::to_string(port); }

}  // namespace

std::string local_service_url(std::uint16_t port) {
    return "http://127.0.0.1:" + std::to_string(port) + "/";
}

PortProbe probe_port(std::uint16_t port, std::uint32_t timeout_ms) {
    PortProbe result;
    if (!verification::network_allowed()) {
        result.detail = "离线自检禁止网络探测。";
        return result;
    }
    if (port == 0) {
        result.state = PortState::kUnknown;
        result.detail = "实例没有记录端口，无法检测。";
        return result;
    }
    if (!network_runtime().ready) {
        result.state = PortState::kUnknown;
        result.detail = "网络子系统不可用，无法检测端口。";
        return result;
    }

    const SocketHandle handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (handle == kInvalidSocket) {
        result.state = PortState::kUnknown;
        result.detail = "无法创建检测端口所需的网络套接字。";
        return result;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    std::string error;
    const ConnectOutcome outcome = connect_address(
        handle, reinterpret_cast<const sockaddr*>(&address), static_cast<int>(sizeof(address)),
        timeout_ms, &error);
    close_socket(handle);

    switch (outcome) {
        case ConnectOutcome::kConnected:
            result.state = PortState::kInUse;
            result.detail = "端口 " + port_text(port) + " 已被占用。";
            break;
        case ConnectOutcome::kRefused:
            result.state = PortState::kFree;
            result.detail = "端口 " + port_text(port) + " 空闲。";
            break;
        case ConnectOutcome::kFailed:
            result.state = PortState::kUnknown;
            result.detail = "无法确认端口 " + port_text(port) + " 的状态：" + error;
            break;
    }
    return result;
}

ServiceProbe probe_http(const std::string& url, std::uint32_t timeout_ms) {
    ServiceProbe result;
    if (!verification::network_allowed()) {
        result.detail = "离线自检禁止网络探测。";
        return result;
    }
    ParsedUrl parsed;
    if (!parse_http_url(url, &parsed)) {
        result.detail = "服务地址无效：" + url + "。";
        return result;
    }
    if (!network_runtime().ready) {
        result.detail = "网络子系统不可用，无法访问服务。";
        return result;
    }

    in_addr address{};
    if (!parse_ipv4(parsed.host, &address)) {
        result.detail = "无法解析服务地址：" + parsed.host + "。";
        return result;
    }

    const auto started_at = std::chrono::steady_clock::now();
    const auto elapsed_ms = [&started_at]() {
        return static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                  started_at)
                .count());
    };

    const SocketHandle handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (handle == kInvalidSocket) {
        result.detail = "无法创建访问服务所需的网络套接字。";
        return result;
    }

    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_port = htons(parsed.port);
    target.sin_addr = address;

    std::string error;
    const ConnectOutcome outcome = connect_address(
        handle, reinterpret_cast<const sockaddr*>(&target), static_cast<int>(sizeof(target)),
        timeout_ms, &error);
    if (outcome != ConnectOutcome::kConnected) {
        close_socket(handle);
        result.detail = outcome == ConnectOutcome::kRefused
                            ? "服务未在端口上监听。"
                            : "无法连接服务：" + error;
        result.latency_ms = elapsed_ms();
        return result;
    }

    std::string request = "GET " + parsed.path + " HTTP/1.1\r\nHost: " + parsed.host;
    if (parsed.port != 80) {
        request += ":" + port_text(parsed.port);
    }
    request += "\r\nUser-Agent: ST-Sync\r\nAccept: */*\r\nConnection: close\r\n\r\n";

    const auto sent = ::send(handle, request.data(), static_cast<int>(request.size()), 0);
    if (sent <= 0) {
        close_socket(handle);
        result.detail = "无法向服务发送请求（" + describe_socket_error(last_socket_error()) + "）。";
        result.latency_ms = elapsed_ms();
        return result;
    }

    std::string headers;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (headers.size() < kMaxResponseHeaders && headers.find("\r\n\r\n") == std::string::npos) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(handle, &readable);
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            break;
        }
        timeval timeout = timeout_value(static_cast<std::uint32_t>(remaining.count()));
        const int selected = select(static_cast<int>(handle) + 1, &readable, nullptr, nullptr, &timeout);
        if (selected <= 0) {
            break;
        }
        char buffer[1024];
        const int received = ::recv(handle, buffer, static_cast<int>(sizeof(buffer)), 0);
        if (received <= 0) {
            break;
        }
        headers.append(buffer, static_cast<std::size_t>(received));
    }
    close_socket(handle);
    result.latency_ms = elapsed_ms();

    if (headers.rfind("HTTP/", 0) != 0) {
        result.detail = headers.empty() ? "服务没有在限定时间内响应。"
                                        : "服务返回的内容不是有效的 HTTP 响应。";
        return result;
    }

    const std::size_t first_space = headers.find(' ');
    if (first_space == std::string::npos) {
        result.detail = "服务返回的状态行不完整。";
        return result;
    }
    const std::size_t code_end = headers.find_first_not_of("0123456789", first_space + 1);
    const std::string code_text = headers.substr(first_space + 1, code_end - first_space - 1);
    if (code_text.empty()) {
        result.detail = "服务返回的状态行不完整。";
        return result;
    }

    result.reachable = true;
    try {
        result.status_code = std::stoi(code_text);
    } catch (...) {
        result.status_code = 0;
    }
    result.detail = "服务可用（HTTP " + code_text + "）。";
    return result;
}

}  // namespace stsync::desktop
