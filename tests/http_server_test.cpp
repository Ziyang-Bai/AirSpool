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

#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void send_all(SOCKET socket, const std::string& data) {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const int sent = send(
            socket,
            data.data() + offset,
            static_cast<int>(data.size() - offset),
            0);
        if (sent <= 0) {
            throw std::runtime_error("client send failed");
        }
        offset += static_cast<std::size_t>(sent);
    }
}

SOCKET connect_to(std::uint16_t port) {
    SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket == INVALID_SOCKET) {
        throw std::runtime_error("client socket failed");
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    InetPtonA(AF_INET, "127.0.0.1", &address.sin_addr);
    if (connect(
            socket,
            reinterpret_cast<const sockaddr*>(&address),
            sizeof(address)) == SOCKET_ERROR) {
        closesocket(socket);
        throw std::runtime_error("client connect failed");
    }
    return socket;
}

SOCKET connect_to_ipv6(std::uint16_t port) {
    SOCKET socket = ::socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    if (socket == INVALID_SOCKET) {
        throw std::runtime_error("IPv6 client socket failed");
    }
    sockaddr_in6 address{};
    address.sin6_family = AF_INET6;
    address.sin6_port = htons(port);
    InetPtonA(AF_INET6, "::1", &address.sin6_addr);
    if (connect(
            socket,
            reinterpret_cast<const sockaddr*>(&address),
            sizeof(address)) == SOCKET_ERROR) {
        closesocket(socket);
        throw std::runtime_error("IPv6 client connect failed");
    }
    return socket;
}

std::string receive_to_close(SOCKET socket) {
    std::string response;
    std::array<char, 4096> buffer{};
    for (;;) {
        const int received =
            recv(socket, buffer.data(), static_cast<int>(buffer.size()), 0);
        if (received == 0) {
            break;
        }
        if (received == SOCKET_ERROR) {
            throw std::runtime_error("client receive failed");
        }
        response.append(buffer.data(), static_cast<std::size_t>(received));
    }
    return response;
}

std::string transact(
    std::uint16_t port,
    const std::vector<std::string>& fragments) {
    SOCKET socket = connect_to(port);
    for (const std::string& fragment : fragments) {
        send_all(socket, fragment);
    }
    shutdown(socket, SD_SEND);
    const std::string response = receive_to_close(socket);
    closesocket(socket);
    return response;
}

std::string transact_ipv6(
    std::uint16_t port,
    const std::string& request) {
    SOCKET socket = connect_to_ipv6(port);
    send_all(socket, request);
    shutdown(socket, SD_SEND);
    const std::string response = receive_to_close(socket);
    closesocket(socket);
    return response;
}

bool contains(const std::string& text, const std::string& value) {
    return text.find(value) != std::string::npos;
}

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

}  // namespace

int main() {
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        return fail("client WSAStartup failed");
    }

    try {
        airspool::HttpServer server;
        server.start(
            "127.0.0.1",
            0,
            [](const airspool::HttpRequestHead& request,
               airspool::BodyReader& body) {
                std::size_t body_size = 0;
                std::array<std::uint8_t, 3> bytes{};
                for (;;) {
                    const std::size_t amount = body.read(bytes.data(), bytes.size());
                    if (amount == 0) {
                        break;
                    }
                    body_size += amount;
                }
                airspool::HttpResponse response;
                response.headers.emplace_back(
                    "Content-Type", "text/plain; charset=utf-8");
                const std::string output =
                    request.method + " " + request.target + " " +
                    std::to_string(body_size) + "\n";
                response.body.assign(output.begin(), output.end());
                return response;
            });

        const std::uint16_t port = server.port();
        const std::string get = transact(
            port,
            {"GET / HTTP/1.1\r\nHo", "st: localhost\r\n\r\n"});
        if (!contains(get, "200 OK") || !contains(get, "GET / 0\n")) {
            return fail("fragmented GET failed");
        }

        const std::string content_length = transact(
            port,
            {"POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5\r\n\r\nhe",
             "llo"});
        if (!contains(content_length, "POST /length 5\n")) {
            return fail("Content-Length body failed");
        }

        SOCKET expect_socket = connect_to(port);
        send_all(
            expect_socket,
            "POST /expect HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4\r\nExpect: 100-continue\r\n\r\n");
        std::array<char, 64> interim_buffer{};
        const int interim_size = recv(
            expect_socket,
            interim_buffer.data(),
            static_cast<int>(interim_buffer.size()),
            0);
        const std::string interim(
            interim_buffer.data(),
            interim_size > 0 ? static_cast<std::size_t>(interim_size) : 0);
        if (!contains(interim, "100 Continue")) {
            return fail("100 Continue was not sent");
        }
        send_all(expect_socket, "data");
        shutdown(expect_socket, SD_SEND);
        const std::string expect_response = receive_to_close(expect_socket);
        closesocket(expect_socket);
        if (!contains(expect_response, "POST /expect 4\n")) {
            return fail("Expect request body failed");
        }

        const std::string chunked = transact(
            port,
            {"POST /chunked HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n",
             "3;name=value\r\nabc\r\n2\r\nde\r\n0\r\nX-Test: yes\r\n\r\n"});
        if (!contains(chunked, "POST /chunked 5\n")) {
            return fail("chunked body failed");
        }

        const std::string conflict = transact(
            port,
            {"POST / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n"});
        if (!contains(conflict, "400 Bad Request")) {
            return fail("framing conflict was accepted");
        }

        const std::string method = transact(
            port,
            {"PUT / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n"});
        if (!contains(method, "405 Method Not Allowed") ||
            !contains(method, "Allow: GET, POST")) {
            return fail("unsupported method response failed");
        }

        server.stop();
        server.start(
            "0.0.0.0",
            0,
            [](const airspool::HttpRequestHead&, airspool::BodyReader&) {
                airspool::HttpResponse response;
                const std::string body = "dual-stack\n";
                response.body.assign(body.begin(), body.end());
                return response;
            });
        const std::uint16_t dual_stack_port = server.port();
        const std::string ipv4_response = transact(
            dual_stack_port,
            {"GET / HTTP/1.1\r\nHost: localhost\r\n\r\n"});
        const std::string ipv6_response = transact_ipv6(
            dual_stack_port,
            "GET / HTTP/1.1\r\nHost: [::1]\r\n\r\n");
        if (!contains(ipv4_response, "dual-stack\n") ||
            !contains(ipv6_response, "dual-stack\n")) {
            return fail("dual-stack wildcard listener failed");
        }
        server.stop();
        for (int iteration = 0; iteration < 3; ++iteration) {
            server.start(
                "127.0.0.1",
                0,
                [](const airspool::HttpRequestHead&, airspool::BodyReader&) {
                    return airspool::HttpResponse{};
                });
            server.stop();
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        WSACleanup();
        return EXIT_FAILURE;
    }

    WSACleanup();
    std::cout << "HTTP transport contract passed.\n";
    return EXIT_SUCCESS;
}
