#include "../src/service/service_runtime.hpp"

#include <airspool/config.hpp>
#include <airspool/control.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

std::uint16_t free_port() {
    SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (bind(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) ==
        SOCKET_ERROR) {
        closesocket(socket);
        throw std::runtime_error("test bind failed");
    }
    int size = sizeof(address);
    getsockname(socket, reinterpret_cast<sockaddr*>(&address), &size);
    closesocket(socket);
    return ntohs(address.sin_port);
}

void cleanup(const std::wstring& root) {
    DeleteFileW((root + L"\\airspool.ini").c_str());
    DeleteFileW((root + L"\\logs\\airspool.log").c_str());
    DeleteFileW((root + L"\\logs\\airspool.log.1").c_str());
    DeleteFileW((root + L"\\jobs\\next-id").c_str());
    RemoveDirectoryW((root + L"\\logs").c_str());
    RemoveDirectoryW((root + L"\\jobs").c_str());
    RemoveDirectoryW((root + L"\\spool").c_str());
    RemoveDirectoryW(root.c_str());
}

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

}  // namespace

int main() {
    WSADATA data{};
    WSAStartup(MAKEWORD(2, 2), &data);
    wchar_t temporary[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temporary);
    const std::wstring root = std::wstring(temporary) +
        L"AirSpoolServiceIpcTest-" + std::to_wstring(GetCurrentProcessId());
    cleanup(root);
    CreateDirectoryW(root.c_str(), nullptr);

    try {
        airspool::AppConfig config;
        config.listen_port = free_port();
        airspool::save_config(root + L"\\airspool.ini", config);

        airspool::service::ServiceRuntime service(root);
        service.start();
        airspool::ControlClient client;
        airspool::ControlState state = client.get_state();
        if (state.config.listen_port != config.listen_port) {
            return fail("GetState returned the wrong listen port");
        }
        const std::string logs = client.get_logs();
        if (logs.find("AirSpool service runtime started.") ==
            std::string::npos) {
            return fail("GetLogs did not return the service log");
        }
        client.clear_logs();
        const std::string cleared_logs = client.get_logs();
        if (cleared_logs.find("Log cleared by control client.") ==
                std::string::npos ||
            cleared_logs.find("AirSpool service runtime started.") !=
                std::string::npos) {
            return fail("ClearLogs did not truncate the service log");
        }

        const std::uint16_t replacement_port = free_port();
        client.update_settings(
            {replacement_port, airspool::LogLevel::debug});
        state = client.get_state();
        if (state.config.listen_port != replacement_port ||
            state.config.log_level != airspool::LogLevel::debug) {
            return fail("UpdateSettings did not commit through the service");
        }
        const std::wstring reset_queue =
            state.printers.front().name;
        client.set_printer_shared({reset_queue, true});
        state = client.get_state();
        const std::string original_uuid =
            state.config.printers.back().uuid;
        client.reset_printer_identity(reset_queue);
        state = client.get_state();
        const auto reset_printer = std::find_if(
            state.config.printers.begin(),
            state.config.printers.end(),
            [&reset_queue](
                const airspool::SharedPrinterConfig& printer) {
                return printer.queue_name == reset_queue;
            });
        if (reset_printer == state.config.printers.end() ||
            reset_printer->uuid == original_uuid) {
            return fail(
                "ResetPrinterIdentity did not replace the UUID");
        }
        client.refresh_printers();
        state = client.get_state();
        if (state.printers.empty()) {
            return fail("service did not enumerate Windows printers");
        }

        service.stop();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        cleanup(root);
        WSACleanup();
        return EXIT_FAILURE;
    }

    cleanup(root);
    WSACleanup();
    std::cout << "Service IPC contract passed.\n";
    return EXIT_SUCCESS;
}
