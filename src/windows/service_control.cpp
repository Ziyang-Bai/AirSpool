#include <airspool/service_control.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <ShlObj.h>
#include <Windows.h>
#include <Shellapi.h>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace airspool {
namespace {

constexpr wchar_t kServiceName[] = L"AirSpool";
constexpr DWORD kControlTimeoutMs = 30000;
constexpr DWORD kElevationTimeoutMs = 120000;

class ServiceHandle final {
public:
    explicit ServiceHandle(SC_HANDLE handle = nullptr) : handle_(handle) {}
    ~ServiceHandle() {
        if (handle_ != nullptr) {
            CloseServiceHandle(handle_);
        }
    }
    ServiceHandle(const ServiceHandle&) = delete;
    ServiceHandle& operator=(const ServiceHandle&) = delete;
    ServiceHandle(ServiceHandle&& other) noexcept : handle_(other.handle_) {
        other.handle_ = nullptr;
    }
    ServiceHandle& operator=(ServiceHandle&& other) noexcept {
        if (this != &other) {
            if (handle_ != nullptr) {
                CloseServiceHandle(handle_);
            }
            handle_ = other.handle_;
            other.handle_ = nullptr;
        }
        return *this;
    }
    SC_HANDLE get() const noexcept { return handle_; }

private:
    SC_HANDLE handle_;
};

AirSpoolServiceState map_state(DWORD state) noexcept {
    switch (state) {
        case SERVICE_STOPPED:
            return AirSpoolServiceState::stopped;
        case SERVICE_START_PENDING:
            return AirSpoolServiceState::start_pending;
        case SERVICE_STOP_PENDING:
            return AirSpoolServiceState::stop_pending;
        case SERVICE_RUNNING:
            return AirSpoolServiceState::running;
        case SERVICE_PAUSED:
        case SERVICE_PAUSE_PENDING:
        case SERVICE_CONTINUE_PENDING:
            return AirSpoolServiceState::paused;
        default:
            return AirSpoolServiceState::unknown;
    }
}

SERVICE_STATUS_PROCESS query_status(SC_HANDLE service) {
    SERVICE_STATUS_PROCESS status{};
    DWORD bytes_needed = 0;
    if (QueryServiceStatusEx(
            service,
            SC_STATUS_PROCESS_INFO,
            reinterpret_cast<LPBYTE>(&status),
            sizeof(status),
            &bytes_needed) == FALSE) {
        throw ServiceControlError(GetLastError(), "QueryServiceStatusEx");
    }
    return status;
}

void wait_for_state(SC_HANDLE service, DWORD desired_state) {
    const DWORD started = GetTickCount();
    for (;;) {
        const SERVICE_STATUS_PROCESS status = query_status(service);
        if (status.dwCurrentState == desired_state) {
            return;
        }
        if (desired_state == SERVICE_RUNNING &&
            status.dwCurrentState == SERVICE_STOPPED) {
            const DWORD error = status.dwWin32ExitCode == NO_ERROR
                ? ERROR_SERVICE_NOT_ACTIVE
                : status.dwWin32ExitCode;
            throw ServiceControlError(error, "StartServiceW");
        }
        if (GetTickCount() - started >= kControlTimeoutMs) {
            throw ServiceControlError(ERROR_TIMEOUT, "service state transition");
        }
        Sleep(100);
    }
}

void enable_debug_privilege() {
    HANDLE token = nullptr;
    if (OpenProcessToken(
            GetCurrentProcess(),
            TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY,
            &token) == FALSE) {
        throw ServiceControlError(
            GetLastError(), "OpenProcessToken");
    }
    LUID debug_luid{};
    if (LookupPrivilegeValueW(
            nullptr, SE_DEBUG_NAME, &debug_luid) == FALSE) {
        const DWORD error = GetLastError();
        CloseHandle(token);
        throw ServiceControlError(
            error, "LookupPrivilegeValueW(SeDebugPrivilege)");
    }
    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Luid = debug_luid;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    SetLastError(ERROR_SUCCESS);
    const BOOL adjusted = AdjustTokenPrivileges(
        token, FALSE, &privileges, 0, nullptr, nullptr);
    const DWORD error = GetLastError();
    CloseHandle(token);
    if (adjusted == FALSE || error == ERROR_NOT_ALL_ASSIGNED) {
        throw ServiceControlError(
            error == ERROR_SUCCESS ? ERROR_PRIVILEGE_NOT_HELD : error,
            "AdjustTokenPrivileges(SeDebugPrivilege)");
    }
}

void wait_for_process_exit(DWORD process_id) {
    if (process_id == 0) {
        return;
    }
    enable_debug_privilege();
    HANDLE process = OpenProcess(
        SYNCHRONIZE | PROCESS_TERMINATE, FALSE, process_id);
    if (process == nullptr) {
        const DWORD error = GetLastError();
        if (error == ERROR_INVALID_PARAMETER) {
            return;
        }
        throw ServiceControlError(error, "OpenProcess(service wait)");
    }
    DWORD wait = WaitForSingleObject(process, kControlTimeoutMs);
    if (wait == WAIT_TIMEOUT) {
        CloseHandle(process);
        process = OpenProcess(
            SYNCHRONIZE | PROCESS_TERMINATE, FALSE, process_id);
        if (process == nullptr) {
            const DWORD error = GetLastError();
            if (error == ERROR_INVALID_PARAMETER) {
                return;
            }
            throw ServiceControlError(
                error, "OpenProcess(service terminate)");
        }
        if (TerminateProcess(process, ERROR_PROCESS_ABORTED) == FALSE) {
            const DWORD error = GetLastError();
            CloseHandle(process);
            throw ServiceControlError(error, "TerminateProcess(service)");
        }
        wait = WaitForSingleObject(process, 5000);
    }
    const DWORD wait_error =
        wait == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
    CloseHandle(process);
    if (wait != WAIT_OBJECT_0) {
        throw ServiceControlError(
            wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : wait_error,
            "WaitForSingleObject(service process)");
    }
}

void start_service(SC_HANDLE service) {
    SERVICE_STATUS_PROCESS status = query_status(service);
    if (status.dwCurrentState == SERVICE_RUNNING) {
        return;
    }
    if (status.dwCurrentState == SERVICE_STOP_PENDING) {
        wait_for_state(service, SERVICE_STOPPED);
        status = query_status(service);
    }
    if (status.dwCurrentState == SERVICE_START_PENDING) {
        wait_for_state(service, SERVICE_RUNNING);
        return;
    }
    if (status.dwCurrentState != SERVICE_STOPPED) {
        throw ServiceControlError(
            ERROR_SERVICE_CANNOT_ACCEPT_CTRL, "StartServiceW");
    }
    if (StartServiceW(service, 0, nullptr) == FALSE) {
        const DWORD error = GetLastError();
        if (error != ERROR_SERVICE_ALREADY_RUNNING) {
            throw ServiceControlError(error, "StartServiceW");
        }
    }
    wait_for_state(service, SERVICE_RUNNING);
}

void stop_service(SC_HANDLE service) {
    SERVICE_STATUS_PROCESS status = query_status(service);
    if (status.dwCurrentState == SERVICE_STOPPED) {
        return;
    }
    if (status.dwCurrentState == SERVICE_START_PENDING) {
        wait_for_state(service, SERVICE_RUNNING);
        status = query_status(service);
    }
    if (status.dwCurrentState == SERVICE_STOP_PENDING) {
        const DWORD process_id = status.dwProcessId;
        wait_for_process_exit(process_id);
        wait_for_state(service, SERVICE_STOPPED);
        return;
    }
    const DWORD process_id = status.dwProcessId;
    SERVICE_STATUS control_status{};
    if (ControlService(service, SERVICE_CONTROL_STOP, &control_status) == FALSE) {
        const DWORD error = GetLastError();
        if (error != ERROR_SERVICE_NOT_ACTIVE) {
            throw ServiceControlError(error, "ControlService(STOP)");
        }
    }
    wait_for_process_exit(process_id);
    wait_for_state(service, SERVICE_STOPPED);
}

DWORD desired_access(AirSpoolServiceAction action) noexcept {
    DWORD access = SERVICE_QUERY_STATUS;
    if (action == AirSpoolServiceAction::start ||
        action == AirSpoolServiceAction::restart) {
        access |= SERVICE_START | SERVICE_CHANGE_CONFIG;
    }
    if (action == AirSpoolServiceAction::stop ||
        action == AirSpoolServiceAction::restart) {
        access |= SERVICE_STOP;
    }
    return access;
}

}  // namespace

