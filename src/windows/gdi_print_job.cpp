#include <airspool/render.hpp>
#include <airspool/logger.hpp>

#include "../render/render_internal.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <Winspool.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <cwctype>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace airspool {
namespace {

class Canceled final : public std::runtime_error {
public:
    Canceled() : std::runtime_error("print job canceled") {}
};

std::wstring error_to_wide(const char* value) {
    if (value == nullptr || *value == '\0') {
        return L"unknown error";
    }
    const int required = MultiByteToWideChar(
        CP_ACP, 0, value, -1, nullptr, 0);
    if (required <= 1) {
        return L"unknown error";
    }
    std::wstring result(
        static_cast<std::size_t>(required), L'\0');
    if (MultiByteToWideChar(
            CP_ACP,
            0,
            value,
            -1,
            result.data(),
            required) != required) {
        return L"unknown error";
    }
    result.pop_back();
    return result;
}

class PrinterHandle final {
public:
    explicit PrinterHandle(const std::wstring& queue) {
        if (OpenPrinterW(
                const_cast<LPWSTR>(queue.c_str()), &handle_, nullptr) == FALSE) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "OpenPrinterW(print)");
        }
    }
    ~PrinterHandle() {
        if (handle_ != nullptr) {
            ClosePrinter(handle_);
        }
    }
    HANDLE get() const noexcept { return handle_; }

private:
    HANDLE handle_{nullptr};
};

struct PrinterProperties {
    std::wstring port_name;
    std::wstring driver_name;
};

PrinterProperties printer_properties(HANDLE printer) {
    DWORD required = 0;
    GetPrinterW(printer, 2, nullptr, 0, &required);
    if (required == 0 || GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        throw std::system_error(
            static_cast<int>(GetLastError()),
            std::system_category(),
            "GetPrinterW(size)");
    }
    std::vector<std::uint8_t> bytes(required);
    if (GetPrinterW(
            printer,
            2,
            bytes.data(),
            static_cast<DWORD>(bytes.size()),
            &required) == FALSE) {
        throw std::system_error(
            static_cast<int>(GetLastError()),
            std::system_category(),
            "GetPrinterW");
    }
    const auto* info =
        reinterpret_cast<const PRINTER_INFO_2W*>(bytes.data());
    return {
        info->pPortName == nullptr ? L"" : info->pPortName,
        info->pDriverName == nullptr ? L"" : info->pDriverName};
}

WORD paper_id_from_keyword(const std::string& keyword) {
    if (keyword == "na_letter_8.5x11in") return DMPAPER_LETTER;
    if (keyword == "na_legal_8.5x14in") return DMPAPER_LEGAL;
    if (keyword == "na_executive_7.25x10.5in") return DMPAPER_EXECUTIVE;
    if (keyword == "iso_a3_297x420mm") return DMPAPER_A3;
    if (keyword == "iso_a4_210x297mm") return DMPAPER_A4;
    if (keyword == "iso_a5_148x210mm") return DMPAPER_A5;
    if (keyword == "jis_b4_257x364mm") return DMPAPER_B4;
    if (keyword == "jis_b5_182x257mm") return DMPAPER_B5;
    if (keyword == "na_number-10_4.125x9.5in") return DMPAPER_ENV_10;
    if (keyword == "iso_c5_162x229mm") return DMPAPER_ENV_C5;
    if (keyword == "iso_dl_110x220mm") return DMPAPER_ENV_DL;
    return 0;
}

