#include "render_internal.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <system_error>

namespace airspool::render_internal {
namespace {

using FPDF_DOCUMENT = struct FpdfDocumentOpaque*;
using FPDF_PAGE = struct FpdfPageOpaque*;
using FPDF_BITMAP = struct FpdfBitmapOpaque*;
using FPDF_STRING = const char*;
using FPDF_BYTESTRING = const char*;

struct FPDF_LIBRARY_CONFIG {
    int version;
    const char** user_font_paths;
    void* isolate;
    unsigned int v8_embedder_slot;
    void* platform;
};

using InitFunction = void(__cdecl*)(const FPDF_LIBRARY_CONFIG*);
using DestroyFunction = void(__cdecl*)();
using LoadDocumentFunction =
    FPDF_DOCUMENT(__cdecl*)(FPDF_STRING, FPDF_BYTESTRING);
using CloseDocumentFunction = void(__cdecl*)(FPDF_DOCUMENT);
using GetPageCountFunction = int(__cdecl*)(FPDF_DOCUMENT);
using LoadPageFunction = FPDF_PAGE(__cdecl*)(FPDF_DOCUMENT, int);
using ClosePageFunction = void(__cdecl*)(FPDF_PAGE);
using PageSizeFunction = float(__cdecl*)(FPDF_PAGE);
using BitmapCreateFunction = FPDF_BITMAP(__cdecl*)(int, int, int);
using BitmapDestroyFunction = void(__cdecl*)(FPDF_BITMAP);
using BitmapFillFunction =
    int(__cdecl*)(FPDF_BITMAP, int, int, int, int, unsigned long);
using BitmapBufferFunction = void*(__cdecl*)(FPDF_BITMAP);
using BitmapStrideFunction = int(__cdecl*)(FPDF_BITMAP);
using RenderFunction = void(__cdecl*)(
    FPDF_BITMAP, FPDF_PAGE, int, int, int, int, int, int);
using LastErrorFunction = unsigned long(__cdecl*)();

struct PdfiumState {
    std::mutex mutex;
    HMODULE library{nullptr};
    bool initialized{false};
    InitFunction initialize{nullptr};
    DestroyFunction destroy{nullptr};
    LoadDocumentFunction load_document{nullptr};
    CloseDocumentFunction close_document{nullptr};
    GetPageCountFunction page_count{nullptr};
    LoadPageFunction load_page{nullptr};
    ClosePageFunction close_page{nullptr};
    PageSizeFunction page_width{nullptr};
    PageSizeFunction page_height{nullptr};
    BitmapCreateFunction bitmap_create{nullptr};
    BitmapDestroyFunction bitmap_destroy{nullptr};
    BitmapFillFunction bitmap_fill{nullptr};
    BitmapBufferFunction bitmap_buffer{nullptr};
    BitmapStrideFunction bitmap_stride{nullptr};
    RenderFunction render{nullptr};
    LastErrorFunction last_error{nullptr};
};

PdfiumState& state() {
    static PdfiumState value;
    return value;
}

template <typename Function>
Function load_symbol(HMODULE library, const char* name) {
    FARPROC symbol = GetProcAddress(library, name);
    if (symbol == nullptr) {
        throw std::runtime_error(
            std::string("pdfium.dll is missing ") + name);
    }
    return reinterpret_cast<Function>(symbol);
}

void ensure_initialized(PdfiumState& pdfium) {
    if (pdfium.initialized) {
        return;
    }
    pdfium.library = LoadLibraryW(L"pdfium.dll");
    if (pdfium.library == nullptr) {
        throw std::system_error(
            static_cast<int>(GetLastError()),
            std::system_category(),
            "LoadLibraryW(pdfium.dll)");
    }
    try {
        pdfium.initialize = load_symbol<InitFunction>(
            pdfium.library, "FPDF_InitLibraryWithConfig");
        pdfium.destroy = load_symbol<DestroyFunction>(
            pdfium.library, "FPDF_DestroyLibrary");
        pdfium.load_document = load_symbol<LoadDocumentFunction>(
            pdfium.library, "FPDF_LoadDocument");
        pdfium.close_document = load_symbol<CloseDocumentFunction>(
            pdfium.library, "FPDF_CloseDocument");
        pdfium.page_count = load_symbol<GetPageCountFunction>(
            pdfium.library, "FPDF_GetPageCount");
        pdfium.load_page = load_symbol<LoadPageFunction>(
            pdfium.library, "FPDF_LoadPage");
        pdfium.close_page = load_symbol<ClosePageFunction>(
            pdfium.library, "FPDF_ClosePage");
        pdfium.page_width = load_symbol<PageSizeFunction>(
            pdfium.library, "FPDF_GetPageWidthF");
        pdfium.page_height = load_symbol<PageSizeFunction>(
            pdfium.library, "FPDF_GetPageHeightF");
        pdfium.bitmap_create = load_symbol<BitmapCreateFunction>(
            pdfium.library, "FPDFBitmap_Create");
        pdfium.bitmap_destroy = load_symbol<BitmapDestroyFunction>(
            pdfium.library, "FPDFBitmap_Destroy");
        pdfium.bitmap_fill = load_symbol<BitmapFillFunction>(
            pdfium.library, "FPDFBitmap_FillRect");
        pdfium.bitmap_buffer = load_symbol<BitmapBufferFunction>(
            pdfium.library, "FPDFBitmap_GetBuffer");
        pdfium.bitmap_stride = load_symbol<BitmapStrideFunction>(
            pdfium.library, "FPDFBitmap_GetStride");
        pdfium.render = load_symbol<RenderFunction>(
            pdfium.library, "FPDF_RenderPageBitmap");
        pdfium.last_error = load_symbol<LastErrorFunction>(
            pdfium.library, "FPDF_GetLastError");
        const FPDF_LIBRARY_CONFIG config{2, nullptr, nullptr, 0, nullptr};
        pdfium.initialize(&config);
        pdfium.initialized = true;
    } catch (...) {
        FreeLibrary(pdfium.library);
        pdfium.library = nullptr;
        throw;
    }
}

std::string wide_to_utf8(const std::wstring& value) {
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
        throw std::runtime_error("PDF spool path is not valid Unicode");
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

}  // namespace

void render_pdf(
    const std::wstring& path,
    std::int32_t dpi,
    const PageSink& sink) {
    PdfiumState& pdfium = state();
    std::lock_guard<std::mutex> lock(pdfium.mutex);
    ensure_initialized(pdfium);
    const std::string utf8_path = wide_to_utf8(path);
    FPDF_DOCUMENT document =
        pdfium.load_document(utf8_path.c_str(), nullptr);
    if (document == nullptr) {
        throw std::runtime_error(
            "PDFium failed to load document, error " +
            std::to_string(pdfium.last_error()));
    }
    try {
        const int pages = pdfium.page_count(document);
        if (pages <= 0 || pages > 10000) {
            throw std::runtime_error("PDF has an invalid page count");
        }
        const int bounded_dpi = std::max(1, std::min(dpi, 600));
        for (int page_index = 0; page_index < pages; ++page_index) {
            FPDF_PAGE page = pdfium.load_page(document, page_index);
            if (page == nullptr) {
                throw std::runtime_error("PDFium failed to load a page");
            }
            try {
                const double width_points = pdfium.page_width(page);
                const double height_points = pdfium.page_height(page);
                const double width_pixels =
                    std::ceil(width_points * bounded_dpi / 72.0);
                const double height_pixels =
                    std::ceil(height_points * bounded_dpi / 72.0);
                if (width_pixels <= 0 || height_pixels <= 0 ||
                    width_pixels > 20000 || height_pixels > 20000) {
                    throw std::runtime_error("PDF page dimensions are out of range");
                }
                const int width = static_cast<int>(width_pixels);
                const int height = static_cast<int>(height_pixels);
                FPDF_BITMAP bitmap = pdfium.bitmap_create(width, height, 0);
                if (bitmap == nullptr) {
                    throw std::runtime_error("PDFium bitmap allocation failed");
                }
                try {
                    pdfium.bitmap_fill(
                        bitmap, 0, 0, width, height, 0xFFFFFFFFUL);
                    constexpr int flags = 0x01 | 0x800;
                    pdfium.render(
                        bitmap, page, 0, 0, width, height, 0, flags);
                    const int stride = pdfium.bitmap_stride(bitmap);
                    void* buffer = pdfium.bitmap_buffer(bitmap);
                    if (stride < width * 4 || buffer == nullptr ||
                        static_cast<std::uint64_t>(stride) * height >
                            512ULL * 1024ULL * 1024ULL) {
                        throw std::runtime_error("PDFium returned an invalid bitmap");
                    }
                    RenderedPage rendered;
                    rendered.width = width;
                    rendered.height = height;
                    rendered.stride = stride;
                    const auto* bytes = static_cast<const std::uint8_t*>(buffer);
                    rendered.bgra.assign(
                        bytes,
                        bytes + static_cast<std::size_t>(stride) * height);
                    sink(rendered);
                } catch (...) {
                    pdfium.bitmap_destroy(bitmap);
                    throw;
                }
                pdfium.bitmap_destroy(bitmap);
            } catch (...) {
                pdfium.close_page(page);
                throw;
            }
            pdfium.close_page(page);
        }
    } catch (...) {
        pdfium.close_document(document);
        throw;
    }
    pdfium.close_document(document);
}

void shutdown_pdfium() noexcept {
    PdfiumState& pdfium = state();
    std::lock_guard<std::mutex> lock(pdfium.mutex);
    if (pdfium.initialized) {
        pdfium.destroy();
        pdfium.initialized = false;
    }
    if (pdfium.library != nullptr) {
        FreeLibrary(pdfium.library);
        pdfium.library = nullptr;
    }
}

}  // namespace airspool::render_internal