ServiceControlError::ServiceControlError(
    unsigned long error,
    const char* operation)
    : std::system_error(
          static_cast<int>(error), std::system_category(), operation) {}

namespace {

std::wstring current_executable_path() {
    std::vector<wchar_t> executable(32768, L'\0');
    const DWORD length = GetModuleFileNameW(
        nullptr,
        executable.data(),
        static_cast<DWORD>(executable.size()));
    if (length == 0 ||
        length >= static_cast<DWORD>(executable.size())) {
        throw ServiceControlError(GetLastError(), "GetModuleFileNameW");
    }
    return std::wstring(executable.data(), length);
}

bool paths_equal(
    const std::wstring& left,
    const std::wstring& right) noexcept {
    return CompareStringOrdinal(
               left.c_str(),
               static_cast<int>(left.size()),
               right.c_str(),
               static_cast<int>(right.size()),
               TRUE) == CSTR_EQUAL;
}


void run_netsh(
    const std::wstring& parameters,
    bool require_success) {
    SHELLEXECUTEINFOW execute{};
    execute.cbSize = sizeof(execute);
    execute.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    execute.lpFile = L"netsh.exe";
    execute.lpParameters = parameters.c_str();
    execute.nShow = SW_HIDE;
    if (ShellExecuteExW(&execute) == FALSE ||
        execute.hProcess == nullptr) {
        throw ServiceControlError(
            GetLastError(), "ShellExecuteExW(netsh.exe)");
    }
    const DWORD wait = WaitForSingleObject(
        execute.hProcess, kControlTimeoutMs);
    if (wait != WAIT_OBJECT_0) {
        CloseHandle(execute.hProcess);
        throw ServiceControlError(
            wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError(),
            "WaitForSingleObject(netsh.exe)");
    }
    DWORD exit_code = ERROR_GEN_FAILURE;
    if (GetExitCodeProcess(execute.hProcess, &exit_code) == FALSE) {
        const DWORD error = GetLastError();
        CloseHandle(execute.hProcess);
        throw ServiceControlError(
            error, "GetExitCodeProcess(netsh.exe)");
    }
    CloseHandle(execute.hProcess);
    if (require_success && exit_code != 0) {
        throw ServiceControlError(
            ERROR_FUNCTION_FAILED, "netsh.exe advfirewall");
    }
}

void copy_file_replacing(
    const std::wstring& source,
    const std::wstring& destination,
    const char* operation) {
    const DWORD started = GetTickCount();
    for (;;) {
        if (CopyFileW(
                source.c_str(), destination.c_str(), FALSE) != FALSE) {
            return;
        }
        const DWORD error = GetLastError();
        if ((error != ERROR_SHARING_VIOLATION &&
             error != ERROR_LOCK_VIOLATION) ||
            GetTickCount() - started >= kControlTimeoutMs) {
            throw ServiceControlError(error, operation);
        }
        Sleep(100);
    }
}

void copy_runtime_libraries(
    const std::wstring& source_directory,
    const std::wstring& install_directory) {
    WIN32_FIND_DATAW data{};
    HANDLE search = FindFirstFileW(
        (source_directory + L"\\*.dll").c_str(), &data);
    if (search == INVALID_HANDLE_VALUE) {
        throw ServiceControlError(
            GetLastError(), "FindFirstFileW(runtime DLLs)");
    }
    for (;;) {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            const std::wstring source =
                source_directory + L"\\" + data.cFileName;
            const std::wstring destination =
                install_directory + L"\\" + data.cFileName;
            try {
                if (!paths_equal(source, destination)) {
                    copy_file_replacing(
                        source,
                        destination,
                        "CopyFileW(runtime DLL)");
                }
            } catch (...) {
                FindClose(search);
                throw;
            }
        }
        if (FindNextFileW(search, &data) == FALSE) {
            const DWORD error = GetLastError();
            FindClose(search);
            if (error != ERROR_NO_MORE_FILES) {
                throw ServiceControlError(
                    error, "FindNextFileW(runtime DLLs)");
            }
            break;
        }
    }
}

