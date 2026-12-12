#include <airspool/job.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <ShlObj.h>

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace airspool {
namespace {

[[noreturn]] void throw_windows_error(const char* operation, DWORD error) {
    throw std::system_error(
        static_cast<int>(error), std::system_category(), operation);
}

void ensure_directory(const std::wstring& path) {
    const int result = SHCreateDirectoryExW(nullptr, path.c_str(), nullptr);
    if (result != ERROR_SUCCESS && result != ERROR_ALREADY_EXISTS &&
        result != ERROR_FILE_EXISTS) {
        throw_windows_error("SHCreateDirectoryExW(job store)", result);
    }
}

std::string escape(const std::string& value) {
    std::string output;
    for (const char character : value) {
        switch (character) {
            case '\\':
                output += "\\\\";
                break;
            case '\n':
                output += "\\n";
                break;
            case '\r':
                output += "\\r";
                break;
            default:
                output.push_back(character);
                break;
        }
    }
    return output;
}

std::string unescape(const std::string& value) {
    std::string output;
    for (std::size_t index = 0; index < value.size(); ++index) {
        if (value[index] != '\\') {
            output.push_back(value[index]);
            continue;
        }
        if (++index == value.size()) {
            throw std::runtime_error("invalid job metadata escape");
        }
        if (value[index] == '\\') {
            output.push_back('\\');
        } else if (value[index] == 'n') {
            output.push_back('\n');
        } else if (value[index] == 'r') {
            output.push_back('\r');
        } else {
            throw std::runtime_error("invalid job metadata escape");
        }
    }
    return output;
}

std::string wide_to_utf8(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(
        CP_UTF8,
        WC_ERR_INVALID_CHARS,
        value.data(),
        static_cast<int>(value.size()),
        nullptr,
        0,
        nullptr,
        nullptr);
    if (size <= 0) {
        throw std::runtime_error("job queue name is not valid Unicode");
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(
        CP_UTF8,
        WC_ERR_INVALID_CHARS,
        value.data(),
        static_cast<int>(value.size()),
        result.data(),
        size,
        nullptr,
        nullptr);
    return result;
}

std::wstring utf8_to_wide(const std::string& value) {
    if (value.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        value.data(),
        static_cast<int>(value.size()),
        nullptr,
        0);
    if (size <= 0) {
        throw std::runtime_error("job queue name is not valid UTF-8");
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        value.data(),
        static_cast<int>(value.size()),
        result.data(),
        size);
    return result;
}

std::string read_text(const std::wstring& path, bool& missing) {
    missing = false;
    HANDLE file = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            missing = true;
            return {};
        }
        throw_windows_error("CreateFileW(job read)", error);
    }
    LARGE_INTEGER size{};
    if (GetFileSizeEx(file, &size) == FALSE || size.QuadPart < 0 ||
        size.QuadPart > 1024 * 1024) {
        const DWORD error = GetLastError();
        CloseHandle(file);
        if (error != ERROR_SUCCESS) {
            throw_windows_error("GetFileSizeEx(job)", error);
        }
        throw std::runtime_error("job metadata exceeds 1 MiB");
    }
    std::string result(static_cast<std::size_t>(size.QuadPart), '\0');
    std::size_t offset = 0;
    while (offset < result.size()) {
        DWORD copied = 0;
        if (ReadFile(
                file,
                result.data() + offset,
                static_cast<DWORD>(result.size() - offset),
                &copied,
                nullptr) == FALSE ||
            copied == 0) {
            const DWORD error = GetLastError();
            CloseHandle(file);
            throw_windows_error("ReadFile(job)", error);
        }
        offset += copied;
    }
    CloseHandle(file);
    return result;
}

void write_atomic(const std::wstring& path, const std::string& content) {
    const std::wstring temporary = path + L".tmp";
    HANDLE file = CreateFileW(
        temporary.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        throw_windows_error("CreateFileW(job write)", GetLastError());
    }
    DWORD written = 0;
    if (!content.empty() &&
        (WriteFile(
             file,
             content.data(),
             static_cast<DWORD>(content.size()),
             &written,
             nullptr) == FALSE ||
         written != content.size())) {
        const DWORD error = GetLastError();
        CloseHandle(file);
        DeleteFileW(temporary.c_str());
        throw_windows_error("WriteFile(job)", error);
    }
    if (FlushFileBuffers(file) == FALSE) {
        const DWORD error = GetLastError();
        CloseHandle(file);
        DeleteFileW(temporary.c_str());
        throw_windows_error("FlushFileBuffers(job)", error);
    }
    CloseHandle(file);
    if (MoveFileExW(
            temporary.c_str(),
            path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
        const DWORD error = GetLastError();
        DeleteFileW(temporary.c_str());
        throw_windows_error("MoveFileExW(job)", error);
    }
}

std::uint64_t parse_unsigned(const std::string& value) {
    std::size_t consumed = 0;
    const unsigned long long parsed = std::stoull(value, &consumed);
    if (consumed != value.size()) {
        throw std::runtime_error("invalid numeric job metadata");
    }
    return parsed;
}

bool terminal(JobState state) {
    return state == JobState::canceled || state == JobState::aborted ||
        state == JobState::completed;
}

}  // namespace

class JobStore::Impl final {
public:
    explicit Impl(std::wstring root)
        : root_(std::move(root)),
          jobs_directory_(root_ + L"\\jobs"),
          spool_directory_(root_ + L"\\spool") {}

    void initialize() {
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_directory(root_);
        ensure_directory(jobs_directory_);
        ensure_directory(spool_directory_);
        jobs_.clear();
        load_next_id();
        load_jobs();
        clean_parts();
        trim_history();
    }

    std::uint32_t reserve_job_id() {
        std::lock_guard<std::mutex> lock(mutex_);
        for (std::uint32_t attempts = 0; attempts < 0x7FFFFFFEU; ++attempts) {
            const std::uint32_t candidate = next_id_;
            ++next_id_;
            if (next_id_ == 0 || next_id_ > 0x7FFFFFFFU) {
                next_id_ = 1;
            }
            if (jobs_.count(candidate) == 0) {
                write_atomic(
                    jobs_directory_ + L"\\next-id",
                    std::to_string(next_id_) + "\r\n");
                return candidate;
            }
        }
        throw std::runtime_error("no IPP job IDs are available");
    }

    void add(JobRecord job) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (job.job_id == 0 || jobs_.count(job.job_id) != 0) {
            throw std::invalid_argument("invalid or duplicate job ID");
        }
        save(job);
        jobs_.emplace(job.job_id, std::move(job));
        trim_history();
    }

    void update(const JobRecord& job) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (jobs_.count(job.job_id) == 0) {
            throw std::invalid_argument("job does not exist");
        }
        save(job);
        jobs_[job.job_id] = job;
        trim_history();
    }

    std::optional<JobRecord> get(std::uint32_t job_id) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = jobs_.find(job_id);
        return found == jobs_.end()
            ? std::optional<JobRecord>{}
            : std::optional<JobRecord>{found->second};
    }

    std::vector<JobRecord> list() const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<JobRecord> result;
        result.reserve(jobs_.size());
        for (const auto& item : jobs_) {
            result.push_back(item.second);
        }
        return result;
    }

    void remove(std::uint32_t job_id) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = jobs_.find(job_id);
        if (found == jobs_.end()) {
            return;
        }
        if (!found->second.spool_path.empty()) {
            DeleteFileW(found->second.spool_path.c_str());
        }
        DeleteFileW(metadata_path(job_id).c_str());
        jobs_.erase(found);
    }

    const std::wstring& spool_directory() const noexcept {
        return spool_directory_;
    }

