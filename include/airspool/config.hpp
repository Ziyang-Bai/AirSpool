#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include <airspool/logger.hpp>

namespace airspool {

struct SharedPrinterConfig {
    std::wstring queue_name;
    std::string resource_id;
    std::string uuid;
    bool enabled{false};
};

struct AppConfig {
    std::uint32_t schema_version{1};
    std::uint16_t listen_port{631};
    LogLevel log_level{LogLevel::info};
    std::vector<SharedPrinterConfig> printers;
};

class ConfigError final : public std::runtime_error {
public:
    ConfigError(std::size_t line, const std::string& message);

    [[nodiscard]] std::size_t line() const noexcept;

private:
    std::size_t line_;
};

[[nodiscard]] std::wstring default_data_root();
[[nodiscard]] AppConfig load_config(const std::wstring& path);
void save_config(const std::wstring& path, const AppConfig& config);

[[nodiscard]] std::string generate_resource_id(
    const std::wstring& queue_name,
    const AppConfig& config);
[[nodiscard]] std::string generate_uuid();

}  // namespace airspool