void configure_firewall_rules(const std::wstring& executable) {
    run_netsh(
        L"advfirewall firewall delete rule name=\"AirSpool IPP\"",
        false);
    run_netsh(
        L"advfirewall firewall add rule name=\"AirSpool IPP\" "
        L"dir=in action=allow program=\"" + executable +
        L"\" protocol=TCP profile=any enable=yes",
        true);
    run_netsh(
        L"advfirewall firewall delete rule name=\"AirSpool mDNS\"",
        false);
    run_netsh(
        L"advfirewall firewall add rule name=\"AirSpool mDNS\" "
        L"dir=in action=allow program=\"" + executable +
        L"\" protocol=UDP localport=5353 profile=any enable=yes",
        true);
}
std::wstring install_service_binary() {
    const std::wstring gui_path = current_executable_path();
    const std::size_t separator = gui_path.find_last_of(L"\\/");
    if (separator == std::wstring::npos) {
        throw ServiceControlError(
            ERROR_PATH_NOT_FOUND, "AirSpool executable directory");
    }
    const std::wstring source_directory =
        gui_path.substr(0, separator);
    const std::wstring source_service =
        source_directory + L"\\AirSpoolService.exe";
    const std::wstring source_pdfium =
        source_directory + L"\\pdfium.dll";
    if (GetFileAttributesW(source_service.c_str()) ==
            INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(source_pdfium.c_str()) ==
            INVALID_FILE_ATTRIBUTES) {
        throw ServiceControlError(
            ERROR_FILE_NOT_FOUND,
            "AirSpoolService.exe and pdfium.dll beside AirSpool.exe");
    }

    wchar_t program_files[MAX_PATH]{};
    const HRESULT folder_result = SHGetFolderPathW(
        nullptr,
        CSIDL_PROGRAM_FILES | CSIDL_FLAG_CREATE,
        nullptr,
        SHGFP_TYPE_CURRENT,
        program_files);
    if (FAILED(folder_result)) {
        throw ServiceControlError(
            static_cast<DWORD>(folder_result),
            "SHGetFolderPathW(Program Files)");
    }
    const std::wstring install_directory =
        std::wstring(program_files) + L"\\AirSpool";
    const int directory_result = SHCreateDirectoryExW(
        nullptr, install_directory.c_str(), nullptr);
    if (directory_result != ERROR_SUCCESS &&
        directory_result != ERROR_ALREADY_EXISTS &&
        directory_result != ERROR_FILE_EXISTS) {
        throw ServiceControlError(
            static_cast<DWORD>(directory_result),
            "SHCreateDirectoryExW(AirSpool)");
    }
    const std::wstring installed_service =
        install_directory + L"\\AirSpoolService.exe";
    if (!paths_equal(source_service, installed_service)) {
        copy_file_replacing(
            source_service,
            installed_service,
            "CopyFileW(AirSpoolService.exe)");
    }
    copy_runtime_libraries(
        source_directory, install_directory);
    return installed_service;
}

