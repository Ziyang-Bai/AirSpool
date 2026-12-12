#include <airspool/logger.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <ShlObj.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <string>
#include <system_error>

namespace airspool {
namespace {

constexpr std::uint64_t kMaximumLogBytes = 5ULL * 1024ULL * 1024ULL;

struct LoggerState {
    std::mutex mutex;
    LogLevel level{LogLevel::info};
    std::wstring log_path;
    HANDLE file{INVALID_HANDLE_VALUE};
    std::uint64_t size{0};
};

LoggerState& logger_state() {
    static LoggerState state;
    return state;
}

std::string wide_to_utf8(std::wstring_view value) {
    if (value.empty()) {
        return {};
    }
    const int required = WideCharToMultiByte(
        CP_UTF8,
        WC_ERR_INVALID_CHARS,
        value.data(),
        static_cast<int>(value.size()),
        nullptr,
        0,
        nullptr,
        nullptr);
    if (required <= 0) {
        throw std::system_error(
            static_cast<int>(GetLastError()),
            std::system_category(),
            "WideCharToMultiByte(logger)");
    }
    std::string result(static_cast<std::size_t>(required), '\0');
    if (WideCharToMultiByte(
            CP_UTF8,
            WC_ERR_INVALID_CHARS,
            value.data(),
            static_cast<int>(value.size()),
            result.data(),
            required,
            nullptr,
            nullptr) != required) {
        throw std::system_error(
            static_cast<int>(GetLastError()),
            std::system_category(),
            "WideCharToMultiByte(logger)");
    }
    return result;
}

void close_file(LoggerState& state) noexcept {
    if (state.file != INVALID_HANDLE_VALUE) {
        CloseHandle(state.file);
        state.file = INVALID_HANDLE_VALUE;
    }
    state.size = 0;
}

void open_file(LoggerState& state) {
    state.file = CreateFileW(
        state.log_path.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (state.file == INVALID_HANDLE_VALUE) {
        throw std::system_error(
            static_cast<int>(GetLastError()),
            std::system_category(),
            "CreateFileW(logger)");
    }
    LARGE_INTEGER size{};
    if (GetFileSizeEx(state.file, &size) != FALSE && size.QuadPart >= 0) {
        state.size = static_cast<std::uint64_t>(size.QuadPart);
    }
}

void rotate(LoggerState& state) {
    close_file(state);
    const std::wstring first = state.log_path + L".1";
    const std::wstring second = state.log_path + L".2";
    const std::wstring third = state.log_path + L".3";
    DeleteFileW(third.c_str());
    MoveFileExW(second.c_str(), third.c_str(), MOVEFILE_REPLACE_EXISTING);
    MoveFileExW(first.c_str(), second.c_str(), MOVEFILE_REPLACE_EXISTING);
    MoveFileExW(
        state.log_path.c_str(), first.c_str(), MOVEFILE_REPLACE_EXISTING);
    open_file(state);
}

std::string make_line(
    LogLevel level,
    std::wstring_view component,
    std::wstring_view message) {
    SYSTEMTIME utc{};
    GetSystemTime(&utc);
    std::array<char, 96> prefix{};
    const int prefix_size = std::snprintf(
        prefix.data(),
        prefix.size(),
        "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ [%s] [%lu] ",
        static_cast<unsigned>(utc.wYear),
        static_cast<unsigned>(utc.wMonth),
        static_cast<unsigned>(utc.wDay),
        static_cast<unsigned>(utc.wHour),
        static_cast<unsigned>(utc.wMinute),
        static_cast<unsigned>(utc.wSecond),
        static_cast<unsigned>(utc.wMilliseconds),
        log_level_name(level),
        static_cast<unsigned long>(GetCurrentThreadId()));
    if (prefix_size <= 0) {
        throw std::runtime_error("failed to format log timestamp");
    }

    std::string line(prefix.data(), static_cast<std::size_t>(prefix_size));
    line.push_back('[');
    line.append(wide_to_utf8(component));
    line.append("] ");
    line.append(wide_to_utf8(message));
    line.append("\r\n");
    return line;
}

void debugger_fallback(
    LogLevel level,
    std::wstring_view component,
    std::wstring_view message) noexcept {
    try {
        std::wstring output;
        output.reserve(component.size() + message.size() + 32);
        output.push_back(L'[');
        const char* level_text = log_level_name(level);
        while (*level_text != '\0') {
            output.push_back(static_cast<wchar_t>(*level_text++));
        }
        output.append(L"] [");
        output.append(component.data(), component.size());
        output.append(L"] ");
        output.append(message.data(), message.size());
        output.append(L"\r\n");
        OutputDebugStringW(output.c_str());
    } catch (...) {
    }
}

}  // namespace

const char* log_level_name(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::error:
            return "error";
        case LogLevel::warning:
            return "warning";
        case LogLevel::info:
            return "info";
        case LogLevel::debug:
            return "debug";
        case LogLevel::trace:
            return "trace";
    }
    return "info";
}

LogLevel parse_log_level(const std::string& value) {
    if (value == "error") {
        return LogLevel::error;
    }
    if (value == "warning") {
        return LogLevel::warning;
    }
    if (value == "info") {
        return LogLevel::info;
    }
    if (value == "debug") {
        return LogLevel::debug;
    }
    if (value == "trace") {
        return LogLevel::trace;
    }
    throw std::invalid_argument("invalid log level");
}

void initialize_logger(const std::wstring& data_root, LogLevel level) {
    LoggerState& state = logger_state();
    std::lock_guard<std::mutex> lock(state.mutex);
    close_file(state);
    state.level = level;
    const std::wstring log_directory = data_root + L"\\logs";
    const int directory_result =
        SHCreateDirectoryExW(nullptr, log_directory.c_str(), nullptr);
    if (directory_result != ERROR_SUCCESS &&
        directory_result != ERROR_ALREADY_EXISTS &&
        directory_result != ERROR_FILE_EXISTS) {
        throw std::system_error(
            directory_result,
            std::system_category(),
            "SHCreateDirectoryExW(logs)");
    }
    state.log_path = log_directory + L"\\airspool.log";
    open_file(state);
    if (state.size >= kMaximumLogBytes) {
        rotate(state);
    }
}

void set_log_level(LogLevel level) {
    LoggerState& state = logger_state();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.level = level;
}

void log(
    LogLevel level,
    std::wstring_view component,
    std::wstring_view message) noexcept {
    debugger_fallback(level, component, message);
    try {
        LoggerState& state = logger_state();
        std::lock_guard<std::mutex> lock(state.mutex);
        if (static_cast<int>(level) > static_cast<int>(state.level) ||
            state.file == INVALID_HANDLE_VALUE) {
            return;
        }
        const std::string line = make_line(level, component, message);
        if (state.size + line.size() > kMaximumLogBytes) {
            rotate(state);
        }
        DWORD written = 0;
        if (WriteFile(
                state.file,
                line.data(),
                static_cast<DWORD>(line.size()),
                &written,
                nullptr) == FALSE ||
            written != line.size()) {
            close_file(state);
            return;
        }
        state.size += written;
    } catch (...) {
    }
}

void clear_log() {
    LoggerState& state = logger_state();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (state.log_path.empty()) {
        throw std::logic_error("logger is not initialized");
    }
    close_file(state);
    HANDLE truncated = CreateFileW(
        state.log_path.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (truncated == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        try {
            open_file(state);
        } catch (...) {
        }
        throw std::system_error(
            static_cast<int>(error),
            std::system_category(),
            "CreateFileW(clear log)");
    }
    CloseHandle(truncated);
    open_file(state);
}

void shutdown_logger() {
    LoggerState& state = logger_state();
    std::lock_guard<std::mutex> lock(state.mutex);
    close_file(state);
    state.log_path.clear();
}

}  // namespace airspool
