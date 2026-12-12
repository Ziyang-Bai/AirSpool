#pragma once
#include <airspool/print_options.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace airspool {

enum class JobState : std::int32_t {
    pending = 3,
    processing = 5,
    processing_stopped = 6,
    canceled = 7,
    aborted = 8,
    completed = 9,
};

struct JobRecord {
    std::uint32_t job_id{0};
    std::string printer_resource;
    std::wstring queue_name;
    std::string requesting_user;
    std::string document_name;
    std::string document_format;
    JobState state{JobState::pending};
    std::vector<std::string> state_reasons;
    std::uint64_t created_unix_seconds{0};
    std::uint32_t windows_job_id{0};
    std::wstring spool_path;
    std::int32_t impressions_completed{0};
    PrintOptions options;
};

class JobStore final {
public:
    explicit JobStore(std::wstring data_root);
    ~JobStore();

    JobStore(const JobStore&) = delete;
    JobStore& operator=(const JobStore&) = delete;

    void initialize();
    [[nodiscard]] std::uint32_t reserve_job_id();
    void add(JobRecord job);
    void update(const JobRecord& job);
    [[nodiscard]] std::optional<JobRecord> get(std::uint32_t job_id) const;
    [[nodiscard]] std::vector<JobRecord> list() const;
    void remove(std::uint32_t job_id);

    [[nodiscard]] const std::wstring& spool_directory() const noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] std::uint64_t unix_time_now();

}  // namespace airspool
