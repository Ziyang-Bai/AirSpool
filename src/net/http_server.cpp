#include <airspool/http.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace airspool {
namespace {

constexpr std::size_t kMaximumRequestLine = 8 * 1024;
constexpr std::size_t kMaximumHeaders = 64 * 1024;
constexpr std::uint64_t kMaximumBody = 512ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaximumQueue = 64;
constexpr DWORD kSocketTimeoutMs = 30000;

class HttpError final : public std::runtime_error {
public:
    HttpError(int status, std::string reason, const std::string& message)
        : std::runtime_error(message),
          status_(status),
          reason_(std::move(reason)) {}

    int status() const noexcept { return status_; }
    const std::string& reason() const noexcept { return reason_; }

private:
    int status_;
    std::string reason_;
};

class WinsockLifetime final {
public:
    WinsockLifetime() {
        WSADATA data{};
        const int result = WSAStartup(MAKEWORD(2, 2), &data);
        if (result != 0) {
            throw std::system_error(result, std::system_category(), "WSAStartup");
        }
    }
    ~WinsockLifetime() { WSACleanup(); }
};

void ensure_winsock() {
    static WinsockLifetime lifetime;
    static_cast<void>(lifetime);
}

std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::string trim_ascii(const std::string& value) {
    const auto is_space = [](unsigned char c) { return c == ' ' || c == '\t'; };
    const auto first = std::find_if_not(value.begin(), value.end(), is_space);
    const auto last = std::find_if_not(value.rbegin(), value.rend(), is_space).base();
    return first >= last ? std::string{} : std::string(first, last);
}

bool valid_token(const std::string& value) {
    if (value.empty()) {
        return false;
    }
    const std::string separators = "()<>@,;:\\\"/[]?={} \t";
    return std::all_of(value.begin(), value.end(), [&separators](unsigned char c) {
        return c > 31 && c < 127 && separators.find(static_cast<char>(c)) ==
                                           std::string::npos;
    });
}

void send_all(SOCKET socket, const std::uint8_t* data, std::size_t size) {
    std::size_t offset = 0;
    while (offset < size) {
        const int amount = send(
            socket,
            reinterpret_cast<const char*>(data + offset),
            static_cast<int>(std::min<std::size_t>(
                size - offset,
                static_cast<std::size_t>(std::numeric_limits<int>::max()))),
            0);
        if (amount == SOCKET_ERROR || amount == 0) {
            throw std::system_error(
                WSAGetLastError(), std::system_category(), "send");
        }
        offset += static_cast<std::size_t>(amount);
    }
}

void send_all(SOCKET socket, const std::string& data) {
    send_all(
        socket,
        reinterpret_cast<const std::uint8_t*>(data.data()),
        data.size());
}

class SocketStream final {
public:
    explicit SocketStream(SOCKET socket) : socket_(socket) {}

    std::size_t read(std::uint8_t* output, std::size_t size) {
        std::size_t copied = 0;
        while (copied < size) {
            if (position_ < buffer_.size()) {
                const std::size_t available = buffer_.size() - position_;
                const std::size_t amount = std::min(size - copied, available);
                std::copy_n(
                    buffer_.data() + position_, amount, output + copied);
                position_ += amount;
                copied += amount;
                if (position_ == buffer_.size()) {
                    buffer_.clear();
                    position_ = 0;
                }
                continue;
            }

            std::uint8_t incoming[8192];
            const int received = recv(
                socket_, reinterpret_cast<char*>(incoming), sizeof(incoming), 0);
            if (received == 0) {
                break;
            }
            if (received == SOCKET_ERROR) {
                const int error = WSAGetLastError();
                if (error == WSAETIMEDOUT) {
                    throw HttpError(408, "Request Timeout", "socket receive timeout");
                }
                throw std::system_error(
                    error, std::system_category(), "recv");
            }
            buffer_.assign(incoming, incoming + received);
        }
        return copied;
    }

    std::string read_line(std::size_t maximum) {
        std::string line;
        line.reserve(128);
        bool saw_carriage_return = false;
        while (line.size() <= maximum) {
            std::uint8_t byte = 0;
            if (read(&byte, 1) != 1) {
                throw HttpError(400, "Bad Request", "unexpected EOF in line");
            }
            if (saw_carriage_return) {
                if (byte != '\n') {
                    throw HttpError(400, "Bad Request", "line is not CRLF terminated");
                }
                return line;
            }
            if (byte == '\r') {
                saw_carriage_return = true;
            } else if (byte == '\n') {
                throw HttpError(400, "Bad Request", "bare LF is not allowed");
            } else {
                line.push_back(static_cast<char>(byte));
            }
        }
        throw HttpError(431, "Request Header Fields Too Large", "line limit exceeded");
    }

private:
    SOCKET socket_;
    std::vector<std::uint8_t> buffer_;
    std::size_t position_{0};
};

class SocketBodyReader final : public BodyReader {
public:
    enum class Mode { none, content_length, chunked };

