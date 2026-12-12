#pragma once

#include <airspool/config.hpp>
#include <airspool/job.hpp>
#include <airspool/printer.hpp>

#include <cstdint>
#include <memory>

#include <string>
namespace airspool {

class Runtime final {
public:
    Runtime();
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
    void start(
        const AppConfig& config,
        IPrinterBackend& printer_backend,
        const std::wstring& data_root);
    void stop() noexcept;
    [[nodiscard]] std::vector<JobRecord> jobs() const;
    void cancel_job(std::uint32_t job_id);

    [[nodiscard]] std::string discovery_error() const;
    [[nodiscard]] bool running() const noexcept;
    [[nodiscard]] std::uint16_t port() const noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace airspool