std::vector<std::byte> validated_devmode(
    HANDLE printer,
    const std::wstring& queue,
    const PrintOptions& options) {
    const LONG size = DocumentPropertiesW(
        nullptr,
        printer,
        const_cast<LPWSTR>(queue.c_str()),
        nullptr,
        nullptr,
        0);
    if (size <= 0) {
        throw std::runtime_error("DocumentPropertiesW size query failed");
    }
    std::vector<std::byte> input(static_cast<std::size_t>(size));
    auto* mode = reinterpret_cast<DEVMODEW*>(input.data());
    if (DocumentPropertiesW(
            nullptr,
            printer,
            const_cast<LPWSTR>(queue.c_str()),
            mode,
            nullptr,
            DM_OUT_BUFFER) != IDOK) {
        throw std::runtime_error("DocumentPropertiesW default DEVMODE failed");
    }

    if (options.media_keyword.has_value()) {
        const WORD paper = paper_id_from_keyword(*options.media_keyword);
        if (paper != 0 && (mode->dmFields & DM_PAPERSIZE) != 0) {
            mode->dmPaperSize = paper;
            mode->dmFields |= DM_PAPERSIZE;
        }
    }
    if ((mode->dmFields & DM_ORIENTATION) != 0) {
        mode->dmOrientation =
            options.orientation == PrintOrientation::landscape
            ? DMORIENT_LANDSCAPE
            : DMORIENT_PORTRAIT;
    }
    if ((mode->dmFields & DM_COPIES) != 0) {
        mode->dmCopies = static_cast<short>(options.copies);
    }
    if ((mode->dmFields & DM_COLOR) != 0) {
        mode->dmColor = options.color_mode == PrintColorMode::color
            ? DMCOLOR_COLOR
            : DMCOLOR_MONOCHROME;
    }
    if ((mode->dmFields & DM_DUPLEX) != 0) {
        switch (options.sides) {
            case PrintSides::one_sided:
                mode->dmDuplex = DMDUP_SIMPLEX;
                break;
            case PrintSides::two_sided_long_edge:
                mode->dmDuplex = DMDUP_VERTICAL;
                break;
            case PrintSides::two_sided_short_edge:
                mode->dmDuplex = DMDUP_HORIZONTAL;
                break;
        }
    }
    if (options.x_dpi.has_value() && options.y_dpi.has_value() &&
        (mode->dmFields & DM_PRINTQUALITY) != 0) {
        mode->dmPrintQuality =
            static_cast<short>(std::min(*options.x_dpi, 32767));
        mode->dmFields |= DM_PRINTQUALITY;
        if ((mode->dmFields & DM_YRESOLUTION) != 0) {
            mode->dmYResolution =
                static_cast<short>(std::min(*options.y_dpi, 32767));
            mode->dmFields |= DM_YRESOLUTION;
        }
    }

    std::vector<std::byte> output(static_cast<std::size_t>(size));
    if (DocumentPropertiesW(
            nullptr,
            printer,
            const_cast<LPWSTR>(queue.c_str()),
            reinterpret_cast<DEVMODEW*>(output.data()),
            mode,
            DM_IN_BUFFER | DM_OUT_BUFFER) != IDOK) {
        throw std::runtime_error("DocumentPropertiesW rejected print options");
    }
    return output;
}

void cancel_windows_job(const JobRecord& job) noexcept {
    if (job.windows_job_id == 0 || job.queue_name.empty()) {
        return;
    }
    try {
        PrinterHandle printer(job.queue_name);
        SetJobW(
            printer.get(), job.windows_job_id, 0, nullptr, JOB_CONTROL_CANCEL);
    } catch (...) {
    }
}