    SocketBodyReader(
        SocketStream& stream,
        Mode mode,
        std::uint64_t content_length)
        : stream_(stream), mode_(mode), remaining_(content_length) {}

    std::size_t read(std::uint8_t* output, std::size_t size) override {
        if (size == 0 || finished_) {
            return 0;
        }
        if (mode_ == Mode::none) {
            finished_ = true;
            return 0;
        }
        if (mode_ == Mode::content_length) {
            if (remaining_ == 0) {
                finished_ = true;
                return 0;
            }
            const std::size_t requested = static_cast<std::size_t>(
                std::min<std::uint64_t>(remaining_, size));
            const std::size_t copied = stream_.read(output, requested);
            if (copied != requested) {
                throw HttpError(400, "Bad Request", "premature EOF in request body");
            }
            remaining_ -= copied;
            total_ += copied;
            if (remaining_ == 0) {
                finished_ = true;
            }
            return copied;
        }

        std::size_t copied = 0;
        while (copied < size && !finished_) {
            if (chunk_remaining_ == 0) {
                if (chunk_needs_crlf_) {
                    const std::string delimiter = stream_.read_line(0);
                    if (!delimiter.empty()) {
                        throw HttpError(400, "Bad Request", "invalid chunk terminator");
                    }
                    chunk_needs_crlf_ = false;
                }
                const std::string size_line = stream_.read_line(8192);
                const std::size_t semicolon = size_line.find(';');
                const std::string size_text = trim_ascii(
                    size_line.substr(0, semicolon));
                if (size_text.empty()) {
                    throw HttpError(400, "Bad Request", "empty chunk size");
                }
                std::uint64_t chunk_size = 0;
                for (const unsigned char character : size_text) {
                    unsigned value = 0;
                    if (character >= '0' && character <= '9') {
                        value = character - '0';
                    } else if (character >= 'a' && character <= 'f') {
                        value = character - 'a' + 10;
                    } else if (character >= 'A' && character <= 'F') {
                        value = character - 'A' + 10;
                    } else {
                        throw HttpError(400, "Bad Request", "invalid chunk size");
                    }
                    if (chunk_size >
                        (std::numeric_limits<std::uint64_t>::max() - value) / 16) {
                        throw HttpError(413, "Payload Too Large", "chunk size overflow");
                    }
                    chunk_size = chunk_size * 16 + value;
                }
                if (chunk_size > kMaximumBody - total_) {
                    throw HttpError(413, "Payload Too Large", "body limit exceeded");
                }
                if (chunk_size == 0) {
                    std::size_t trailer_bytes = 0;
                    for (;;) {
                        const std::string trailer = stream_.read_line(8192);
                        trailer_bytes += trailer.size() + 2;
                        if (trailer_bytes > kMaximumHeaders) {
                            throw HttpError(
                                431,
                                "Request Header Fields Too Large",
                                "trailer limit exceeded");
                        }
                        if (trailer.empty()) {
                            break;
                        }
                        if (trailer.front() == ' ' || trailer.front() == '\t' ||
                            trailer.find(':') == std::string::npos) {
                            throw HttpError(400, "Bad Request", "malformed trailer");
                        }
                    }
                    finished_ = true;
                    break;
                }
                chunk_remaining_ = chunk_size;
            }

            const std::size_t requested = static_cast<std::size_t>(
                std::min<std::uint64_t>(chunk_remaining_, size - copied));
            const std::size_t amount = stream_.read(output + copied, requested);
            if (amount != requested) {
                throw HttpError(400, "Bad Request", "premature EOF in chunk");
            }
            copied += amount;
            total_ += amount;
            chunk_remaining_ -= amount;
            if (chunk_remaining_ == 0) {
                chunk_needs_crlf_ = true;
            }
        }
        return copied;
    }

private:
    SocketStream& stream_;
    Mode mode_;
    std::uint64_t remaining_{0};
    std::uint64_t total_{0};
    std::uint64_t chunk_remaining_{0};
    bool chunk_needs_crlf_{false};
    bool finished_{false};
};

struct ParsedRequest {
    HttpRequestHead head;
    SocketBodyReader::Mode body_mode{SocketBodyReader::Mode::none};
    std::uint64_t content_length{0};
    bool expect_continue{false};
};

ParsedRequest parse_request(SocketStream& stream) {
    ParsedRequest request;
    const std::string request_line = stream.read_line(kMaximumRequestLine);
    const std::size_t first_space = request_line.find(' ');
    const std::size_t second_space =
        first_space == std::string::npos
            ? std::string::npos
            : request_line.find(' ', first_space + 1);
    if (first_space == std::string::npos || second_space == std::string::npos ||
        request_line.find(' ', second_space + 1) != std::string::npos) {
        throw HttpError(400, "Bad Request", "malformed request line");
    }
    request.head.method = request_line.substr(0, first_space);
    request.head.target =
        request_line.substr(first_space + 1, second_space - first_space - 1);
    request.head.version = request_line.substr(second_space + 1);
    if (!valid_token(request.head.method) || request.head.target.empty() ||
        request.head.version != "HTTP/1.1") {
        throw HttpError(400, "Bad Request", "unsupported request line");
    }

    std::size_t header_bytes = request_line.size() + 2;
    std::vector<std::string> content_lengths;
    std::vector<std::string> transfer_encodings;
    std::vector<std::string> expectations;
    for (;;) {
        const std::string line = stream.read_line(8192);
        header_bytes += line.size() + 2;
        if (header_bytes > kMaximumHeaders) {
            throw HttpError(
                431, "Request Header Fields Too Large", "header limit exceeded");
        }
        if (line.empty()) {
            break;
        }
        if (line.front() == ' ' || line.front() == '\t') {
            throw HttpError(400, "Bad Request", "folded headers are not allowed");
        }
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) {
            throw HttpError(400, "Bad Request", "malformed header");
        }
        const std::string name = line.substr(0, colon);
        const std::string value = trim_ascii(line.substr(colon + 1));
        if (!valid_token(name)) {
            throw HttpError(400, "Bad Request", "invalid header name");
        }
        request.head.headers.emplace_back(name, value);
        const std::string lower_name = lower_ascii(name);
        if (lower_name == "content-length") {
            content_lengths.push_back(value);
        } else if (lower_name == "transfer-encoding") {
            transfer_encodings.push_back(value);
        } else if (lower_name == "expect") {
            expectations.push_back(value);
        }
    }

