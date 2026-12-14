module;

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>

#include <atomic>
#include <charconv>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

export module ncm_smtc.cdp.winhttp;

import ncm_smtc.core.types;

namespace ncm_smtc::cdp::detail {

constexpr wchar_t kUserAgent[] = L"ncm-smtc/0.1";
constexpr std::size_t kMaxFrameBytes = 16U * 1024U * 1024U;

auto format_win32_error(std::string_view op, DWORD err) -> std::string {
    return std::format("{} failed (Win32 error {})", op, err);
}

/// Move-only RAII guard for a WinHTTP `HINTERNET` handle.
class WinHttpHandle {
public:
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET handle) noexcept : handle_(handle) {}
    ~WinHttpHandle() {
        reset();
    }

    WinHttpHandle(const WinHttpHandle&) = delete ("WinHttpHandle owns a unique WinHTTP HINTERNET");
    auto operator=(const WinHttpHandle&)
        -> WinHttpHandle& = delete ("WinHttpHandle owns a unique WinHTTP HINTERNET");

    WinHttpHandle(WinHttpHandle&& other) noexcept
        : handle_(std::exchange(other.handle_, nullptr)) {}
    auto operator=(WinHttpHandle&& other) noexcept -> WinHttpHandle& {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    auto get() const noexcept -> HINTERNET {
        return handle_;
    }

    explicit operator bool() const noexcept {
        return handle_ != nullptr;
    }

    auto release() noexcept -> HINTERNET {
        return std::exchange(handle_, nullptr);
    }

    auto reset(HINTERNET next = nullptr) noexcept -> void {
        if (handle_ != nullptr) {
            WinHttpCloseHandle(handle_);
        }
        handle_ = next;
    }

private:
    HINTERNET handle_ = nullptr;
};

} // namespace ncm_smtc::cdp::detail

export namespace ncm_smtc::cdp {

/// Components parsed from a `ws://` or `wss://` endpoint URL.
struct ParsedWsUrl {
    std::string host;
    std::uint16_t port = 80;
    std::string path = "/";
    bool secure = false;
};

/// Parses a `ws://` or `wss://` URL into host, port, path, and TLS flag.
/// e.g. "ws://127.0.0.1:19222/devtools/page/1" -> {"127.0.0.1", 19222, "/devtools/page/1", false}
/// @param url Full WebSocket URL string.
[[nodiscard]] auto parse_ws_url(std::string_view url) -> std::expected<ParsedWsUrl, std::string> {
    ParsedWsUrl out;
    std::string_view rest;
    if (url.starts_with("ws://")) {
        out.secure = false;
        out.port = 80;
        rest = url.substr(5);
    } else if (url.starts_with("wss://")) {
        out.secure = true;
        out.port = 443;
        rest = url.substr(6);
    } else {
        return std::unexpected(std::format("unsupported WebSocket URL scheme: '{}'", url));
    }

    const std::size_t slash = rest.find('/');
    const std::string_view authority =
        slash == std::string_view::npos ? rest : rest.substr(0, slash);
    out.path = slash == std::string_view::npos ? "/" : std::string(rest.substr(slash));

    if (authority.empty()) {
        return std::unexpected("WebSocket URL missing host");
    }

    const std::size_t colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
        out.host = std::string(authority.substr(0, colon));
        const std::string_view port_str = authority.substr(colon + 1);
        std::uint16_t port = 0;
        const auto [ptr, ec] =
            std::from_chars(port_str.data(), port_str.data() + port_str.size(), port);
        if (ec != std::errc{} || ptr != port_str.data() + port_str.size() || port == 0) {
            return std::unexpected(std::format("invalid port in WebSocket URL: '{}'", port_str));
        }
        out.port = port;
    } else {
        out.host = std::string(authority);
    }

    if (out.host.empty()) {
        return std::unexpected("WebSocket URL has empty host");
    }
    return out;
}

