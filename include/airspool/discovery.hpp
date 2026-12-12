#pragma once

#include <airspool/printer.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace airspool {

struct DiscoveryPrinter {
    std::string resource_id;
    std::string uuid;
    std::wstring name;
    std::wstring driver_name;
    PrinterCapabilities capabilities;
};

struct DiscoveryRegistrationStatus {
    std::string resource_id;
    std::string registered_name;
    std::string error;
};

class IDiscoveryPublisher {
public:
    virtual ~IDiscoveryPublisher() = default;

    virtual void publish(
        const std::vector<DiscoveryPrinter>& printers,
        std::uint16_t port) = 0;
    virtual void stop() noexcept = 0;
    [[nodiscard]] virtual std::vector<DiscoveryRegistrationStatus> status()
        const = 0;
};

[[nodiscard]] std::unique_ptr<IDiscoveryPublisher>
make_embedded_discovery_publisher();

[[nodiscard]] std::vector<std::uint8_t> build_airprint_txt(
    const DiscoveryPrinter& printer,
    bool include_urf = false);
[[nodiscard]] const std::vector<std::string>&
airprint_document_formats();
[[nodiscard]] std::vector<std::string> airprint_urf_supported(
    const PrinterCapabilities& capabilities);

}  // namespace airspool
