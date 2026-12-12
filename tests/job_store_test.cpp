#include <airspool/job.hpp>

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

namespace {

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

void cleanup(const std::wstring& root) {
    DeleteFileW((root + L"\\jobs\\1.meta").c_str());
    DeleteFileW((root + L"\\jobs\\2.meta").c_str());
    DeleteFileW((root + L"\\jobs\\next-id").c_str());
    DeleteFileW((root + L"\\spool\\1.job").c_str());
    DeleteFileW((root + L"\\spool\\2.job").c_str());
    RemoveDirectoryW((root + L"\\jobs").c_str());
    RemoveDirectoryW((root + L"\\spool").c_str());
    RemoveDirectoryW(root.c_str());
}

}  // namespace

int main() {
    wchar_t temporary[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temporary);
    const std::wstring root = std::wstring(temporary) +
        L"AirSpoolJobStoreTest-" + std::to_wstring(GetCurrentProcessId());
    cleanup(root);

    try {
        {
            airspool::JobStore store(root);
            store.initialize();
            const std::uint32_t id = store.reserve_job_id();
            if (id != 1) {
                return fail("first job ID is not 1");
            }
            airspool::JobRecord job;
            job.job_id = id;
            job.printer_resource = "test-printer";
            job.queue_name = L"Test Printer";
            job.requesting_user = "user";
            job.document_name = "test.pdf";
            job.document_format = "application/pdf";
            job.state_reasons = {"none"};
            job.created_unix_seconds = airspool::unix_time_now();
            job.spool_path = store.spool_directory() + L"\\1.job";
            store.add(job);
        }

        {
            airspool::JobStore reloaded(root);
            reloaded.initialize();
            const auto job = reloaded.get(1);
            if (!job.has_value() || job->document_name != "test.pdf" ||
                job->state != airspool::JobState::pending) {
                return fail("job metadata did not survive restart");
            }
            if (reloaded.reserve_job_id() != 2) {
                return fail("next job ID did not survive restart");
            }
            airspool::JobRecord completed = *job;
            completed.state = airspool::JobState::completed;
            completed.state_reasons = {"job-completed-successfully"};
            completed.impressions_completed = 1;
            reloaded.update(completed);
            const auto updated = reloaded.get(1);
            if (!updated.has_value() ||
                updated->state != airspool::JobState::completed ||
                updated->impressions_completed != 1) {
                return fail("job state update was not persisted");
            }
            reloaded.remove(1);
            if (reloaded.get(1).has_value()) {
                return fail("job removal failed");
            }
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        cleanup(root);
        return EXIT_FAILURE;
    }

    cleanup(root);
    std::cout << "Job store contract passed.\n";
    return EXIT_SUCCESS;
}