/// Performs a synchronous HTTP GET against `http://127.0.0.1:<port><path>` via WinHTTP
/// (proxy bypassed) and returns the response body for 2xx status codes.
/// @param port Localhost TCP port.
/// @param path Request path starting with `/`, e.g. `"/json/list"`.
/// @param timeout_ms Resolve/connect/send/receive timeout in milliseconds.
[[nodiscard]] auto http_get_localhost(std::uint16_t port, std::string_view path,
                                      std::uint32_t timeout_ms = 2000)
    -> std::expected<std::string, std::string> {
    detail::WinHttpHandle session(WinHttpOpen(detail::kUserAgent, WINHTTP_ACCESS_TYPE_NO_PROXY,
                                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        return std::unexpected(detail::format_win32_error("WinHttpOpen", GetLastError()));
    }

    const int timeout = static_cast<int>(timeout_ms);
    WinHttpSetTimeouts(session.get(), timeout, timeout, timeout, timeout);

    detail::WinHttpHandle connection(
        WinHttpConnect(session.get(), L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0));
    if (!connection) {
        return std::unexpected(detail::format_win32_error("WinHttpConnect", GetLastError()));
    }

    const std::wstring wpath = utf8_to_utf16(path);
    detail::WinHttpHandle request(WinHttpOpenRequest(connection.get(), L"GET", wpath.c_str(),
                                                     nullptr, WINHTTP_NO_REFERER,
                                                     WINHTTP_DEFAULT_ACCEPT_TYPES, 0));
    if (!request) {
        return std::unexpected(detail::format_win32_error("WinHttpOpenRequest", GetLastError()));
    }

    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        return std::unexpected(detail::format_win32_error("WinHttpSendRequest", GetLastError()));
    }

    if (!WinHttpReceiveResponse(request.get(), nullptr)) {
        return std::unexpected(
            detail::format_win32_error("WinHttpReceiveResponse", GetLastError()));
    }

    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &status_size,
                             WINHTTP_NO_HEADER_INDEX)) {
        return std::unexpected(detail::format_win32_error("WinHttpQueryHeaders", GetLastError()));
    }
    if (status_code < 200 || status_code >= 300) {
        return std::unexpected(std::format("HTTP GET {} returned status {}", path, status_code));
    }

    std::string body;
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.get(), &available)) {
            return std::unexpected(
                detail::format_win32_error("WinHttpQueryDataAvailable", GetLastError()));
        }
        if (available == 0) {
            break;
        }
        const std::size_t old_size = body.size();
        body.resize(old_size + available);
        DWORD bytes_read = 0;
        if (!WinHttpReadData(request.get(), body.data() + old_size, available, &bytes_read)) {
            return std::unexpected(detail::format_win32_error("WinHttpReadData", GetLastError()));
        }
        body.resize(old_size + bytes_read);
    }

    return body;
}

/// Synchronous WinHTTP RFC 6455 WebSocket client with thread-safe `send_text` and atomic `close`
/// capable of unblocking an active `receive_text` call on shutdown.
class WebSocketClient {
public:
    WebSocketClient() = default;
    ~WebSocketClient() {
        close();
    }

    WebSocketClient(const WebSocketClient&) = delete ("WebSocketClient owns a live socket session");
    auto operator=(const WebSocketClient&)
        -> WebSocketClient& = delete ("WebSocketClient owns a live socket session");

    WebSocketClient(WebSocketClient&&) = delete ("WebSocketClient has an immobile mutex");
    auto operator=(WebSocketClient&&)
        -> WebSocketClient& = delete ("WebSocketClient has an immobile mutex");

    /// Connects and completes the HTTP-to-WebSocket upgrade handshake for `ws_url`.
    /// @param ws_url Target `ws://` or `wss://` endpoint.
    /// @param handshake_timeout_ms Timeout for initial HTTP upgrade in milliseconds.
    [[nodiscard]] static auto connect(std::string_view ws_url,
                                      std::uint32_t handshake_timeout_ms = 3000)
        -> std::expected<std::unique_ptr<WebSocketClient>, std::string> {
        auto parsed = parse_ws_url(ws_url);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }

        detail::WinHttpHandle session(WinHttpOpen(detail::kUserAgent, WINHTTP_ACCESS_TYPE_NO_PROXY,
                                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
                                                  0));
        if (!session) {
            return std::unexpected(detail::format_win32_error("WinHttpOpen", GetLastError()));
        }

        const int timeout = static_cast<int>(handshake_timeout_ms);
        WinHttpSetTimeouts(session.get(), timeout, timeout, timeout, timeout);

        const std::wstring whost = utf8_to_utf16(parsed->host);
        detail::WinHttpHandle connection(WinHttpConnect(
            session.get(), whost.c_str(), static_cast<INTERNET_PORT>(parsed->port), 0));
        if (!connection) {
            return std::unexpected(detail::format_win32_error("WinHttpConnect", GetLastError()));
        }