    if (!content_lengths.empty() && !transfer_encodings.empty()) {
        throw HttpError(400, "Bad Request", "conflicting body framing");
    }
    if (!content_lengths.empty()) {
        const std::string& canonical = content_lengths.front();
        if (std::any_of(
                content_lengths.begin(),
                content_lengths.end(),
                [&canonical](const std::string& value) {
                    return value != canonical;
                })) {
            throw HttpError(400, "Bad Request", "inconsistent Content-Length");
        }
        if (canonical.empty() ||
            !std::all_of(canonical.begin(), canonical.end(), [](char c) {
                return c >= '0' && c <= '9';
            })) {
            throw HttpError(400, "Bad Request", "invalid Content-Length");
        }
        try {
            request.content_length = std::stoull(canonical);
        } catch (const std::exception&) {
            throw HttpError(413, "Payload Too Large", "Content-Length overflow");
        }
        if (request.content_length > kMaximumBody) {
            throw HttpError(413, "Payload Too Large", "body limit exceeded");
        }
        request.body_mode = SocketBodyReader::Mode::content_length;
    } else if (!transfer_encodings.empty()) {
        if (transfer_encodings.size() != 1 ||
            lower_ascii(trim_ascii(transfer_encodings.front())) != "chunked") {
            throw HttpError(400, "Bad Request", "unsupported Transfer-Encoding");
        }
        request.body_mode = SocketBodyReader::Mode::chunked;
    }

    if (!expectations.empty()) {
        if (expectations.size() != 1 ||
            lower_ascii(trim_ascii(expectations.front())) != "100-continue") {
            throw HttpError(417, "Expectation Failed", "unsupported expectation");
        }
        request.expect_continue = true;
    }
    return request;
}

void send_response(SOCKET socket, HttpResponse response) {
    if (response.reason.empty()) {
        response.reason = "OK";
    }
    std::string header = "HTTP/1.1 " + std::to_string(response.status) + " " +
        response.reason + "\r\n";
    for (const auto& item : response.headers) {
        const std::string lower_name = lower_ascii(item.first);
        if (lower_name == "content-length" || lower_name == "connection" ||
            !valid_token(item.first) || item.second.find('\r') != std::string::npos ||
            item.second.find('\n') != std::string::npos) {
            continue;
        }
        header.append(item.first).append(": ").append(item.second).append("\r\n");
    }
    header.append("Content-Length: ")
        .append(std::to_string(response.body.size()))
        .append("\r\nConnection: close\r\n\r\n");
    send_all(socket, header);
    if (!response.body.empty()) {
        send_all(socket, response.body.data(), response.body.size());
    }
}

