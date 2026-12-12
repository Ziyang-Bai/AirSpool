#include "service_runtime.hpp"

#include <airspool/logger.hpp>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <Sddl.h>

#include <algorithm>
#include <cstdint>
#include <exception>
#include <stdexcept>
#include <limits>
#include <string>
#include <utility>

namespace airspool::service {
namespace {

ControlFrame response_frame(
    const ControlFrame& request,
    std::uint32_t status,
    std::string message,
    std::vector<std::uint8_t> payload = {}) {
    ControlResponse response;
    response.status = status;
    response.message = std::move(message);
    response.payload = std::move(payload);
    ControlFrame frame;
    frame.version = kControlVersion;
    frame.opcode = request.opcode | kControlResponseBit;
    frame.request_id = request.request_id;
    frame.payload = encode_control_response(response);
    return frame;
}

bool active_job(const JobRecord& job) {
    return job.state == JobState::pending ||
        job.state == JobState::processing ||
        job.state == JobState::processing_stopped;
}

std::vector<std::uint8_t> read_log_tail(
    const std::wstring& data_root) {
    constexpr std::uint64_t maximum_bytes = 512 * 1024;
    const std::wstring path =
        data_root + L"\\logs\\airspool.log";
    HANDLE file = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND) {
            return {};
        }
        throw std::runtime_error("Unable to open the AirSpool log.");
    }
    LARGE_INTEGER size{};
    if (GetFileSizeEx(file, &size) == FALSE ||
        size.QuadPart < 0) {
        CloseHandle(file);
        throw std::runtime_error("Unable to read the AirSpool log size.");
    }
    const std::uint64_t file_size =
        static_cast<std::uint64_t>(size.QuadPart);
    const std::uint64_t offset =
        file_size > maximum_bytes ? file_size - maximum_bytes : 0;
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    if (SetFilePointerEx(
            file, position, nullptr, FILE_BEGIN) == FALSE) {
        CloseHandle(file);
        throw std::runtime_error("Unable to seek the AirSpool log.");
    }
    std::vector<std::uint8_t> result(
        static_cast<std::size_t>(file_size - offset));
    std::size_t consumed = 0;
    while (consumed < result.size()) {
        DWORD amount = 0;
        const DWORD request = static_cast<DWORD>(
            std::min<std::size_t>(
                result.size() - consumed,
                std::numeric_limits<DWORD>::max()));
        if (ReadFile(
                file,
                result.data() + consumed,
                request,
                &amount,
                nullptr) == FALSE) {
            CloseHandle(file);
            throw std::runtime_error("Unable to read the AirSpool log.");
        }
        if (amount == 0) {
            break;
        }
        consumed += amount;
    }
    CloseHandle(file);
    result.resize(consumed);
    if (offset != 0) {
        const auto newline =
            std::find(result.begin(), result.end(), '\n');
        if (newline == result.end()) {
            result.clear();
        } else {
            result.erase(result.begin(), newline + 1);
        }
    }
    return result;
}


void apply_sddl(const std::wstring& path, const wchar_t* sddl) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl, SDDL_REVISION_1, &descriptor, nullptr) == FALSE) {
        throw std::runtime_error("Unable to create AirSpool directory ACL.");
    }
    const BOOL result = SetFileSecurityW(
        path.c_str(),
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        descriptor);
    LocalFree(descriptor);
    if (result == FALSE) {
        throw std::runtime_error("Unable to apply AirSpool directory ACL.");
    }
}

void secure_data_directories(const std::wstring& root) {
    constexpr wchar_t root_sddl[] =
        L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"
        L"(A;OICI;0x1301bf;;;LS)(A;OICI;GRGX;;;BU)";
    constexpr wchar_t private_sddl[] =
        L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"
        L"(A;OICI;0x1301bf;;;LS)";
    apply_sddl(root, root_sddl);
    apply_sddl(root + L"\\spool", private_sddl);
    apply_sddl(root + L"\\jobs", private_sddl);
}
}  // namespace

ServiceRuntime::ServiceRuntime(std::wstring data_root)
    : requested_data_root_(std::move(data_root)) {}
ServiceRuntime::~ServiceRuntime() { stop(); }

void ServiceRuntime::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_) return;
    data_root_ = requested_data_root_.empty()
        ? default_data_root()
        : requested_data_root_;
    config_path_ = data_root_ + L"\\airspool.ini";
    config_ = load_config(config_path_);
    save_config(config_path_, config_);
    initialize_logger(data_root_, config_.log_level);
    printer_backend_ = make_windows_printer_backend();
    runtime_ = std::make_unique<Runtime>();
    try {
        runtime_->start(config_, *printer_backend_, data_root_);
        if (requested_data_root_.empty()) {
            secure_data_directories(data_root_);
        }
        pipe_.start([this](const ControlFrame& request) {
            return process(request);
        });
        running_ = true;
        log(LogLevel::info, L"service", L"AirSpool service runtime started.");
    } catch (...) {
        runtime_.reset();
        printer_backend_.reset();
        shutdown_logger();
        throw;
    }
}

