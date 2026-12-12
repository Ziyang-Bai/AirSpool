#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace airspool {

struct PrinterInfo {
    std::wstring name;
    std::wstring driver_name;
    std::wstring port_name;
    bool is_default{false};
};

enum class PrinterState : std::int32_t {
    idle = 3,
    processing = 4,
    stopped = 5,
};

enum class PrinterStatusReason {
    none,
    paused,
    media_empty,
    media_jam,
    door_open,
    offline,
    error,
};

struct MediaSize {
    std::string ipp_keyword;
    std::uint16_t dm_paper_size{0};
    std::uint32_t width_tenth_mm{0};
    std::uint32_t height_tenth_mm{0};
};

struct Resolution {
    std::int32_t x_dpi{0};
    std::int32_t y_dpi{0};
};

struct PrinterConsumable {
    std::string name;
    std::string type;
    std::string color;
    std::int32_t level_percent{-1};
};

struct PrinterCapabilities {
    std::vector<MediaSize> media;
    std::vector<Resolution> resolutions;
    std::optional<std::string> default_media_keyword;
    std::optional<Resolution> default_resolution;
    std::vector<PrinterConsumable> consumables;
    std::int32_t max_copies{1};
    std::int32_t pages_per_minute{1};
    bool supports_color{false};
    bool supports_duplex{false};
    PrinterState state{PrinterState::idle};
    std::vector<PrinterStatusReason> reasons;
};

class IPrinterBackend {
public:
    virtual ~IPrinterBackend() = default;

    [[nodiscard]] virtual std::vector<PrinterInfo> enumerate() = 0;
    [[nodiscard]] virtual PrinterCapabilities capabilities(
        const std::wstring& queue_name) = 0;
};

[[nodiscard]] std::unique_ptr<IPrinterBackend> make_windows_printer_backend();

}  // namespace airspool
