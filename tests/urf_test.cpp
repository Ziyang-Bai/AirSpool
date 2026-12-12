#include "../src/render/render_internal.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void write_fixture(
    const std::wstring& path,
    const std::uint8_t* bytes,
    std::size_t size) {
    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("create failed");
    DWORD written = 0;
    const BOOL result = WriteFile(
        file, bytes, static_cast<DWORD>(size), &written, nullptr);
    CloseHandle(file);
    if (result == FALSE || written != size) throw std::runtime_error("write failed");
}

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

}  // namespace

int main() {
    std::array<std::uint8_t, 51> urf{};
    constexpr std::uint8_t magic[] = {'U', 'N', 'I', 'R', 'A', 'S', 'T', 0};
    std::copy(std::begin(magic), std::end(magic), urf.begin());
    urf[11] = 1;
    urf[12] = 24;
    urf[13] = 1;
    urf[14] = 1;
    urf[15] = 3;
    urf[27] = 1;
    urf[31] = 1;
    urf[34] = 1;
    urf[35] = 0x2C;
    urf[44] = 0;
    urf[45] = 0;
    urf[46] = 0xFF;
    urf[47] = 0;
    urf[48] = 0;

    wchar_t temporary[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temporary);
    const std::wstring path = std::wstring(temporary) + L"AirSpoolUrfTest.urf";
    try {
        write_fixture(path, urf.data(), 49);
        int pages = 0;
        airspool::render_internal::render_urf(
            path,
            [&pages](const airspool::render_internal::RenderedPage& page) {
                ++pages;
                if (page.width != 1 || page.height != 1 || page.stride != 4 ||
                    page.bgra.size() != 4 || page.bgra[0] != 0 ||
                    page.bgra[1] != 0 || page.bgra[2] != 0xFF ||
                    page.bgra[3] != 0xFF) {
                    throw std::runtime_error("URF pixel mismatch");
                }
            });
        if (pages != 1) return fail("URF page count mismatch");

        write_fixture(path, urf.data(), 48);
        bool rejected = false;
        try {
            airspool::render_internal::render_urf(
                path,
                [](const airspool::render_internal::RenderedPage&) {});
        } catch (const std::exception&) {
            rejected = true;
        }
        if (!rejected) return fail("truncated URF was accepted");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        DeleteFileW(path.c_str());
        return EXIT_FAILURE;
    }
    DeleteFileW(path.c_str());
    std::cout << "URF decoder contract passed.\n";
    return EXIT_SUCCESS;
}