std::int32_t print_document(
    JobRecord& job,
    std::atomic<bool>& canceled,
    JobStore& store) {
    PrinterHandle printer(job.queue_name);
    const PrinterProperties properties =
        printer_properties(printer.get());
    const std::wstring output_path =
        render_internal::automatic_pdf_output_path(
            job.spool_path,
            job.job_id,
            job.created_unix_seconds,
            properties.port_name,
            properties.driver_name);
    std::vector<std::byte> mode_bytes =
        validated_devmode(printer.get(), job.queue_name, job.options);
    auto* mode = reinterpret_cast<DEVMODEW*>(mode_bytes.data());
    HDC dc = CreateDCW(
        L"WINSPOOL", job.queue_name.c_str(), nullptr, mode);
    if (dc == nullptr) {
        throw std::system_error(
            static_cast<int>(GetLastError()),
            std::system_category(),
            "CreateDCW(WINSPOOL)");
    }

    DOCINFOW document{};
    document.cbSize = sizeof(document);
    document.lpszDocName = job.document_name.empty()
        ? L"AirSpool Job"
        : L"AirSpool Job";
    document.lpszOutput =
        output_path.empty() ? nullptr : output_path.c_str();
    bool document_started = false;
    std::int32_t pages = 0;
    try {
        const int windows_job_id = StartDocW(dc, &document);
        if (windows_job_id <= 0) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "StartDocW");
        }
        document_started = true;
        job.windows_job_id = static_cast<std::uint32_t>(windows_job_id);
        store.update(job);

        const int printable_width = GetDeviceCaps(dc, HORZRES);
        const int printable_height = GetDeviceCaps(dc, VERTRES);
        if (printable_width <= 0 || printable_height <= 0) {
            throw std::runtime_error("printer has invalid printable dimensions");
        }

        const auto sink = [&](const render_internal::RenderedPage& page) {
            if (canceled) {
                throw Canceled{};
            }
            if (StartPage(dc) <= 0) {
                throw std::system_error(
                    static_cast<int>(GetLastError()),
                    std::system_category(),
                    "StartPage");
            }
            bool page_started = true;
            try {
                const double scale = std::min(
                    static_cast<double>(printable_width) / page.width,
                    static_cast<double>(printable_height) / page.height);
                const int destination_width = std::max(
                    1, static_cast<int>(page.width * scale));
                const int destination_height = std::max(
                    1, static_cast<int>(page.height * scale));
                const int destination_x =
                    (printable_width - destination_width) / 2;
                const int destination_y =
                    (printable_height - destination_height) / 2;
                BITMAPINFO info{};
                info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                info.bmiHeader.biWidth = page.width;
                info.bmiHeader.biHeight = -page.height;
                info.bmiHeader.biPlanes = 1;
                info.bmiHeader.biBitCount = 32;
                info.bmiHeader.biCompression = BI_RGB;
                const int lines = StretchDIBits(
                    dc,
                    destination_x,
                    destination_y,
                    destination_width,
                    destination_height,
                    0,
                    0,
                    page.width,
                    page.height,
                    page.bgra.data(),
                    &info,
                    DIB_RGB_COLORS,
                    SRCCOPY);
                if (lines == GDI_ERROR || lines == 0) {
                    throw std::runtime_error("StretchDIBits failed");
                }
                if (EndPage(dc) <= 0) {
                    throw std::system_error(
                        static_cast<int>(GetLastError()),
                        std::system_category(),
                        "EndPage");
                }
                page_started = false;
                ++pages;
                job.impressions_completed = pages;
                store.update(job);
            } catch (...) {
                if (page_started) {
                    EndPage(dc);
                }
                throw;
            }
        };

        if (job.document_format == "image/jpeg" ||
            job.document_format == "image/png") {
            render_internal::render_wic_image(job.spool_path, sink);
        } else if (job.document_format == "image/urf") {
            render_internal::render_urf(job.spool_path, sink);
        } else if (job.document_format == "application/pdf") {
            render_internal::render_pdf(
                job.spool_path,
                job.options.x_dpi.value_or(300),
                sink);
        } else {
            throw std::runtime_error("unsupported renderer document format");
        }
        if (canceled) {
            throw Canceled{};
        }
        if (pages == 0) {
            throw std::runtime_error("document renderer produced no pages");
        }
        if (EndDoc(dc) <= 0) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "EndDoc");
        }
        document_started = false;
        if (!output_path.empty()) {
            log(
                LogLevel::info,
                L"print",
                L"Saved PDF output to " + output_path);
        }
        DeleteDC(dc);
        return pages;
    } catch (...) {
        if (document_started) {
            AbortDoc(dc);
        }
        DeleteDC(dc);
        if (!output_path.empty()) {
            DeleteFileW(output_path.c_str());
        }
        throw;
    }
}

}  // namespace

