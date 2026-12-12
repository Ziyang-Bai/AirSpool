#include "../service/service_host.hpp"
#include "../service/service_runtime.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <exception>
#include <memory>
#include <string>

namespace airspool::service {
namespace {

SERVICE_STATUS_HANDLE service_status_handle = nullptr;
SERVICE_STATUS service_status{};
HANDLE stop_event = nullptr;
std::unique_ptr<ServiceRuntime> runtime;

void report_status(DWORD state, DWORD error = NO_ERROR, DWORD hint = 0) {
    service_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    service_status.dwCurrentState = state;
    service_status.dwWin32ExitCode = error;
    service_status.dwWaitHint = hint;
    service_status.dwControlsAccepted =
        state == SERVICE_RUNNING
        ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN
        : 0;
    static DWORD checkpoint = 1;
    service_status.dwCheckPoint =
        state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING
        ? checkpoint++
        : 0;
    if (service_status_handle != nullptr) {
        SetServiceStatus(service_status_handle, &service_status);
    }
}

DWORD WINAPI control_handler(
    DWORD control,
    DWORD,
    void*,
    void*) {
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
        report_status(SERVICE_STOP_PENDING, NO_ERROR, 30000);
        if (stop_event != nullptr) SetEvent(stop_event);
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_INTERROGATE) {
        report_status(service_status.dwCurrentState);
        return NO_ERROR;
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

void WINAPI service_main(DWORD, wchar_t**) {
    service_status_handle = RegisterServiceCtrlHandlerExW(
        L"AirSpool", control_handler, nullptr);
    if (service_status_handle == nullptr) return;
    report_status(SERVICE_START_PENDING, NO_ERROR, 30000);
    stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stop_event == nullptr) {
        report_status(SERVICE_STOPPED, GetLastError());
        return;
    }
    try {
        runtime = std::make_unique<ServiceRuntime>();
        runtime->start();
        report_status(SERVICE_RUNNING);
        WaitForSingleObject(stop_event, INFINITE);
        report_status(SERVICE_STOP_PENDING, NO_ERROR, 30000);
        runtime->stop();
        runtime.reset();
        CloseHandle(stop_event);
        stop_event = nullptr;
        report_status(SERVICE_STOPPED);
    } catch (const std::exception&) {
        runtime.reset();
        CloseHandle(stop_event);
        stop_event = nullptr;
        report_status(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR);
    }
}

BOOL WINAPI console_handler(DWORD control) {
    if (control == CTRL_C_EVENT || control == CTRL_BREAK_EVENT ||
        control == CTRL_CLOSE_EVENT || control == CTRL_SHUTDOWN_EVENT) {
        if (stop_event != nullptr) SetEvent(stop_event);
        return TRUE;
    }
    return FALSE;
}

int run_console(const std::wstring& data_root) {
    stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stop_event == nullptr) return 1;
    SetConsoleCtrlHandler(console_handler, TRUE);
    try {
        ServiceRuntime console_runtime(data_root);
        console_runtime.start();
        WaitForSingleObject(stop_event, INFINITE);
        console_runtime.stop();
    } catch (const std::exception&) {
        CloseHandle(stop_event);
        stop_event = nullptr;
        return 1;
    }
    CloseHandle(stop_event);
    stop_event = nullptr;
    return 0;
}

}  // namespace

int run_service_or_console(int argc, wchar_t** argv) {
    if (argc >= 2 && std::wstring(argv[1]) == L"--console") {
        return run_console(argc >= 3 ? argv[2] : L"");
    }
    SERVICE_TABLE_ENTRYW table[] = {
        {const_cast<LPWSTR>(L"AirSpool"), service_main},
        {nullptr, nullptr}};
    if (StartServiceCtrlDispatcherW(table) == FALSE) {
        return static_cast<int>(GetLastError());
    }
    return 0;
}

}  // namespace airspool::service
