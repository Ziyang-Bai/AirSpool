#include <airspool/config.hpp>
#include <airspool/logger.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

bool exists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES;
}

void write_text(const std::wstring& path, const std::string& text) {
    HANDLE file = CreateFileW(
        path.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("failed to create invalid fixture");
    }
    DWORD written = 0;
    if (WriteFile(
            file,
            text.data(),
            static_cast<DWORD>(text.size()),
            &written,
            nullptr) == FALSE ||
        written != text.size()) {
        CloseHandle(file);
        throw std::runtime_error("failed to write invalid fixture");
    }
    CloseHandle(file);
}

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

}  // namespace

int main() {
    wchar_t temporary_root[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, temporary_root) == 0) {
        return fail("GetTempPathW failed");
    }
    const std::wstring root = std::wstring(temporary_root) +
        L"AirSpoolConfigTest-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount());
    if (CreateDirectoryW(root.c_str(), nullptr) == FALSE) {
        return fail("CreateDirectoryW failed");
    }

    try {
        const std::wstring config_path = root + L"\\airspool.ini";
        airspool::AppConfig config;
        config.listen_port = 8631;
        config.log_level = airspool::LogLevel::debug;
        airspool::SharedPrinterConfig printer;
        printer.queue_name = L"Lenovo LJ2200";
        printer.resource_id =
            airspool::generate_resource_id(printer.queue_name, config);
        printer.uuid = airspool::generate_uuid();
        printer.enabled = true;
        config.printers.push_back(printer);

        airspool::save_config(config_path, config);
        const airspool::AppConfig loaded = airspool::load_config(config_path);
        if (loaded.listen_port != 8631 ||
            loaded.log_level != airspool::LogLevel::debug ||
            loaded.printers.size() != 1 ||
            loaded.printers[0].queue_name != L"Lenovo LJ2200" ||
            !loaded.printers[0].enabled ||
            loaded.printers[0].resource_id != "lenovo-lj2200") {
            return fail("configuration round-trip mismatch");
        }
        if (exists(config_path + L".tmp")) {
            return fail("atomic temporary file was left behind");
        }

        write_text(
            config_path,
            "[airspool]\r\nschema_version=2\r\n"
            "[server]\r\nlisten_port=631\r\n"
            "[logging]\r\nlevel=info\r\n");
        bool rejected = false;
        try {
            static_cast<void>(airspool::load_config(config_path));
        } catch (const airspool::ConfigError&) {
            rejected = true;
        }
        if (!rejected) {
            return fail("unsupported schema was accepted");
        }

        airspool::save_config(config_path, config);
        airspool::initialize_logger(root, airspool::LogLevel::trace);
        constexpr int thread_count = 4;
        constexpr int lines_per_thread = 18000;
        std::vector<std::thread> threads;
        for (int thread_index = 0; thread_index < thread_count; ++thread_index) {
            threads.emplace_back([thread_index]() {
                const std::wstring message =
                    L"Concurrent rotation test line from worker " +
                    std::to_wstring(thread_index) +
                    L" with enough payload to cross the five MiB boundary safely.";
                for (int line = 0; line < lines_per_thread; ++line) {
                    airspool::log(
                        airspool::LogLevel::trace, L"config-test", message);
                }
            });
        }
        for (std::thread& thread : threads) {
            thread.join();
        }
        airspool::clear_log();
        airspool::log(
            airspool::LogLevel::info,
            L"config-test",
            L"Log clear marker.");
        airspool::shutdown_logger();
        if (!exists(root + L"\\logs\\airspool.log") ||
            !exists(root + L"\\logs\\airspool.log.1")) {
            return fail("logger did not create and rotate its output");
        }
        WIN32_FILE_ATTRIBUTE_DATA current_log{};
        if (GetFileAttributesExW(
                (root + L"\\logs\\airspool.log").c_str(),
                GetFileExInfoStandard,
                &current_log) == FALSE ||
            current_log.nFileSizeHigh != 0 ||
            current_log.nFileSizeLow == 0 ||
            current_log.nFileSizeLow > 1024) {
            return fail("logger clear did not truncate current output");
        }

        DeleteFileW((root + L"\\logs\\airspool.log.3").c_str());
        DeleteFileW((root + L"\\logs\\airspool.log.2").c_str());
        DeleteFileW((root + L"\\logs\\airspool.log.1").c_str());
        DeleteFileW((root + L"\\logs\\airspool.log").c_str());
        RemoveDirectoryW((root + L"\\logs").c_str());
        DeleteFileW(config_path.c_str());
        RemoveDirectoryW(root.c_str());
    } catch (const std::exception& error) {
        airspool::shutdown_logger();
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }

    std::cout << "Configuration and logger contract passed.\n";
    return EXIT_SUCCESS;
}