private:
    std::wstring metadata_path(std::uint32_t job_id) const {
        return jobs_directory_ + L"\\" + std::to_wstring(job_id) + L".meta";
    }

    void load_next_id() {
        bool missing = false;
        const std::string value = read_text(
            jobs_directory_ + L"\\next-id", missing);
        if (missing) {
            next_id_ = 1;
            write_atomic(jobs_directory_ + L"\\next-id", "1\r\n");
            return;
        }
        const std::uint64_t parsed = parse_unsigned(value.substr(0, value.find_first_of("\r\n")));
        if (parsed == 0 || parsed > 0x7FFFFFFFU) {
            throw std::runtime_error("next job ID is invalid");
        }
        next_id_ = static_cast<std::uint32_t>(parsed);
    }

    void load_jobs() {
        const std::wstring pattern = jobs_directory_ + L"\\*.meta";
        WIN32_FIND_DATAW data{};
        HANDLE search = FindFirstFileW(pattern.c_str(), &data);
        if (search == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_FILE_NOT_FOUND) {
                return;
            }
            throw_windows_error("FindFirstFileW(jobs)", GetLastError());
        }
        do {
            try {
                const std::wstring path = jobs_directory_ + L"\\" + data.cFileName;
                bool missing = false;
                JobRecord job = parse(read_text(path, missing));
                job.spool_path = spool_directory_ + L"\\" +
                    std::to_wstring(job.job_id) + L".job";
                jobs_[job.job_id] = std::move(job);
            } catch (const std::exception&) {
                FindClose(search);
                throw;
            }
        } while (FindNextFileW(search, &data) != FALSE);
        const DWORD error = GetLastError();
        FindClose(search);
        if (error != ERROR_NO_MORE_FILES) {
            throw_windows_error("FindNextFileW(jobs)", error);
        }
    }

    JobRecord parse(const std::string& content) const {
        JobRecord job;
        std::map<std::string, std::string> values;
        std::istringstream input(content);
        std::string line;
        while (std::getline(input, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty()) {
                continue;
            }
            const std::size_t equals = line.find('=');
            if (equals == std::string::npos ||
                !values.emplace(line.substr(0, equals), line.substr(equals + 1)).second) {
                throw std::runtime_error("invalid job metadata");
            }
        }
        job.job_id = static_cast<std::uint32_t>(parse_unsigned(values.at("job_id")));
        job.printer_resource = unescape(values.at("printer_resource"));
        job.queue_name =
            utf8_to_wide(unescape(values.at("queue_name")));
        job.requesting_user = unescape(values.at("requesting_user"));
        job.document_name = unescape(values.at("document_name"));
        job.document_format = values.at("document_format");
        job.state = static_cast<JobState>(parse_unsigned(values.at("state")));
        job.created_unix_seconds = parse_unsigned(values.at("created"));
        job.windows_job_id = static_cast<std::uint32_t>(
            parse_unsigned(values.at("windows_job_id")));
        job.impressions_completed = static_cast<std::int32_t>(
            parse_unsigned(values.at("impressions_completed")));
        std::istringstream reasons(values.at("state_reasons"));
        std::string reason;
        const std::string media = unescape(values.at("media"));
        if (!media.empty()) {
            job.options.media_keyword = media;
        }
        job.options.orientation = static_cast<PrintOrientation>(
            parse_unsigned(values.at("orientation")));
        job.options.copies = static_cast<std::int32_t>(
            parse_unsigned(values.at("copies")));
        job.options.color_mode = static_cast<PrintColorMode>(
            parse_unsigned(values.at("color_mode")));
        job.options.sides = static_cast<PrintSides>(
            parse_unsigned(values.at("sides")));
        const std::uint64_t x_dpi = parse_unsigned(values.at("x_dpi"));
        const std::uint64_t y_dpi = parse_unsigned(values.at("y_dpi"));
        if (x_dpi != 0 && y_dpi != 0) {
            job.options.x_dpi = static_cast<std::int32_t>(x_dpi);
            job.options.y_dpi = static_cast<std::int32_t>(y_dpi);
        }
        while (std::getline(reasons, reason, ',')) {
            if (!reason.empty()) {
                job.state_reasons.push_back(reason);
            }
        }
        return job;
    }

    void save(const JobRecord& job) const {
        std::ostringstream output;
        output << "job_id=" << job.job_id << "\r\n"
               << "printer_resource=" << escape(job.printer_resource) << "\r\n"
               << "queue_name=" << escape(wide_to_utf8(job.queue_name)) << "\r\n"
               << "requesting_user=" << escape(job.requesting_user) << "\r\n"
               << "document_name=" << escape(job.document_name) << "\r\n"
               << "document_format=" << job.document_format << "\r\n"
               << "state=" << static_cast<std::int32_t>(job.state) << "\r\n"
               << "created=" << job.created_unix_seconds << "\r\n"
               << "windows_job_id=" << job.windows_job_id << "\r\n"
               << "impressions_completed=" << job.impressions_completed << "\r\n"
               << "media="
               << escape(job.options.media_keyword.value_or("")) << "\r\n"
               << "orientation="
               << static_cast<int>(job.options.orientation) << "\r\n"
               << "copies=" << job.options.copies << "\r\n"
               << "color_mode=" << static_cast<int>(job.options.color_mode)
               << "\r\n"
               << "sides=" << static_cast<int>(job.options.sides) << "\r\n"
               << "x_dpi=" << job.options.x_dpi.value_or(0) << "\r\n"
               << "y_dpi=" << job.options.y_dpi.value_or(0) << "\r\n"
               << "state_reasons=";
        for (std::size_t index = 0; index < job.state_reasons.size(); ++index) {
            if (index != 0) {
                output << ',';
            }
            output << job.state_reasons[index];
        }
        output << "\r\n";
        write_atomic(metadata_path(job.job_id), output.str());
    }

    void clean_parts() {
        const std::wstring pattern = spool_directory_ + L"\\*.part";
        WIN32_FIND_DATAW data{};
        HANDLE search = FindFirstFileW(pattern.c_str(), &data);
        if (search == INVALID_HANDLE_VALUE) {
            return;
        }
        FILETIME now_filetime{};
        GetSystemTimeAsFileTime(&now_filetime);
        ULARGE_INTEGER now{};
        now.LowPart = now_filetime.dwLowDateTime;
        now.HighPart = now_filetime.dwHighDateTime;
        constexpr std::uint64_t day = 24ULL * 60ULL * 60ULL * 10000000ULL;
        do {
            ULARGE_INTEGER modified{};
            modified.LowPart = data.ftLastWriteTime.dwLowDateTime;
            modified.HighPart = data.ftLastWriteTime.dwHighDateTime;
            if (now.QuadPart > modified.QuadPart + day) {
                DeleteFileW((spool_directory_ + L"\\" + data.cFileName).c_str());
            }
        } while (FindNextFileW(search, &data) != FALSE);
        FindClose(search);
    }

    void trim_history() {
        std::vector<std::uint32_t> terminal_jobs;
        const std::uint64_t cutoff = unix_time_now() - 24ULL * 60ULL * 60ULL;
        for (const auto& item : jobs_) {
            if (terminal(item.second.state)) {
                terminal_jobs.push_back(item.first);
            }
        }
        for (const std::uint32_t id : terminal_jobs) {
            const auto found = jobs_.find(id);
            if (found != jobs_.end() && found->second.created_unix_seconds < cutoff) {
                DeleteFileW(metadata_path(id).c_str());
                jobs_.erase(found);
            }
        }
        terminal_jobs.clear();
        for (const auto& item : jobs_) {
            if (terminal(item.second.state)) {
                terminal_jobs.push_back(item.first);
            }
        }
        while (terminal_jobs.size() > 100) {
            const std::uint32_t id = terminal_jobs.front();
            terminal_jobs.erase(terminal_jobs.begin());
            DeleteFileW(metadata_path(id).c_str());
            jobs_.erase(id);
        }
    }

    std::wstring root_;
    std::wstring jobs_directory_;
    std::wstring spool_directory_;
    mutable std::mutex mutex_;
    std::map<std::uint32_t, JobRecord> jobs_;
    std::uint32_t next_id_{1};
};

JobStore::JobStore(std::wstring data_root)
    : impl_(std::make_unique<Impl>(std::move(data_root))) {}
JobStore::~JobStore() = default;

void JobStore::initialize() { impl_->initialize(); }
std::uint32_t JobStore::reserve_job_id() { return impl_->reserve_job_id(); }
void JobStore::add(JobRecord job) { impl_->add(std::move(job)); }
void JobStore::update(const JobRecord& job) { impl_->update(job); }
std::optional<JobRecord> JobStore::get(std::uint32_t job_id) const {
    return impl_->get(job_id);
}
std::vector<JobRecord> JobStore::list() const { return impl_->list(); }
void JobStore::remove(std::uint32_t job_id) { impl_->remove(job_id); }
const std::wstring& JobStore::spool_directory() const noexcept {
    return impl_->spool_directory();
}

std::uint64_t unix_time_now() {
    return static_cast<std::uint64_t>(std::time(nullptr));
}

}  // namespace airspool
