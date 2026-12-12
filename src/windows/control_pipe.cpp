#include "../service/control_pipe.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <Sddl.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace airspool::service {
namespace {

void read_all(HANDLE pipe, std::uint8_t* bytes, std::size_t size) {
    std::size_t offset = 0;
    while (offset < size) {
        DWORD read = 0;
        if (ReadFile(
                pipe,
                bytes + offset,
                static_cast<DWORD>(size - offset),
                &read,
                nullptr) == FALSE ||
            read == 0) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "ReadFile(control server)");
        }
        offset += read;
    }
}

void write_all(HANDLE pipe, const std::uint8_t* bytes, std::size_t size) {
    std::size_t offset = 0;
    while (offset < size) {
        DWORD written = 0;
        if (WriteFile(
                pipe,
                bytes + offset,
                static_cast<DWORD>(size - offset),
                &written,
                nullptr) == FALSE ||
            written == 0) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "WriteFile(control server)");
        }
        offset += written;
    }
}

std::uint32_t payload_size(const std::uint8_t* header) {
    return static_cast<std::uint32_t>(header[12]) |
        static_cast<std::uint32_t>(header[13]) << 8U |
        static_cast<std::uint32_t>(header[14]) << 16U |
        static_cast<std::uint32_t>(header[15]) << 24U;
}

class SecurityDescriptor final {
public:
    SecurityDescriptor() {
        constexpr wchar_t sddl[] =
            L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;AU)";
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl,
                SDDL_REVISION_1,
                &descriptor_,
                nullptr) == FALSE) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "ConvertStringSecurityDescriptorToSecurityDescriptorW");
        }
    }
    ~SecurityDescriptor() {
        if (descriptor_ != nullptr) LocalFree(descriptor_);
    }
    PSECURITY_DESCRIPTOR get() const noexcept { return descriptor_; }

private:
    PSECURITY_DESCRIPTOR descriptor_{nullptr};
};

}  // namespace

class ControlPipeServer::Impl final {
public:
    ~Impl() { stop(); }

    void start(ControlHandler handler) {
        if (!handler) throw std::invalid_argument("empty control handler");
        if (thread_.joinable()) throw std::logic_error("control pipe already running");
        handler_ = std::move(handler);
        stopping_ = false;
        thread_ = std::thread([this]() { loop(); });
    }

    void stop() noexcept {
        stopping_ = true;
        if (thread_.joinable()) {
            for (int attempt = 0; attempt < 20; ++attempt) {
                HANDLE wake = CreateFileW(
                    kControlPipeName,
                    GENERIC_READ | GENERIC_WRITE,
                    0,
                    nullptr,
                    OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL,
                    nullptr);
                if (wake != INVALID_HANDLE_VALUE) {
                    CloseHandle(wake);
                    break;
                }
                Sleep(25);
            }
            CancelSynchronousIo(
                reinterpret_cast<HANDLE>(thread_.native_handle()));
            thread_.join();
        }
        handler_ = {};
        stopping_ = false;
    }

private:
    void loop() noexcept {
        try {
            SecurityDescriptor descriptor;
            SECURITY_ATTRIBUTES attributes{};
            attributes.nLength = sizeof(attributes);
            attributes.lpSecurityDescriptor = descriptor.get();
            while (!stopping_) {
                HANDLE pipe = CreateNamedPipeW(
                    kControlPipeName,
                    PIPE_ACCESS_DUPLEX,
                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
                        PIPE_REJECT_REMOTE_CLIENTS,
                    4,
                    kMaximumControlPayload + 16,
                    kMaximumControlPayload + 16,
                    5000,
                    &attributes);
                if (pipe == INVALID_HANDLE_VALUE) {
                    throw std::system_error(
                        static_cast<int>(GetLastError()),
                        std::system_category(),
                        "CreateNamedPipeW");
                }
                const BOOL connected = ConnectNamedPipe(pipe, nullptr);
                if (connected == FALSE && GetLastError() != ERROR_PIPE_CONNECTED) {
                    CloseHandle(pipe);
                    if (stopping_) break;
                    continue;
                }
                if (stopping_) {
                    DisconnectNamedPipe(pipe);
                    CloseHandle(pipe);
                    break;
                }
                handle(pipe);
                FlushFileBuffers(pipe);
                DisconnectNamedPipe(pipe);
                CloseHandle(pipe);
            }
        } catch (...) {
        }
    }

    void handle(HANDLE pipe) noexcept {
        try {
            std::vector<std::uint8_t> wire(16);
            read_all(pipe, wire.data(), wire.size());
            const std::uint32_t size = payload_size(wire.data());
            if (size > kMaximumControlPayload) return;
            wire.resize(16 + size);
            read_all(pipe, wire.data() + 16, size);
            const ControlFrame request = decode_control_frame(
                {wire.data(), wire.size()});
            const ControlFrame response = handler_(request);
            const std::vector<std::uint8_t> response_wire =
                encode_control_frame(response);
            write_all(pipe, response_wire.data(), response_wire.size());
        } catch (...) {
        }
    }

    ControlHandler handler_;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
};

ControlPipeServer::ControlPipeServer() : impl_(std::make_unique<Impl>()) {}
ControlPipeServer::~ControlPipeServer() = default;
void ControlPipeServer::start(ControlHandler handler) {
    impl_->start(std::move(handler));
}
void ControlPipeServer::stop() noexcept { impl_->stop(); }

}  // namespace airspool::service
