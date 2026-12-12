#include <airspool/discovery.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <memory>
#include <stdexcept>
#include <vector>
#include <thread>

namespace {

std::vector<std::string> decode(const std::vector<std::uint8_t>& record) {
    std::vector<std::string> entries;
    std::size_t offset = 0;
    while (offset < record.size()) {
        const std::size_t size = record[offset++];
        if (size == 0 || offset + size > record.size()) {
            throw std::runtime_error("invalid TXT encoding");
        }
        entries.emplace_back(
            record.begin() + static_cast<std::ptrdiff_t>(offset),
            record.begin() + static_cast<std::ptrdiff_t>(offset + size));
        offset += size;
    }
    return entries;
}

bool has(const std::vector<std::string>& entries, const std::string& value) {
    for (const std::string& entry : entries) {
        if (entry == value) {
            return true;
        }
    }
    return false;
}

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

}  // namespace

bool live_mdns_enabled() {
    std::size_t required = 0;
    return _wgetenv_s(
               &required, nullptr, 0, L"AIRSPOOL_TEST_MDNS") == 0 &&
        required > 0;
}

int main() {
    airspool::DiscoveryPrinter printer;
    printer.resource_id = "test-printer";
    printer.uuid = "11111111-1111-1111-1111-111111111111";
    printer.name = L"Test Printer";
    printer.driver_name = L"Test Driver";
    printer.capabilities.supports_color = true;
    printer.capabilities.supports_duplex = false;

    const std::vector<std::string> baseline =
        decode(airspool::build_airprint_txt(printer, false));
    if (!has(baseline, "txtvers=1") ||
        !has(baseline, "rp=printers/test-printer") ||
        !has(baseline, "pdl=application/pdf,image/jpeg,image/png") ||
        !has(baseline, "Color=T") || !has(baseline, "Duplex=F") ||
        !has(baseline, "UUID=11111111-1111-1111-1111-111111111111")) {
        return fail("baseline DNS-SD TXT record is incomplete");
    }
    for (const std::string& entry : baseline) {
        if (entry.rfind("URF=", 0) == 0 || entry.find("image/urf") != std::string::npos) {
            return fail("baseline TXT record falsely advertises URF");
        }
    }

    const std::vector<std::string> urf =
        decode(airspool::build_airprint_txt(printer, true));
    if (!has(urf, "URF=W8,SRGB24,CP1,RS300") ||
        !has(urf, "pdl=application/pdf,image/jpeg,image/png,image/urf")) {
        return fail("truthful URF TXT extension is incomplete");
    }

    printer.capabilities.supports_color = false;
    const std::vector<std::string> monochrome_urf =
        decode(airspool::build_airprint_txt(printer, true));
    if (!has(monochrome_urf, "Color=F") ||
        !has(monochrome_urf, "URF=W8,CP1,RS300") ||
        has(monochrome_urf, "URF=W8,SRGB24,CP1,RS300")) {
        return fail("monochrome URF TXT record advertises color");
    }

    printer.capabilities.supports_duplex = true;
    const std::vector<std::string> monochrome_duplex_urf =
        decode(airspool::build_airprint_txt(printer, true));
    if (!has(monochrome_duplex_urf, "Duplex=T") ||
        !has(
            monochrome_duplex_urf,
            "URF=W8,CP1,DM1,RS300")) {
        return fail("duplex URF TXT record lacks duplex mode");
    }

    if (live_mdns_enabled()) {
        try {
            std::unique_ptr<airspool::IDiscoveryPublisher> publisher =
                airspool::make_embedded_discovery_publisher();
            auto large = printer;
            large.name = L"Test Printer with Long Driver Name";
            large.driver_name = std::wstring(100, L'X');
            large.resource_id = "long-driver";
            large.uuid = "22222222-2222-2222-2222-222222222222";
            publisher->publish({printer, large}, 8631);
            std::this_thread::sleep_for(std::chrono::milliseconds(750));
            const auto status = publisher->status();
            publisher->stop();
            if (status.size() != 2) {
                return fail("missing embedded mDNS registration");
            }
            for (const auto& entry : status) {
                if (!entry.error.empty() || entry.registered_name.empty()) {
                    return fail("live embedded mDNS registration failed");
                }
            }
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return EXIT_FAILURE;
        }
    }

    std::cout << "Discovery TXT contract passed.\n";
    return EXIT_SUCCESS;
}
