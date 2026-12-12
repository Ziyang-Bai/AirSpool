#include <airspool/service_control.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <Shellapi.h>

#include <exception>
#include <string>

namespace {

std::wstring error_message(const char* value) {
    const int required = MultiByteToWideChar(
        CP_ACP, 0, value, -1, nullptr, 0);
    if (required <= 0) {
        return L"Service control failed.";
    }
    std::wstring message(static_cast<std::size_t>(required), L'\0');
    MultiByteToWideChar(
        CP_ACP, 0, value, -1, message.data(), required);
    return message;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argument_count = 0;
    LPWSTR* arguments = CommandLineToArgvW(
        GetCommandLineW(), &argument_count);
    if (arguments == nullptr) {
        return 1;
    }
    if (argument_count != 2) {
        LocalFree(arguments);
        MessageBoxW(
            nullptr,
            L"Usage: AirSpoolServiceControl.exe start|stop|restart",
            L"AirSpool service control",
            MB_OK | MB_ICONERROR);
        return 1;
    }

    airspool::AirSpoolServiceAction action;
    const std::wstring argument(arguments[1]);
    LocalFree(arguments);
    if (argument == L"start") {
        action = airspool::AirSpoolServiceAction::start;
    } else if (argument == L"stop") {
        action = airspool::AirSpoolServiceAction::stop;
    } else if (argument == L"restart") {
        action = airspool::AirSpoolServiceAction::restart;
    } else {
        MessageBoxW(
            nullptr,
            L"Unknown AirSpool service control action.",
            L"AirSpool service control",
            MB_OK | MB_ICONERROR);
        return 1;
    }

    try {
        airspool::control_airspool_service(action);
        return 0;
    } catch (const std::exception& error) {
        const std::wstring message = error_message(error.what());
        MessageBoxW(
            nullptr,
            message.c_str(),
            L"AirSpool service control",
            MB_OK | MB_ICONERROR);
        return 1;
    }
}
