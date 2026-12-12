#include <airspool/control.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace airspool {
namespace {

void write_all(HANDLE pipe, const std::uint8_t* data, std::size_t size) {
    std::size_t offset = 0;
    while (offset < size) {
        DWORD written = 0;
        if (WriteFile(
                pipe,
                data + offset,
                static_cast<DWORD>(size - offset),
                &written,
                nullptr) == FALSE ||
            written == 0) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "WriteFile(control pipe)");
        }
        offset += written;
    }
}

void read_all(HANDLE pipe, std::uint8_t* data, std::size_t size) {
    std::size_t offset = 0;
    while (offset < size) {
        DWORD read = 0;
        if (ReadFile(
                pipe,
                data + offset,
                static_cast<DWORD>(size - offset),
                &read,
                nullptr) == FALSE ||
            read == 0) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "ReadFile(control pipe)");
        }
        offset += read;
    }
}

std::uint32_t little_u32(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) |
        static_cast<std::uint32_t>(bytes[1]) << 8U |
        static_cast<std::uint32_t>(bytes[2]) << 16U |
        static_cast<std::uint32_t>(bytes[3]) << 24U;
}

}  // namespace

class ControlClient::Impl final {
public:
    ControlFrame transact(ControlOpcode opcode, std::vector<std::uint8_t> payload) {
        const DWORD started = GetTickCount();
        for (;;) {
            if (WaitNamedPipeW(kControlPipeName, 250) != FALSE) {
                break;
            }
            const DWORD error = GetLastError();
            if ((error == ERROR_FILE_NOT_FOUND || error == ERROR_PIPE_BUSY ||
                 error == ERROR_SEM_TIMEOUT) &&
                GetTickCount() - started < 1000) {
                Sleep(25);
                continue;
            }
            throw std::system_error(
                static_cast<int>(error),
                std::system_category(),
                "WaitNamedPipeW(AirSpool service)");
        }
        HANDLE pipe = CreateFileW(
            kControlPipeName,
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "CreateFileW(AirSpool control pipe)");
        }
        const std::uint32_t request_id = next_request_id_++;
        ControlFrame request;
        request.opcode = static_cast<std::uint16_t>(opcode);
        request.request_id = request_id;
        request.payload = std::move(payload);
        const std::vector<std::uint8_t> wire = encode_control_frame(request);
        try {
            write_all(pipe, wire.data(), wire.size());
            std::vector<std::uint8_t> response_wire(16);
            read_all(pipe, response_wire.data(), response_wire.size());
            const std::uint32_t payload_size = little_u32(response_wire.data() + 12);
            if (payload_size > kMaximumControlPayload) {
                throw std::runtime_error("control response exceeds 1 MiB");
            }
            const std::size_t header_size = response_wire.size();
            response_wire.resize(header_size + payload_size);
            read_all(
                pipe,
                response_wire.data() + header_size,
                payload_size);
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
            ControlFrame response = decode_control_frame(
                {response_wire.data(), response_wire.size()});
            if (response.version != kControlVersion ||
                response.request_id != request_id ||
                response.opcode !=
                    (static_cast<std::uint16_t>(opcode) | kControlResponseBit)) {
                throw std::runtime_error("control response does not match request");
            }
            return response;
        } catch (...) {
            if (pipe != INVALID_HANDLE_VALUE) {
                CloseHandle(pipe);
            }
            throw;
        }
    }

private:
    std::atomic<std::uint32_t> next_request_id_{1};
};

ControlClient::ControlClient() : impl_(std::make_unique<Impl>()) {}
ControlClient::~ControlClient() = default;

ControlState ControlClient::get_state() {
    const ControlFrame frame = impl_->transact(ControlOpcode::get_state, {});
    const ControlResponse response = decode_control_response(
        {frame.payload.data(), frame.payload.size()});
    if (response.status != 0) throw std::runtime_error(response.message);
    return decode_control_state({response.payload.data(), response.payload.size()});
}

void ControlClient::update_settings(const ControlSettings& settings) {
    const ControlFrame frame = impl_->transact(
        ControlOpcode::update_settings,
        encode_control_settings(settings));
    const ControlResponse response = decode_control_response(
        {frame.payload.data(), frame.payload.size()});
    if (response.status != 0) throw std::runtime_error(response.message);
}

void ControlClient::set_printer_shared(const ControlPrinterShare& share) {
    const ControlFrame frame = impl_->transact(
        ControlOpcode::set_printer_shared,
        encode_control_printer_share(share));
    const ControlResponse response = decode_control_response(
        {frame.payload.data(), frame.payload.size()});
    if (response.status != 0) throw std::runtime_error(response.message);
}

void ControlClient::refresh_printers() {
    const ControlFrame frame = impl_->transact(
        ControlOpcode::refresh_printers, {});
    const ControlResponse response = decode_control_response(
        {frame.payload.data(), frame.payload.size()});
    if (response.status != 0) throw std::runtime_error(response.message);
}

std::string ControlClient::get_logs() {
    const ControlFrame frame =
        impl_->transact(ControlOpcode::get_logs, {});
    const ControlResponse response = decode_control_response(
        {frame.payload.data(), frame.payload.size()});
    if (response.status != 0) {
        throw std::runtime_error(response.message);
    }
    return std::string(
        response.payload.begin(), response.payload.end());
}

void ControlClient::clear_logs() {
    const ControlFrame frame =
        impl_->transact(ControlOpcode::clear_logs, {});
    const ControlResponse response = decode_control_response(
        {frame.payload.data(), frame.payload.size()});
    if (response.status != 0) {
        throw std::runtime_error(response.message);
    }
}

void ControlClient::reset_printer_identity(
    const std::wstring& queue_name) {
    const ControlFrame frame = impl_->transact(
        ControlOpcode::reset_printer_identity,
        encode_control_printer_name(queue_name));
    const ControlResponse response = decode_control_response(
        {frame.payload.data(), frame.payload.size()});
    if (response.status != 0) {
        throw std::runtime_error(response.message);
    }
}

}  // namespace airspool