void refresh_service_binary(SC_HANDLE service) {
    const std::wstring executable = install_service_binary();
    const std::wstring binary_path = L"\"" + executable + L"\"";
    configure_firewall_rules(executable);
    if (ChangeServiceConfigW(
            service,
            SERVICE_NO_CHANGE,
            SERVICE_NO_CHANGE,
            SERVICE_NO_CHANGE,
            binary_path.c_str(),
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr) == FALSE) {
        throw ServiceControlError(
            GetLastError(), "ChangeServiceConfigW");
    }
}

ServiceHandle open_or_install_service(AirSpoolServiceAction action) {
    ServiceHandle manager(
        OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (manager.get() == nullptr) {
        throw ServiceControlError(GetLastError(), "OpenSCManagerW");
    }
    ServiceHandle service(OpenServiceW(
        manager.get(), kServiceName, desired_access(action)));
    if (service.get() != nullptr) {
        return service;
    }
    const DWORD open_error = GetLastError();
    if (open_error != ERROR_SERVICE_DOES_NOT_EXIST ||
        action == AirSpoolServiceAction::stop) {
        throw ServiceControlError(open_error, "OpenServiceW(control)");
    }

    ServiceHandle create_manager(OpenSCManagerW(
        nullptr,
        nullptr,
        SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE));
    if (create_manager.get() == nullptr) {
        throw ServiceControlError(
            GetLastError(), "OpenSCManagerW(create)");
    }
    const std::wstring executable = install_service_binary();
    const std::wstring binary_path = L"\"" + executable + L"\"";
    ServiceHandle created(CreateServiceW(
        create_manager.get(),
        kServiceName,
        L"AirSpool Print Service",
        desired_access(action),
        SERVICE_WIN32_OWN_PROCESS,
        SERVICE_AUTO_START,
        SERVICE_ERROR_NORMAL,
        binary_path.c_str(),
        nullptr,
        nullptr,
        nullptr,
        L"NT AUTHORITY\\LocalService",
        nullptr));
    if (created.get() == nullptr) {
        const DWORD create_error = GetLastError();
        if (create_error == ERROR_SERVICE_EXISTS) {
            ServiceHandle raced(OpenServiceW(
                create_manager.get(),
                kServiceName,
                desired_access(action)));
            if (raced.get() != nullptr) {
                return raced;
            }
        }
        throw ServiceControlError(create_error, "CreateServiceW");
    }
    return created;
}

}  // namespace