        const std::wstring wpath = utf8_to_utf16(parsed->path);
        const DWORD flags = parsed->secure ? WINHTTP_FLAG_SECURE : 0;
        detail::WinHttpHandle request(WinHttpOpenRequest(connection.get(), L"GET", wpath.c_str(),
                                                         nullptr, WINHTTP_NO_REFERER,
                                                         WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
        if (!request) {
            return std::unexpected(
                detail::format_win32_error("WinHttpOpenRequest", GetLastError()));
        }

        if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
            return std::unexpected(
                detail::format_win32_error("WinHttpSetOption(UPGRADE)", GetLastError()));
        }

        // NOTE: WinHTTP's default 30 s WebSocket keepalive sends unsolicited PING frames that
        // Chromium 91's CEF DevTools server resets with Win32 error 12030 whenever the page is
        // idle (e.g. paused). Disable keepalive (INFINITE, falling back to ~24.8 days) before
        // completing the upgrade.
        DWORD keepalive_ms = INFINITE;
        if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_WEB_SOCKET_KEEPALIVE_INTERVAL,
                              &keepalive_ms, sizeof(keepalive_ms))) {
            keepalive_ms = 0x7FFFFFFF;
            WinHttpSetOption(request.get(), WINHTTP_OPTION_WEB_SOCKET_KEEPALIVE_INTERVAL,
                             &keepalive_ms, sizeof(keepalive_ms));
        }

        if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
            return std::unexpected(
                detail::format_win32_error("WinHttpSendRequest", GetLastError()));
        }

        if (!WinHttpReceiveResponse(request.get(), nullptr)) {
            return std::unexpected(
                detail::format_win32_error("WinHttpReceiveResponse", GetLastError()));
        }

        HINTERNET ws = WinHttpWebSocketCompleteUpgrade(request.get(), 0);
        if (ws == nullptr) {
            return std::unexpected(
                detail::format_win32_error("WinHttpWebSocketCompleteUpgrade", GetLastError()));
        }

        // NOTE: A finite WinHTTP receive timeout invalidates the WebSocket handle when it fires,
        // so upgraded sockets use infinite timeout and rely on close() to cancel reads on exit.
        DWORD infinite_timeout = 0;
        WinHttpSetOption(ws, WINHTTP_OPTION_RECEIVE_TIMEOUT, &infinite_timeout,
                         sizeof(infinite_timeout));
        WinHttpSetOption(ws, WINHTTP_OPTION_WEB_SOCKET_KEEPALIVE_INTERVAL, &keepalive_ms,
                         sizeof(keepalive_ms));

        auto client = std::unique_ptr<WebSocketClient>(new WebSocketClient());
        client->session_ = std::move(session);
        client->connection_ = std::move(connection);
        client->ws_.store(ws, std::memory_order_release);
        return client;
    }

    /// Sends a single UTF-8 text WebSocket message (serialized across concurrent callers).
    /// @param payload UTF-8 message body to transmit.
    [[nodiscard]] auto send_text(std::string_view payload) -> std::expected<void, std::string> {
        std::scoped_lock _(send_mutex_);
        HINTERNET handle = ws_.load(std::memory_order_acquire);
        if (handle == nullptr) {
            return std::unexpected("WebSocket is closed");
        }

        const DWORD err =
            WinHttpWebSocketSend(handle, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                 payload.empty() ? nullptr : const_cast<char*>(payload.data()),
                                 static_cast<DWORD>(payload.size()));
        if (err != NO_ERROR) {
            return std::unexpected(detail::format_win32_error("WinHttpWebSocketSend", err));
        }
        return {};
    }

    /// Blocks until a complete WebSocket message arrives, reassembling fragmented 8 KiB chunks
    /// until WinHTTP reports a terminal message buffer type (capped at 16 MiB).
    [[nodiscard]] auto receive_text() -> std::expected<std::string, std::string> {
        std::string message;
        std::vector<char> chunk(8192);

        for (;;) {
            HINTERNET handle = ws_.load(std::memory_order_acquire);
            if (handle == nullptr) {
                return std::unexpected("WebSocket closed");
            }

            DWORD bytes_read = 0;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE buf_type{};
            const DWORD err = WinHttpWebSocketReceive(
                handle, chunk.data(), static_cast<DWORD>(chunk.size()), &bytes_read, &buf_type);
            if (err != NO_ERROR) {
                return std::unexpected(detail::format_win32_error("WinHttpWebSocketReceive", err));
            }

            if (buf_type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
                return std::unexpected("WebSocket closed by peer");
            }

            if (message.size() + bytes_read > detail::kMaxFrameBytes) {
                return std::unexpected("WebSocket frame exceeded safety limit");
            }

            if (bytes_read > 0) {
                message.append(chunk.data(), bytes_read);
            }

            if (buf_type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
                buf_type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
                return message;
            }
        }
    }

    /// Closes the underlying WebSocket handle at most once, cancelling any blocked `receive_text`.
    auto close() noexcept -> void {
        HINTERNET handle = ws_.exchange(nullptr, std::memory_order_acq_rel);
        if (handle != nullptr) {
            WinHttpCloseHandle(handle);
        }
    }

private:
    detail::WinHttpHandle session_;
    detail::WinHttpHandle connection_;
    std::atomic<HINTERNET> ws_{nullptr};
    std::mutex send_mutex_;
};

} // namespace ncm_smtc::cdp