void send_error(SOCKET socket, int status, const std::string& reason) noexcept {
    try {
        HttpResponse response;
        response.status = status;
        response.reason = reason;
        response.headers.emplace_back("Content-Type", "text/plain; charset=utf-8");
        const std::string body = std::to_string(status) + " " + reason + "\n";
        response.body.assign(body.begin(), body.end());
        send_response(socket, std::move(response));
    } catch (...) {
    }
}

}  // namespace

class HttpServer::Impl final {
public:
    ~Impl() { stop(); }

    void start(
        const std::string& address,
        std::uint16_t requested_port,
        HttpHandler new_handler) {
        ensure_winsock();
        if (!new_handler) {
            throw std::invalid_argument("HTTP handler is empty");
        }
        std::unique_lock<std::mutex> lock(mutex_);
        if (running_) {
            throw std::logic_error("HTTP server is already running");
        }

        const bool dual_stack_wildcard =
            address == "0.0.0.0" || address == "::";
        const int family = dual_stack_wildcard ? AF_INET6 : AF_INET;
        SOCKET listener = socket(family, SOCK_STREAM, IPPROTO_TCP);
        if (listener == INVALID_SOCKET) {
            throw std::system_error(
                WSAGetLastError(), std::system_category(), "socket");
        }
        BOOL reuse = TRUE;
        setsockopt(
            listener,
            SOL_SOCKET,
            SO_REUSEADDR,
            reinterpret_cast<const char*>(&reuse),
            sizeof(reuse));
        if (dual_stack_wildcard) {
            DWORD ipv6_only = FALSE;
            if (setsockopt(
                    listener,
                    IPPROTO_IPV6,
                    IPV6_V6ONLY,
                    reinterpret_cast<const char*>(&ipv6_only),
                    sizeof(ipv6_only)) == SOCKET_ERROR) {
                const int error = WSAGetLastError();
                closesocket(listener);
                throw std::system_error(
                    error, std::system_category(), "setsockopt(IPV6_V6ONLY)");
            }
        }

        sockaddr_storage endpoint{};
        int endpoint_size = 0;
        if (dual_stack_wildcard) {
            auto* ipv6 = reinterpret_cast<sockaddr_in6*>(&endpoint);
            ipv6->sin6_family = AF_INET6;
            ipv6->sin6_port = htons(requested_port);
            ipv6->sin6_addr = in6addr_any;
            endpoint_size = sizeof(*ipv6);
        } else {
            auto* ipv4 = reinterpret_cast<sockaddr_in*>(&endpoint);
            ipv4->sin_family = AF_INET;
            ipv4->sin_port = htons(requested_port);
            if (InetPtonA(
                    AF_INET, address.c_str(), &ipv4->sin_addr) != 1) {
                closesocket(listener);
                throw std::invalid_argument("invalid IPv4 listen address");
            }
            endpoint_size = sizeof(*ipv4);
        }
        if (bind(
                listener,
                reinterpret_cast<const sockaddr*>(&endpoint),
                endpoint_size) == SOCKET_ERROR ||
            listen(listener, SOMAXCONN) == SOCKET_ERROR) {
            const int error = WSAGetLastError();
            closesocket(listener);
            throw std::system_error(error, std::system_category(), "bind/listen");
        }
        endpoint_size = sizeof(endpoint);
        if (getsockname(
                listener,
                reinterpret_cast<sockaddr*>(&endpoint),
                &endpoint_size) == SOCKET_ERROR) {
            const int error = WSAGetLastError();
            closesocket(listener);
            throw std::system_error(error, std::system_category(), "getsockname");
        }

        listener_ = listener;
        port_ = ntohs(
            dual_stack_wildcard
                ? reinterpret_cast<const sockaddr_in6*>(&endpoint)->sin6_port
                : reinterpret_cast<const sockaddr_in*>(&endpoint)->sin_port);
        handler_ = std::move(new_handler);
        stopping_ = false;
        running_ = true;
        const unsigned concurrency = std::thread::hardware_concurrency();
        const unsigned worker_count =
            std::min(std::max(concurrency, 2U), 8U);
        lock.unlock();
        try {
            for (unsigned index = 0; index < worker_count; ++index) {
                workers_.emplace_back([this]() { worker_loop(); });
            }
            accept_thread_ = std::thread([this]() { accept_loop(); });
        } catch (...) {
            stop();
            throw;
        }
    }

