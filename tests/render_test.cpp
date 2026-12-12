#include "../src/render/render_internal.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

}  // namespace

int main() {
    constexpr std::array<std::uint8_t, 68> png = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x04, 0x00, 0x00, 0x00, 0xB5, 0x1C, 0x0C,
        0x02, 0x00, 0x00, 0x00, 0x0B, 0x49, 0x44, 0x41,
        0x54, 0x78, 0xDA, 0x63, 0xFC, 0xFF, 0x1F, 0x00,
        0x02, 0xEB, 0x01, 0xF5, 0x8F, 0x59, 0xD9, 0x2F,
        0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44,
        0xAE, 0x42, 0x60, 0x82};

    wchar_t temporary[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temporary);
    const std::wstring path = std::wstring(temporary) +
        L"AirSpoolRendererTest.png";
    HANDLE file = CreateFileW(
        path.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return fail("failed to create PNG fixture");
    }
    DWORD written = 0;
    const BOOL write_result = WriteFile(
        file,
        png.data(),
        static_cast<DWORD>(png.size()),
        &written,
        nullptr);
    CloseHandle(file);
    if (write_result == FALSE || written != png.size()) {
        DeleteFileW(path.c_str());
        return fail("failed to write PNG fixture");
    }

    int page_count = 0;
    try {
        airspool::render_internal::render_wic_image(
            path,
            [&page_count](
                const airspool::render_internal::RenderedPage& page) {
                ++page_count;
                if (page.width != 1 || page.height != 1 || page.stride != 4 ||
                    page.bgra.size() != 4) {
                    throw std::runtime_error("decoded PNG dimensions are wrong");
                }
            });
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        DeleteFileW(path.c_str());
        return EXIT_FAILURE;
    }
    DeleteFileW(path.c_str());
    if (page_count != 1) {
        return fail("WIC renderer returned the wrong page count");
    }

    const std::wstring output_root =
        std::wstring(temporary) + L"AirSpoolRendererOutputTest";
    const std::wstring spool_directory = output_root + L"\\spool";
    const std::wstring output_directory = output_root + L"\\output";
    CreateDirectoryW(output_root.c_str(), nullptr);
    CreateDirectoryW(spool_directory.c_str(), nullptr);
    const std::wstring automatic =
        airspool::render_internal::automatic_pdf_output_path(
            spool_directory + L"\\42.job",
            42,
            123,
            L"PORTPROMPT:",
            L"Microsoft Print To PDF");
    const std::wstring expected =
        output_directory + L"\\AirSpool-42-123.pdf";
    if (automatic != expected ||
        (GetFileAttributesW(output_directory.c_str()) &
         FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return fail("automatic PDF output path is incorrect");
    }
    HANDLE existing = CreateFileW(
        expected.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (existing == INVALID_HANDLE_VALUE) {
        return fail("failed to create PDF output collision fixture");
    }
    CloseHandle(existing);
    const std::wstring collision =
        airspool::render_internal::automatic_pdf_output_path(
            spool_directory + L"\\42.job",
            42,
            123,
            L"portprompt:",
            L"Microsoft Print To PDF");
    const std::wstring physical_printer =
        airspool::render_internal::automatic_pdf_output_path(
            spool_directory + L"\\43.job",
            43,
            124,
            L"IP_192.0.2.1",
            L"Physical Printer");
    DeleteFileW(expected.c_str());
    RemoveDirectoryW(output_directory.c_str());
    RemoveDirectoryW(spool_directory.c_str());
    RemoveDirectoryW(output_root.c_str());
    if (collision !=
            output_directory + L"\\AirSpool-42-123-1.pdf" ||
        !physical_printer.empty()) {
        return fail("automatic PDF output collision handling is incorrect");
    }

    std::cout << "WIC renderer contract passed.\n";
    return EXIT_SUCCESS;
}
