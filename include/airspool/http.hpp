#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace airspool {

using HttpHeaders = std::vector<std::pair<std::string, std::string>>;

struct HttpRequestHead {
    std::string method;
    std::string target;
    std::string version;
    HttpHeaders headers;
};

class BodyReader {
public:
    virtual ~BodyReader() = default;
    virtual std::size_t read(std::uint8_t* buffer, std::size_t size) = 0;
};

struct HttpResponse {
    int status{200};
    std::string reason{"OK"};
    HttpHeaders headers;
    std::vector<std::uint8_t> body;
};

using HttpHandler =
    std::function<HttpResponse(const HttpRequestHead&, BodyReader&)>;

class HttpServer final {
public:
    HttpServer();
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    void start(
        const std::string& address,
        std::uint16_t port,
        HttpHandler handler);
    void stop() noexcept;

    [[nodiscard]] bool running() const noexcept;
    [[nodiscard]] std::uint16_t port() const noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] const std::string* find_header(
    const HttpHeaders& headers,
    const std::string& name) noexcept;

}  // namespace airspool