AirSpoolServiceState query_airspool_service_state() {
    ServiceHandle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (manager.get() == nullptr) {
        throw ServiceControlError(GetLastError(), "OpenSCManagerW");
    }
    ServiceHandle service(OpenServiceW(
        manager.get(), kServiceName, SERVICE_QUERY_STATUS));
    if (service.get() == nullptr) {
        const DWORD error = GetLastError();
        if (error == ERROR_SERVICE_DOES_NOT_EXIST) {
            return AirSpoolServiceState::not_installed;
        }
        throw ServiceControlError(error, "OpenServiceW(query)");
    }
    return map_state(query_status(service.get()).dwCurrentState);
}

void control_airspool_service(AirSpoolServiceAction action) {
    ServiceHandle service = open_or_install_service(action);
    switch (action) {
        case AirSpoolServiceAction::start: {
            SERVICE_STATUS_PROCESS status = query_status(service.get());
            if (status.dwCurrentState == SERVICE_STOP_PENDING) {
                wait_for_state(service.get(), SERVICE_STOPPED);
                status = query_status(service.get());
            }
            if (status.dwCurrentState == SERVICE_STOPPED) {
                refresh_service_binary(service.get());
            }
            start_service(service.get());
            break;
        }
        case AirSpoolServiceAction::stop:
            stop_service(service.get());
            break;
        case AirSpoolServiceAction::restart:
            stop_service(service.get());
            refresh_service_binary(service.get());
            start_service(service.get());
            break;
    }
}

void launch_elevated_service_control(AirSpoolServiceAction action) {
    std::wstring helper = current_executable_path();
    const std::size_t separator = helper.find_last_of(L"\\/");
    if (separator == std::wstring::npos) {
        throw ServiceControlError(
            ERROR_PATH_NOT_FOUND, "service control helper path");
    }
    helper.resize(separator + 1);
    helper.append(L"AirSpoolServiceControl.exe");
    if (GetFileAttributesW(helper.c_str()) == INVALID_FILE_ATTRIBUTES) {
        throw ServiceControlError(
            ERROR_FILE_NOT_FOUND,
            "AirSpoolServiceControl.exe beside AirSpool.exe");
    }
    const std::wstring parameters = service_action_argument(action);
    SHELLEXECUTEINFOW execute{};
    execute.cbSize = sizeof(execute);
    execute.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    execute.lpVerb = L"runas";
    execute.lpFile = helper.c_str();
    execute.lpParameters = parameters.c_str();
    execute.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&execute) == FALSE) {
        throw ServiceControlError(GetLastError(), "ShellExecuteExW(runas)");
    }
    if (execute.hProcess == nullptr) {
        throw ServiceControlError(
            ERROR_INVALID_HANDLE, "ShellExecuteExW(runas process)");
    }
    const DWORD wait = WaitForSingleObject(
        execute.hProcess, kElevationTimeoutMs);
    if (wait != WAIT_OBJECT_0) {
        CloseHandle(execute.hProcess);
        throw ServiceControlError(
            wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError(),
            "WaitForSingleObject(service control helper)");
    }
    DWORD exit_code = ERROR_GEN_FAILURE;
    if (GetExitCodeProcess(execute.hProcess, &exit_code) == FALSE) {
        const DWORD error = GetLastError();
        CloseHandle(execute.hProcess);
        throw ServiceControlError(
            error, "GetExitCodeProcess(service control helper)");
    }
    CloseHandle(execute.hProcess);
    if (exit_code != 0) {
        throw ServiceControlError(
            ERROR_FUNCTION_FAILED, "AirSpoolServiceControl.exe");
    }
}

const wchar_t* service_action_argument(
    AirSpoolServiceAction action) noexcept {
    switch (action) {
        case AirSpoolServiceAction::start:
            return L"start";
        case AirSpoolServiceAction::stop:
            return L"stop";
        case AirSpoolServiceAction::restart:
            return L"restart";
    }
    return L"start";
}

const char* service_state_name(AirSpoolServiceState state) noexcept {
    switch (state) {
        case AirSpoolServiceState::not_installed:
            return "Not installed";
        case AirSpoolServiceState::stopped:
            return "Stopped";
        case AirSpoolServiceState::start_pending:
            return "Starting";
        case AirSpoolServiceState::stop_pending:
            return "Stopping";
        case AirSpoolServiceState::console_running:
            return "Console mode";
        case AirSpoolServiceState::running:
            return "Running";
        case AirSpoolServiceState::paused:
            return "Paused";
        case AirSpoolServiceState::unknown:
            return "Unknown";
    }
    return "Unknown";
}

}  // namespace airspool
