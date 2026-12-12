#pragma once

#include <airspool/job.hpp>
#include <airspool/print_options.hpp>

#include <cstdint>
#include <memory>

namespace airspool {


class JobExecutor final {
public:
    explicit JobExecutor(JobStore& jobs);
    ~JobExecutor();

    JobExecutor(const JobExecutor&) = delete;
    JobExecutor& operator=(const JobExecutor&) = delete;

    void start();
    void enqueue(std::uint32_t job_id);
    void cancel(std::uint32_t job_id);
    void stop() noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace airspool
