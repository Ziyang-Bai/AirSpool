#pragma once

#include <airspool/config.hpp>
#include <airspool/ipp.hpp>
#include <airspool/job.hpp>
#include <airspool/printer.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace airspool {

constexpr std::uint16_t kControlVersion = 1;
constexpr std::uint16_t kControlResponseBit = 0x8000;
constexpr std::uint32_t kMaximumControlPayload = 1024 * 1024;
constexpr wchar_t kControlPipeName[] = L"\\\\.\\pipe\\AirSpool.Control.v1";

enum class ControlOpcode : std::uint16_t {
    get_state = 1,
    update_settings = 2,
    set_printer_shared = 3,
    refresh_printers = 4,
    list_jobs = 5,
    get_logs = 6,
    clear_logs = 7,
    reset_printer_identity = 8,
};

struct ControlFrame {
    std::uint16_t version{kControlVersion};
    std::uint16_t opcode{0};
    std::uint32_t request_id{0};
    std::vector<std::uint8_t> payload;
};

struct ControlResponse {
    std::uint32_t status{0};
    std::string message;
    std::vector<std::uint8_t> payload;
};

struct ControlState {
    AppConfig config;
    std::vector<PrinterInfo> printers;
    std::vector<JobRecord> jobs;
    std::string discovery_error;
};

struct ControlSettings {
    std::uint16_t listen_port{631};
    LogLevel log_level{LogLevel::info};
};

struct ControlPrinterShare {
    std::wstring queue_name;
    bool enabled{false};
};

[[nodiscard]] std::vector<std::uint8_t> encode_control_frame(
    const ControlFrame& frame);
[[nodiscard]] ControlFrame decode_control_frame(ByteView bytes);

[[nodiscard]] std::vector<std::uint8_t> encode_control_response(
    const ControlResponse& response);
[[nodiscard]] ControlResponse decode_control_response(ByteView bytes);

[[nodiscard]] std::vector<std::uint8_t> encode_control_state(
    const ControlState& state);
[[nodiscard]] ControlState decode_control_state(ByteView bytes);

[[nodiscard]] std::vector<std::uint8_t> encode_control_settings(
    const ControlSettings& settings);
[[nodiscard]] ControlSettings decode_control_settings(ByteView bytes);

[[nodiscard]] std::vector<std::uint8_t> encode_control_printer_share(
    const ControlPrinterShare& share);
[[nodiscard]] ControlPrinterShare decode_control_printer_share(ByteView bytes);
[[nodiscard]] std::vector<std::uint8_t> encode_control_printer_name(
    const std::wstring& queue_name);
[[nodiscard]] std::wstring decode_control_printer_name(ByteView bytes);

class ControlClient final {
public:
    ControlClient();
    ~ControlClient();

    ControlClient(const ControlClient&) = delete;
    ControlClient& operator=(const ControlClient&) = delete;

    [[nodiscard]] ControlState get_state();
    void update_settings(const ControlSettings& settings);
    void set_printer_shared(const ControlPrinterShare& share);
    void refresh_printers();
    [[nodiscard]] std::string get_logs();
    void clear_logs();
    void reset_printer_identity(const std::wstring& queue_name);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace airspool
