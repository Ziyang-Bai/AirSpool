#include "render_internal.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <Wincodec.h>

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <system_error>

namespace airspool::render_internal {
namespace {

[[noreturn]] void throw_hresult(const char* operation, HRESULT result) {
    throw std::system_error(
        static_cast<int>(result), std::system_category(), operation);
}

template <typename Interface>
class ComPtr final {
public:
    ~ComPtr() {
        if (pointer_ != nullptr) {
            pointer_->Release();
        }
    }
    Interface** put() noexcept { return &pointer_; }
    Interface* get() const noexcept { return pointer_; }
    Interface* operator->() const noexcept { return pointer_; }

private:
    Interface* pointer_{nullptr};
};

}  // namespace

void render_wic_image(const std::wstring& path, const PageSink& sink) {
    const HRESULT initialized =
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitialize = initialized == S_OK || initialized == S_FALSE;
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) {
        throw_hresult("CoInitializeEx(WIC)", initialized);
    }

    try {
        ComPtr<IWICImagingFactory> factory;
        HRESULT result = CoCreateInstance(
            CLSID_WICImagingFactory,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(factory.put()));
        if (FAILED(result)) {
            throw_hresult("CoCreateInstance(WIC)", result);
        }
        ComPtr<IWICBitmapDecoder> decoder;
        result = factory->CreateDecoderFromFilename(
            path.c_str(),
            nullptr,
            GENERIC_READ,
            WICDecodeMetadataCacheOnLoad,
            decoder.put());
        if (FAILED(result)) {
            throw_hresult("CreateDecoderFromFilename", result);
        }
        ComPtr<IWICBitmapFrameDecode> frame;
        result = decoder->GetFrame(0, frame.put());
        if (FAILED(result)) {
            throw_hresult("IWICBitmapDecoder::GetFrame", result);
        }
        ComPtr<IWICFormatConverter> converter;
        result = factory->CreateFormatConverter(converter.put());
        if (FAILED(result)) {
            throw_hresult("CreateFormatConverter", result);
        }
        result = converter->Initialize(
            frame.get(),
            GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeCustom);
        if (FAILED(result)) {
            throw_hresult("IWICFormatConverter::Initialize", result);
        }

        UINT width = 0;
        UINT height = 0;
        result = converter->GetSize(&width, &height);
        if (FAILED(result) || width == 0 || height == 0 ||
            width > static_cast<UINT>(std::numeric_limits<std::int32_t>::max()) ||
            height > static_cast<UINT>(std::numeric_limits<std::int32_t>::max()) ||
            width > std::numeric_limits<UINT>::max() / 4) {
            throw std::runtime_error("invalid WIC image dimensions");
        }
        const UINT stride = width * 4;
        if (height > std::numeric_limits<UINT>::max() / stride) {
            throw std::runtime_error("WIC image allocation overflows");
        }
        const UINT bytes = stride * height;
        RenderedPage page;
        page.width = static_cast<std::int32_t>(width);
        page.height = static_cast<std::int32_t>(height);
        page.stride = static_cast<std::int32_t>(stride);
        page.bgra.resize(bytes);
        result = converter->CopyPixels(
            nullptr, stride, bytes, page.bgra.data());
        if (FAILED(result)) {
            throw_hresult("IWICBitmapSource::CopyPixels", result);
        }
        sink(page);
    } catch (...) {
        if (uninitialize) {
            CoUninitialize();
        }
        throw;
    }
    if (uninitialize) {
        CoUninitialize();
    }
}

}  // namespace airspool::render_internal