    void stop() noexcept {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!running_ && !stopping_) {
                return;
            }
            stopping_ = true;
            running_ = false;
            if (listener_ != INVALID_SOCKET) {
                closesocket(listener_);
                listener_ = INVALID_SOCKET;
            }
            for (SOCKET socket : queue_) {
                closesocket(socket);
            }
            queue_.clear();
            for (SOCKET socket : active_) {
                shutdown(socket, SD_BOTH);
            }
            condition_.notify_all();
        }
        if (accept_thread_.joinable()) {
            accept_thread_.join();
        }
        for (std::thread& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        workers_.clear();
        std::lock_guard<std::mutex> lock(mutex_);
        active_.clear();
        handler_ = {};
        stopping_ = false;
        port_ = 0;
    }

    bool running() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return running_;
    }

    std::uint16_t port() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return port_;
    }

private:
    void accept_loop() noexcept {
        for (;;) {
            SOCKET client = accept(listener_, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                std::lock_guard<std::mutex> lock(mutex_);
                if (stopping_) {
                    return;
                }
                continue;
            }
            setsockopt(
                client,
                SOL_SOCKET,
                SO_RCVTIMEO,
                reinterpret_cast<const char*>(&kSocketTimeoutMs),
                sizeof(kSocketTimeoutMs));
            setsockopt(
                client,
                SOL_SOCKET,
                SO_SNDTIMEO,
                reinterpret_cast<const char*>(&kSocketTimeoutMs),
                sizeof(kSocketTimeoutMs));

            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || queue_.size() >= kMaximumQueue) {
                closesocket(client);
            } else {
                queue_.push_back(client);
                condition_.notify_one();
            }
        }
    }

    void worker_loop() noexcept {
        for (;;) {
            SOCKET client = INVALID_SOCKET;
            HttpHandler handler;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                condition_.wait(lock, [this]() {
                    return stopping_ || !queue_.empty();
                });
                if (stopping_ && queue_.empty()) {
                    return;
                }
                client = queue_.front();
                queue_.pop_front();
                active_.insert(client);
                handler = handler_;
            }
            handle_client(client, handler);
            closesocket(client);
            std::lock_guard<std::mutex> lock(mutex_);
            active_.erase(client);
        }
    }

    static void handle_client(SOCKET client, const HttpHandler& handler) noexcept {
        try {
            SocketStream stream(client);
            ParsedRequest request = parse_request(stream);
            if (request.head.method != "GET" && request.head.method != "POST") {
                HttpResponse response;
                response.status = 405;
                response.reason = "Method Not Allowed";
                response.headers.emplace_back("Allow", "GET, POST");
                send_response(client, std::move(response));
                return;
            }
            if (request.expect_continue) {
                send_all(client, "HTTP/1.1 100 Continue\r\n\r\n");
            }
            SocketBodyReader body(
                stream, request.body_mode, request.content_length);
            send_response(client, handler(request.head, body));
        } catch (const HttpError& error) {
            send_error(client, error.status(), error.reason());
        } catch (const std::exception&) {
            send_error(client, 500, "Internal Server Error");
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    SOCKET listener_{INVALID_SOCKET};
    std::uint16_t port_{0};
    HttpHandler handler_;
    std::deque<SOCKET> queue_;
    std::unordered_set<SOCKET> active_;
    std::thread accept_thread_;
    std::vector<std::thread> workers_;
    bool running_{false};
    bool stopping_{false};
};

HttpServer::HttpServer() : impl_(std::make_unique<Impl>()) {}
HttpServer::~HttpServer() = default;

void HttpServer::start(
    const std::string& address,
    std::uint16_t port,
    HttpHandler handler) {
    impl_->start(address, port, std::move(handler));
}

void HttpServer::stop() noexcept {
    impl_->stop();
}

bool HttpServer::running() const noexcept {
    return impl_->running();
}

std::uint16_t HttpServer::port() const noexcept {
    return impl_->port();
}

const std::string* find_header(
    const HttpHeaders& headers,
    const std::string& name) noexcept {
    const std::string lower_name = lower_ascii(name);
    for (const auto& header : headers) {
        if (lower_ascii(header.first) == lower_name) {
            return &header.second;
        }
    }
    return nullptr;
}

}  // namespace airspool