namespace render_internal {

std::wstring automatic_pdf_output_path(
    const std::wstring& spool_path,
    std::uint32_t job_id,
    std::uint64_t created_unix_seconds,
    const std::wstring& port_name,
    const std::wstring& driver_name) {
    if (CompareStringOrdinal(
            port_name.c_str(),
            static_cast<int>(port_name.size()),
            L"PORTPROMPT:",
            -1,
            TRUE) != CSTR_EQUAL) {
        return {};
    }
    const std::wstring pdf = L"pdf";
    const auto driver_contains_pdf = std::search(
        driver_name.begin(),
        driver_name.end(),
        pdf.begin(),
        pdf.end(),
        [](wchar_t left, wchar_t right) {
            return std::towlower(left) == std::towlower(right);
        });
    if (driver_contains_pdf == driver_name.end()) {
        return {};
    }

    const std::size_t file_separator = spool_path.find_last_of(L"\\/");
    if (file_separator == std::wstring::npos) {
        throw std::runtime_error("spool path has no parent directory");
    }
    const std::wstring spool_directory =
        spool_path.substr(0, file_separator);
    const std::size_t root_separator =
        spool_directory.find_last_of(L"\\/");
    if (root_separator == std::wstring::npos) {
        throw std::runtime_error("spool path has no data root");
    }
    const std::wstring output_directory =
        spool_directory.substr(0, root_separator) + L"\\output";
    const DWORD attributes =
        GetFileAttributesW(output_directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        if (CreateDirectoryW(output_directory.c_str(), nullptr) == FALSE &&
            GetLastError() != ERROR_ALREADY_EXISTS) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "CreateDirectoryW(output)");
        }
    } else if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        throw std::runtime_error("AirSpool output path is not a directory");
    }

    const std::wstring base =
        output_directory + L"\\AirSpool-" +
        std::to_wstring(job_id) + L"-" +
        std::to_wstring(created_unix_seconds);
    for (std::uint32_t suffix = 0; suffix < 10000; ++suffix) {
        const std::wstring candidate =
            base +
            (suffix == 0
                ? std::wstring{}
                : L"-" + std::to_wstring(suffix)) +
            L".pdf";
        if (GetFileAttributesW(candidate.c_str()) ==
            INVALID_FILE_ATTRIBUTES) {
            return candidate;
        }
    }
    throw std::runtime_error("unable to allocate PDF output filename");
}

}  // namespace render_internal

class JobExecutor::Impl final {
public:
    explicit Impl(JobStore& jobs) : jobs_(jobs) {}

    ~Impl() { stop(); }

    void start() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!workers_.empty()) {
            return;
        }
        stopping_ = false;
        for (int index = 0; index < 2; ++index) {
            workers_.emplace_back([this]() { worker_loop(); });
        }
    }

    void enqueue(std::uint32_t job_id) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            throw std::runtime_error("job executor is stopping");
        }
        queue_.push_back(job_id);
        condition_.notify_one();
    }

    void cancel(std::uint32_t job_id) {
        std::shared_ptr<std::atomic<bool>> signal;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto active = active_.find(job_id);
            if (active != active_.end()) {
                signal = active->second;
            } else {
                const auto queued = std::find(queue_.begin(), queue_.end(), job_id);
                if (queued != queue_.end()) {
                    queue_.erase(queued);
                }
            }
        }
        if (signal) {
            *signal = true;
        }
        const auto job = jobs_.get(job_id);
        if (job.has_value()) {
            cancel_windows_job(*job);
            if (!signal && job->state == JobState::pending) {
                JobRecord canceled = *job;
                canceled.state = JobState::canceled;
                canceled.state_reasons = {"job-canceled-by-user"};
                DeleteFileW(canceled.spool_path.c_str());
                jobs_.update(canceled);
            }
        }
    }

    void stop() noexcept {
        std::vector<std::uint32_t> queued;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (workers_.empty()) {
                return;
            }
            stopping_ = true;
            queued.assign(queue_.begin(), queue_.end());
            queue_.clear();
            for (auto& item : active_) {
                *item.second = true;
            }
            condition_.notify_all();
        }
        for (const std::uint32_t id : queued) {
            try {
                const auto job = jobs_.get(id);
                if (job.has_value()) {
                    JobRecord canceled = *job;
                    canceled.state = JobState::canceled;
                    canceled.state_reasons = {"service-off-line"};
                    DeleteFileW(canceled.spool_path.c_str());
                    jobs_.update(canceled);
                }
            } catch (...) {
            }
        }
        for (std::thread& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        workers_.clear();
        render_internal::shutdown_pdfium();
    }

