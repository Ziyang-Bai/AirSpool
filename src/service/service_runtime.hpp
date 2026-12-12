#pragma once

#include <airspool/config.hpp>
#include <airspool/control.hpp>
#include <airspool/printer.hpp>
#include <airspool/runtime.hpp>

#include "control_pipe.hpp"

#include <memory>
#include <mutex>
#include <string>

namespace airspool::service {

class ServiceRuntime final {
public:
    explicit ServiceRuntime(std::wstring data_root = {});
    ~ServiceRuntime();

    void start();
    void stop() noexcept;

private:
    ControlFrame process(const ControlFrame& request);
    ControlState state();
    void replace_config(const AppConfig& replacement);

    std::wstring requested_data_root_;
    std::mutex mutex_;
    std::wstring data_root_;
    std::wstring config_path_;
    AppConfig config_;
    std::unique_ptr<IPrinterBackend> printer_backend_;
    std::unique_ptr<Runtime> runtime_;
    ControlPipeServer pipe_;
    bool running_{false};
};

}  // namespace airspool::service
