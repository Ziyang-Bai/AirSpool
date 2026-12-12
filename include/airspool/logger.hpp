#pragma once

#include <string>
#include <string_view>

namespace airspool {

enum class LogLevel {
    error,
    warning,
    info,
    debug,
    trace,
};

void initialize_logger(const std::wstring& data_root, LogLevel level);
void set_log_level(LogLevel level);
void log(
    LogLevel level,
    std::wstring_view component,
    std::wstring_view message) noexcept;
void shutdown_logger();
void clear_log();

[[nodiscard]] const char* log_level_name(LogLevel level) noexcept;
[[nodiscard]] LogLevel parse_log_level(const std::string& value);

}  // namespace airspool
