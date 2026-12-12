#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace airspool::render_internal {

struct RenderedPage {
    std::int32_t width{0};
    std::int32_t height{0};
    std::int32_t stride{0};
    std::vector<std::uint8_t> bgra;
};

using PageSink = std::function<void(const RenderedPage&)>;

void render_wic_image(const std::wstring& path, const PageSink& sink);
void render_pdf(
    const std::wstring& path,
    std::int32_t dpi,
    const PageSink& sink);
void render_urf(const std::wstring& path, const PageSink& sink);
void shutdown_pdfium() noexcept;
std::wstring automatic_pdf_output_path(
    const std::wstring& spool_path,
    std::uint32_t job_id,
    std::uint64_t created_unix_seconds,
    const std::wstring& port_name,
    const std::wstring& driver_name);

}  // namespace airspool::render_internal
