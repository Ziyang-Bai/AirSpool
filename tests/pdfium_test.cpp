#include "../src/render/render_internal.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::string minimal_pdf() {
    std::string pdf = "%PDF-1.4\n";
    std::vector<std::size_t> offsets{0};
    const auto object = [&pdf, &offsets](int number, const std::string& body) {
        offsets.push_back(pdf.size());
        pdf += std::to_string(number) + " 0 obj\n" + body + "\nendobj\n";
    };
    object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    object(
        3,
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] "
        "/Resources << >> /Contents 4 0 R >>");
    object(4, "<< /Length 0 >>\nstream\n\nendstream");
    const std::size_t xref = pdf.size();
    pdf += "xref\n0 5\n0000000000 65535 f \n";
    for (std::size_t index = 1; index < offsets.size(); ++index) {
        std::ostringstream line;
        line << std::setw(10) << std::setfill('0') << offsets[index]
             << " 00000 n \n";
        pdf += line.str();
    }
    pdf += "trailer\n<< /Size 5 /Root 1 0 R >>\nstartxref\n" +
        std::to_string(xref) + "\n%%EOF\n";
    return pdf;
}

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

}  // namespace

int main() {
    wchar_t temporary[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temporary);
    const std::wstring path = std::wstring(temporary) +
        L"AirSpoolPdfiumTest.pdf";
    const std::string pdf = minimal_pdf();
    HANDLE file = CreateFileW(
        path.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return fail("failed to create PDF fixture");
    }
    DWORD written = 0;
    const BOOL result = WriteFile(
        file,
        pdf.data(),
        static_cast<DWORD>(pdf.size()),
        &written,
        nullptr);
    CloseHandle(file);
    if (result == FALSE || written != pdf.size()) {
        DeleteFileW(path.c_str());
        return fail("failed to write PDF fixture");
    }

    int pages = 0;
    try {
        airspool::render_internal::render_pdf(
            path,
            72,
            [&pages](const airspool::render_internal::RenderedPage& page) {
                ++pages;
                if (page.width != 72 || page.height != 72 ||
                    page.stride < 72 * 4 || page.bgra.empty()) {
                    throw std::runtime_error("PDF page bitmap is invalid");
                }
            });
        airspool::render_internal::shutdown_pdfium();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        DeleteFileW(path.c_str());
        return EXIT_FAILURE;
    }
    DeleteFileW(path.c_str());
    if (pages != 1) {
        return fail("PDFium returned the wrong page count");
    }
    std::cout << "PDFium renderer contract passed.\n";
    return EXIT_SUCCESS;
}