private:
    std::shared_ptr<std::mutex> queue_mutex(const std::wstring& queue) {
        std::lock_guard<std::mutex> lock(queue_mutexes_mutex_);
        auto& pointer = queue_mutexes_[queue];
        if (!pointer) {
            pointer = std::make_shared<std::mutex>();
        }
        return pointer;
    }

    void worker_loop() noexcept {
        for (;;) {
            std::uint32_t id = 0;
            auto cancel_signal = std::make_shared<std::atomic<bool>>(false);
            {
                std::unique_lock<std::mutex> lock(mutex_);
                condition_.wait(lock, [this]() {
                    return stopping_ || !queue_.empty();
                });
                if (stopping_ && queue_.empty()) {
                    return;
                }
                id = queue_.front();
                queue_.pop_front();
                active_[id] = cancel_signal;
            }
            execute(id, *cancel_signal);
            std::lock_guard<std::mutex> lock(mutex_);
            active_.erase(id);
        }
    }

    void execute(std::uint32_t id, std::atomic<bool>& canceled) noexcept {
        try {
            auto current = jobs_.get(id);
            if (!current.has_value()) {
                return;
            }
            JobRecord job = *current;
            const std::shared_ptr<std::mutex> serial = queue_mutex(job.queue_name);
            std::lock_guard<std::mutex> queue_lock(*serial);
            if (canceled) {
                throw Canceled{};
            }
            log(
                LogLevel::info,
                L"print",
                L"Starting job " + std::to_wstring(id) +
                    L" on queue '" + job.queue_name + L"'.");
            job.state = JobState::processing;
            job.state_reasons = {"job-printing"};
            jobs_.update(job);
            const std::int32_t pages =
                print_document(job, canceled, jobs_);
            if (canceled) {
                throw Canceled{};
            }
            job.state = JobState::completed;
            job.state_reasons = {"job-completed-successfully"};
            jobs_.update(job);
            DeleteFileW(job.spool_path.c_str());
            log(
                LogLevel::info,
                L"print",
                L"Completed job " + std::to_wstring(id) +
                    L", Windows job " +
                    std::to_wstring(job.windows_job_id) +
                    L", pages=" + std::to_wstring(pages) + L'.');
        } catch (const Canceled&) {
            log(
                LogLevel::warning,
                L"print",
                L"Canceled job " + std::to_wstring(id) + L'.');
            try {
                const auto current = jobs_.get(id);
                if (current.has_value()) {
                    JobRecord job = *current;
                    job.state = JobState::canceled;
                    job.state_reasons = {"job-canceled-by-user"};
                    jobs_.update(job);
                    DeleteFileW(job.spool_path.c_str());
                }
            } catch (...) {
            }
        } catch (const std::exception& error) {
            try {
                const auto current = jobs_.get(id);
                if (current.has_value()) {
                    JobRecord job = *current;
                    job.state = JobState::aborted;
                    job.state_reasons = {"document-unprintable-error"};
                    jobs_.update(job);
                    DeleteFileW(job.spool_path.c_str());
                }
            } catch (...) {
            }
            log(
                LogLevel::error,
                L"print",
                L"Job " + std::to_wstring(id) +
                    L" failed: " + error_to_wide(error.what()));
        }
    }

    JobStore& jobs_;
    std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<std::uint32_t> queue_;
    std::map<std::uint32_t, std::shared_ptr<std::atomic<bool>>> active_;
    std::vector<std::thread> workers_;
    bool stopping_{false};
    std::mutex queue_mutexes_mutex_;
    std::map<std::wstring, std::shared_ptr<std::mutex>> queue_mutexes_;
};

JobExecutor::JobExecutor(JobStore& jobs)
    : impl_(std::make_unique<Impl>(jobs)) {}
JobExecutor::~JobExecutor() = default;
void JobExecutor::start() { impl_->start(); }
void JobExecutor::enqueue(std::uint32_t job_id) { impl_->enqueue(job_id); }
void JobExecutor::cancel(std::uint32_t job_id) { impl_->cancel(job_id); }
void JobExecutor::stop() noexcept { impl_->stop(); }

}  // namespace airspool