void ServiceRuntime::stop() noexcept {
    pipe_.stop();
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_ && !runtime_) return;
    if (runtime_) {
        runtime_->stop();
        runtime_.reset();
    }
    printer_backend_.reset();
    running_ = false;
    log(LogLevel::info, L"service", L"AirSpool service runtime stopped.");
    shutdown_logger();
}

ControlState ServiceRuntime::state() {
    ControlState snapshot;
    snapshot.config = config_;
    snapshot.printers = printer_backend_->enumerate();
    snapshot.jobs = runtime_->jobs();
    snapshot.discovery_error = runtime_->discovery_error();
    return snapshot;
}

void ServiceRuntime::replace_config(const AppConfig& replacement) {
    const std::vector<JobRecord> jobs = runtime_->jobs();
    if (std::any_of(jobs.begin(), jobs.end(), active_job)) {
        throw std::runtime_error(
            "Settings cannot change while a print job is active.");
    }
    const AppConfig previous = config_;
    runtime_->stop();
    try {
        save_config(config_path_, replacement);
        auto next = std::make_unique<Runtime>();
        next->start(replacement, *printer_backend_, data_root_);
        runtime_ = std::move(next);
        config_ = replacement;
        set_log_level(config_.log_level);
    } catch (...) {
        try {
            save_config(config_path_, previous);
            runtime_ = std::make_unique<Runtime>();
            runtime_->start(previous, *printer_backend_, data_root_);
            config_ = previous;
        } catch (...) {
            runtime_.reset();
        }
        throw;
    }
}

ControlFrame ServiceRuntime::process(const ControlFrame& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (request.version != kControlVersion) {
        return response_frame(request, 1, "Unsupported control protocol version.");
    }
    try {
        switch (static_cast<ControlOpcode>(request.opcode)) {
            case ControlOpcode::get_state:
            case ControlOpcode::list_jobs:
                if (!request.payload.empty()) {
                    throw std::runtime_error("Request payload must be empty.");
                }
                return response_frame(
                    request,
                    0,
                    "OK",
                    encode_control_state(state()));
            case ControlOpcode::get_logs:
                if (!request.payload.empty()) {
                    throw std::runtime_error(
                        "Request payload must be empty.");
                }
                return response_frame(
                    request,
                    0,
                    "OK",
                    read_log_tail(data_root_));
            case ControlOpcode::clear_logs:
                if (!request.payload.empty()) {
                    throw std::runtime_error(
                        "Request payload must be empty.");
                }
                clear_log();
                log(
                    LogLevel::info,
                    L"service",
                    L"Log cleared by control client.");
                return response_frame(request, 0, "OK");
            case ControlOpcode::update_settings: {
                const ControlSettings settings = decode_control_settings(
                    {request.payload.data(), request.payload.size()});
                AppConfig updated = config_;
                updated.listen_port = settings.listen_port;
                updated.log_level = settings.log_level;
                replace_config(updated);
                return response_frame(request, 0, "OK");
            }
            case ControlOpcode::set_printer_shared: {
                const ControlPrinterShare share = decode_control_printer_share(
                    {request.payload.data(), request.payload.size()});
                const auto available = printer_backend_->enumerate();
                if (std::none_of(
                        available.begin(),
                        available.end(),
                        [&share](const PrinterInfo& printer) {
                            return printer.name == share.queue_name;
                        })) {
                    throw std::runtime_error("Windows printer queue was not found.");
                }
                AppConfig updated = config_;
                auto configured = std::find_if(
                    updated.printers.begin(),
                    updated.printers.end(),
                    [&share](const SharedPrinterConfig& printer) {
                        return printer.queue_name == share.queue_name;
                    });
                if (configured == updated.printers.end()) {
                    if (!share.enabled) {
                        return response_frame(request, 0, "OK");
                    }
                    updated.printers.push_back({
                        share.queue_name,
                        generate_resource_id(share.queue_name, updated),
                        generate_uuid(),
                        true});
                } else {
                    configured->enabled = share.enabled;
                }
                replace_config(updated);
                return response_frame(request, 0, "OK");
            }
            case ControlOpcode::reset_printer_identity: {
                const std::wstring queue_name =
                    decode_control_printer_name(
                        {request.payload.data(),
                         request.payload.size()});
                AppConfig updated = config_;
                const auto configured = std::find_if(
                    updated.printers.begin(),
                    updated.printers.end(),
                    [&queue_name](
                        const SharedPrinterConfig& printer) {
                        return printer.queue_name == queue_name;
                    });
                if (configured == updated.printers.end() ||
                    !configured->enabled) {
                    throw std::runtime_error(
                        "The printer is not shared.");
                }
                configured->uuid = generate_uuid();
                replace_config(updated);
                log(
                    LogLevel::info,
                    L"discovery",
                    L"Reset AirPrint identity for '" +
                        queue_name + L"'.");
                return response_frame(request, 0, "OK");
            }
            case ControlOpcode::refresh_printers:
                if (!request.payload.empty()) {
                    throw std::runtime_error("Request payload must be empty.");
                }
                replace_config(config_);
                return response_frame(request, 0, "OK");
        }
        return response_frame(request, 1, "Unknown control opcode.");
    } catch (const std::exception& error) {
        return response_frame(request, 1, error.what());
    }
}

}  // namespace airspool::service
