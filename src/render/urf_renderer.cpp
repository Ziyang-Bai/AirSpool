#include "render_internal.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace airspool::render_internal {
namespace {

std::uint32_t big_u32(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) << 24U |
        static_cast<std::uint32_t>(bytes[1]) << 16U |
        static_cast<std::uint32_t>(bytes[2]) << 8U |
        static_cast<std::uint32_t>(bytes[3]);
}

std::vector<std::uint8_t> read_file(const std::wstring& path) {
    HANDLE file = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        throw std::system_error(
            static_cast<int>(GetLastError()),
            std::system_category(),
            "CreateFileW(URF)");
    }
    LARGE_INTEGER size{};
    if (GetFileSizeEx(file, &size) == FALSE || size.QuadPart < 0 ||
        size.QuadPart > 512LL * 1024LL * 1024LL) {
        CloseHandle(file);
        throw std::runtime_error("URF file size is invalid");
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        DWORD amount = 0;
        if (ReadFile(
                file,
                bytes.data() + offset,
                static_cast<DWORD>(bytes.size() - offset),
                &amount,
                nullptr) == FALSE ||
            amount == 0) {
            CloseHandle(file);
            throw std::runtime_error("URF file is truncated");
        }
        offset += amount;
    }
    CloseHandle(file);
    return bytes;
}

class Reader {
public:
    explicit Reader(const std::vector<std::uint8_t>& bytes) : bytes_(bytes) {}
    std::size_t remaining() const { return bytes_.size() - position_; }
    const std::uint8_t* take(std::size_t size) {
        if (size > remaining()) throw std::runtime_error("URF stream is truncated");
        const std::uint8_t* result = bytes_.data() + position_;
        position_ += size;
        return result;
    }
    std::uint8_t byte() { return *take(1); }

private:
    const std::vector<std::uint8_t>& bytes_;
    std::size_t position_{0};
};

}  // namespace

void render_urf(const std::wstring& path, const PageSink& sink) {
    const std::vector<std::uint8_t> file = read_file(path);
    Reader reader(file);
    constexpr std::array<std::uint8_t, 8> magic = {
        'U', 'N', 'I', 'R', 'A', 'S', 'T', 0};
    const std::uint8_t* actual_magic = reader.take(magic.size());
    if (!std::equal(magic.begin(), magic.end(), actual_magic)) {
        throw std::runtime_error("URF magic is invalid");
    }
    const std::uint32_t page_count = big_u32(reader.take(4));
    if (page_count == 0 || page_count > 10000) {
        throw std::runtime_error("URF page count is invalid");
    }

    for (std::uint32_t page_index = 0; page_index < page_count; ++page_index) {
        const std::uint8_t* header = reader.take(32);
        const std::uint32_t width = big_u32(header + 12);
        const std::uint32_t height = big_u32(header + 16);
        const std::uint32_t resolution = big_u32(header + 20);
        if (header[0] != 24 || header[1] != 1 || resolution != 300 ||
            width == 0 || height == 0 || width > 20000 || height > 20000 ||
            width > std::numeric_limits<std::uint32_t>::max() / 4 ||
            static_cast<std::uint64_t>(width) * height * 4ULL >
                512ULL * 1024ULL * 1024ULL) {
            throw std::runtime_error(
                "URF page is outside W8/SRGB24/RS300 capabilities");
        }
        const std::size_t rgb_stride = static_cast<std::size_t>(width) * 3;
        std::vector<std::uint8_t> rgb(rgb_stride);
        RenderedPage page;
        page.width = static_cast<std::int32_t>(width);
        page.height = static_cast<std::int32_t>(height);
        page.stride = static_cast<std::int32_t>(width * 4);
        page.bgra.resize(
            static_cast<std::size_t>(page.stride) * height);

        std::uint32_t output_row = 0;
        while (output_row < height) {
            const std::uint32_t row_repetitions =
                static_cast<std::uint32_t>(reader.byte()) + 1U;
            std::size_t position = 0;
            while (position < rgb.size()) {
                const std::uint8_t control = reader.byte();
                if (control == 128) {
                    std::fill(
                        rgb.begin() + position,
                        rgb.end(),
                        static_cast<std::uint8_t>(0xFF));
                    position = rgb.size();
                } else if ((control & 0x80U) != 0) {
                    const std::size_t pixels = 257U - control;
                    const std::size_t bytes = pixels * 3U;
                    if (bytes > rgb.size() - position) {
                        throw std::runtime_error("URF literal run exceeds row");
                    }
                    const std::uint8_t* literal = reader.take(bytes);
                    std::copy(literal, literal + bytes, rgb.begin() + position);
                    position += bytes;
                } else {
                    const std::size_t pixels =
                        static_cast<std::size_t>(control) + 1U;
                    const std::size_t bytes = pixels * 3U;
                    if (bytes > rgb.size() - position) {
                        throw std::runtime_error("URF repeated run exceeds row");
                    }
                    const std::uint8_t* pixel = reader.take(3);
                    for (std::size_t count = 0; count < pixels; ++count) {
                        rgb[position++] = pixel[0];
                        rgb[position++] = pixel[1];
                        rgb[position++] = pixel[2];
                    }
                }
            }
            if (row_repetitions > height - output_row) {
                throw std::runtime_error("URF row repeat exceeds page");
            }
            for (std::uint32_t repeat = 0; repeat < row_repetitions; ++repeat) {
                std::uint8_t* destination = page.bgra.data() +
                    static_cast<std::size_t>(output_row++) * page.stride;
                for (std::uint32_t x = 0; x < width; ++x) {
                    destination[x * 4] = rgb[x * 3 + 2];
                    destination[x * 4 + 1] = rgb[x * 3 + 1];
                    destination[x * 4 + 2] = rgb[x * 3];
                    destination[x * 4 + 3] = 0xFF;
                }
            }
        }
        sink(page);
    }
    if (reader.remaining() != 0) {
        throw std::runtime_error("URF stream has trailing bytes");
    }
}

}  // namespace airspool::render_internal
