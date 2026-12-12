#include <airspool/printer.hpp>
#include <airspool/logger.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <BiDiSpl.h>
#include <OleAuto.h>
#include <Winspool.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <cwchar>
#include <cwctype>
#include <map>
#include <iterator>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace airspool {
namespace {

[[noreturn]] void throw_windows_error(const char* api_name, DWORD error) {
    throw std::system_error(
        static_cast<int>(error), std::system_category(), api_name);
}

std::optional<std::wstring> get_default_printer_name() {
    DWORD character_count = 0;
    if (GetDefaultPrinterW(nullptr, &character_count) != FALSE) {
        return std::wstring{};
    }

    DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND) {
        return std::nullopt;
    }
    if (error != ERROR_INSUFFICIENT_BUFFER || character_count == 0) {
        throw_windows_error("GetDefaultPrinterW", error);
    }

    for (;;) {
        std::wstring buffer(character_count, L'\0');
        DWORD copied_character_count = character_count;
        if (GetDefaultPrinterW(buffer.data(), &copied_character_count) != FALSE) {
            buffer.resize(copied_character_count > 0
                              ? copied_character_count - 1
                              : 0);
            return buffer;
        }
        error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND) {
            return std::nullopt;
        }
        if (error != ERROR_INSUFFICIENT_BUFFER ||
            copied_character_count <= character_count) {
            throw_windows_error("GetDefaultPrinterW", error);
        }
        character_count = copied_character_count;
    }
}

std::wstring copy_nullable_string(const wchar_t* value) {
    return value == nullptr ? std::wstring{} : std::wstring{value};
}

std::vector<PrinterInfo> enumerate_native_printers() {
    constexpr DWORD flags = PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS;
    constexpr DWORD level = 2;

    DWORD bytes_needed = 0;
    DWORD printer_count = 0;
    const BOOL size_query_result = EnumPrintersW(
        flags, nullptr, level, nullptr, 0, &bytes_needed, &printer_count);
    if (size_query_result != FALSE && bytes_needed == 0) {
        return {};
    }
    if (size_query_result == FALSE) {
        const DWORD error = GetLastError();
        if (error != ERROR_INSUFFICIENT_BUFFER || bytes_needed == 0) {
            throw_windows_error("EnumPrintersW", error);
        }
    }

    const std::optional<std::wstring> default_printer =
        get_default_printer_name();
    for (;;) {
        std::vector<std::byte> buffer(bytes_needed);
        DWORD next_bytes_needed = 0;
        printer_count = 0;
        if (EnumPrintersW(
                flags,
                nullptr,
                level,
                reinterpret_cast<LPBYTE>(buffer.data()),
                static_cast<DWORD>(buffer.size()),
                &next_bytes_needed,
                &printer_count) != FALSE) {
            const auto* native_printers =
                reinterpret_cast<const PRINTER_INFO_2W*>(buffer.data());
            std::vector<PrinterInfo> printers;
            printers.reserve(printer_count);
            for (DWORD index = 0; index < printer_count; ++index) {
                const PRINTER_INFO_2W& native = native_printers[index];
                PrinterInfo printer;
                printer.name = copy_nullable_string(native.pPrinterName);
                printer.driver_name = copy_nullable_string(native.pDriverName);
                printer.port_name = copy_nullable_string(native.pPortName);
                printer.is_default = default_printer.has_value() &&
                    printer.name == default_printer.value();
                printers.push_back(std::move(printer));
            }
            return printers;
        }
        const DWORD error = GetLastError();
        if (error != ERROR_INSUFFICIENT_BUFFER ||
            next_bytes_needed <= bytes_needed) {
            throw_windows_error("EnumPrintersW", error);
        }
        bytes_needed = next_bytes_needed;
    }
}

class PrinterHandle final {
public:
    explicit PrinterHandle(const std::wstring& name) {
        if (OpenPrinterW(
                const_cast<LPWSTR>(name.c_str()), &handle_, nullptr) == FALSE) {
            throw_windows_error("OpenPrinterW", GetLastError());
        }
    }
    ~PrinterHandle() {
        if (handle_ != nullptr) {
            ClosePrinter(handle_);
        }
    }
    PrinterHandle(const PrinterHandle&) = delete;
    PrinterHandle& operator=(const PrinterHandle&) = delete;
    HANDLE get() const noexcept { return handle_; }

private:
    HANDLE handle_{nullptr};
};

std::vector<std::byte> get_printer_info_2(HANDLE printer) {
    DWORD bytes_needed = 0;
    GetPrinterW(printer, 2, nullptr, 0, &bytes_needed);
    if (bytes_needed == 0 || GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        throw_windows_error("GetPrinterW(size)", GetLastError());
    }
    std::vector<std::byte> buffer(bytes_needed);
    if (GetPrinterW(
            printer,
            2,
            reinterpret_cast<LPBYTE>(buffer.data()),
            static_cast<DWORD>(buffer.size()),
            &bytes_needed) == FALSE) {
        throw_windows_error("GetPrinterW", GetLastError());
    }
    return buffer;
}

std::string paper_keyword(WORD paper) {
    switch (paper) {
        case DMPAPER_LETTER:
            return "na_letter_8.5x11in";
        case DMPAPER_LEGAL:
            return "na_legal_8.5x14in";
        case DMPAPER_EXECUTIVE:
            return "na_executive_7.25x10.5in";
        case DMPAPER_A3:
            return "iso_a3_297x420mm";
        case DMPAPER_A4:
            return "iso_a4_210x297mm";
        case DMPAPER_A5:
            return "iso_a5_148x210mm";
        case DMPAPER_B4:
            return "jis_b4_257x364mm";
        case DMPAPER_B5:
            return "jis_b5_182x257mm";
        case DMPAPER_ENV_10:
            return "na_number-10_4.125x9.5in";
        case DMPAPER_ENV_C5:
            return "iso_c5_162x229mm";
        case DMPAPER_ENV_DL:
            return "iso_dl_110x220mm";
        default:
            return {};
    }
}

std::pair<std::uint32_t, std::uint32_t> paper_dimensions(
    WORD paper) noexcept {
    switch (paper) {
        case DMPAPER_LETTER:
            return {2159, 2794};
        case DMPAPER_LEGAL:
            return {2159, 3556};
        case DMPAPER_EXECUTIVE:
            return {1842, 2667};
        case DMPAPER_A3:
            return {2970, 4200};
        case DMPAPER_A4:
            return {2100, 2970};
        case DMPAPER_A5:
            return {1480, 2100};
        case DMPAPER_B4:
            return {2570, 3640};
        case DMPAPER_B5:
            return {1820, 2570};
        case DMPAPER_ENV_10:
            return {1048, 2413};
        case DMPAPER_ENV_C5:
            return {1620, 2290};
        case DMPAPER_ENV_DL:
            return {1100, 2200};
        default:
            return {0, 0};
    }
}

std::optional<std::vector<std::byte>> default_devmode(
    HANDLE printer,
    const std::wstring& queue_name) {
    const LONG size = DocumentPropertiesW(
        nullptr,
        printer,
        const_cast<LPWSTR>(queue_name.c_str()),
        nullptr,
        nullptr,
        0);
    if (size <= 0) {
        return std::nullopt;
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    if (DocumentPropertiesW(
            nullptr,
            printer,
            const_cast<LPWSTR>(queue_name.c_str()),
            reinterpret_cast<DEVMODEW*>(bytes.data()),
            nullptr,
            DM_OUT_BUFFER) != IDOK) {
        return std::nullopt;
    }
    return bytes;
}


std::string utf8_from_wide(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    const int required = WideCharToMultiByte(
        CP_UTF8,
        WC_ERR_INVALID_CHARS,
        value.data(),
        static_cast<int>(value.size()),
        nullptr,
        0,
        nullptr,
        nullptr);
    if (required <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(required), '\0');
    if (WideCharToMultiByte(
            CP_UTF8,
            WC_ERR_INVALID_CHARS,
            value.data(),
            static_cast<int>(value.size()),
            result.data(),
            required,
            nullptr,
            nullptr) != required) {
        return {};
    }
    return result;
}

std::wstring xml_value(
    const std::wstring& block,
    const wchar_t* element) {
    const std::wstring opening =
        L"<" + std::wstring(element) + L">";
    const std::wstring closing =
        L"</" + std::wstring(element) + L">";
    const std::size_t start = block.find(opening);
    if (start == std::wstring::npos) {
        return {};
    }
    const std::size_t content = start + opening.size();
    const std::size_t end = block.find(closing, content);
    if (end == std::wstring::npos) {
        return {};
    }
    std::wstring value = block.substr(content, end - content);
    const std::pair<const wchar_t*, const wchar_t*> entities[] = {
        {L"&amp;", L"&"},
        {L"&lt;", L"<"},
        {L"&gt;", L">"},
        {L"&quot;", L"\""},
        {L"&apos;", L"'"}};
    for (const auto& [encoded, decoded] : entities) {
        std::size_t position = 0;
        while ((position = value.find(encoded, position)) !=
               std::wstring::npos) {
            value.replace(position, std::wcslen(encoded), decoded);
            position += std::wcslen(decoded);
        }
    }
    return value;
}

std::string consumable_type_keyword(const std::wstring& value) {
    std::wstring lower;
    lower.reserve(value.size());
    for (const wchar_t character : value) {
        if (!std::iswspace(character) &&
            character != L'-' && character != L'_') {
            lower.push_back(
                static_cast<wchar_t>(std::towlower(character)));
        }
    }
    if (lower == L"toner") return "toner";
    if (lower == L"wastetoner") return "waste-toner";
    if (lower == L"ink") return "ink";
    if (lower == L"inkcartridge") return "ink-cartridge";
    if (lower == L"drum" || lower == L"photoconductor") return "opc";
    if (lower == L"developer") return "developer";
    if (lower == L"fuser") return "fuser";
    if (lower == L"fuseroil") return "fuser-oil";
    if (lower == L"transferunit") return "transfer-unit";
    if (lower == L"wasteink") return "waste-ink";
    if (lower == L"staples") return "staples";
    if (lower == L"maintenancekit") return "other";
    return "other";
}

std::string consumable_color(const std::wstring& value) {
    std::wstring lower;
    lower.reserve(value.size());
    for (const wchar_t character : value) {
        lower.push_back(
            static_cast<wchar_t>(std::towlower(character)));
    }
    if (lower == L"black") return "#000000";
    if (lower == L"cyan") return "#00FFFF";
    if (lower == L"magenta") return "#FF00FF";
    if (lower == L"yellow") return "#FFFF00";
    if (lower == L"white") return "#FFFFFF";
    if (lower == L"red") return "#FF0000";
    if (lower == L"green") return "#00FF00";
    if (lower == L"blue") return "#0000FF";
    if (lower == L"gray" || lower == L"grey") return "#808080";
    const std::string text = utf8_from_wide(value);
    return text.empty() ? "#000000" : text;
}

struct BidiData {
    std::optional<bool> duplex_unit_installed;
    std::vector<PrinterConsumable> consumables;
};

BidiData query_bidi_data(
    const std::wstring& queue_name) {
    struct RawConsumable {
        std::wstring identifier;
        std::wstring type;
        std::wstring color;
        std::wstring model;
        bool installed{true};
        std::int32_t level{-1};
    };

    const HRESULT initialization =
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitialize =
        initialization == S_OK || initialization == S_FALSE;
    if (FAILED(initialization) &&
        initialization != RPC_E_CHANGED_MODE) {
        return {};
    }

    IBidiSpl2* bidi = nullptr;
    HRESULT result = CoCreateInstance(
        __uuidof(BidiSpl),
        nullptr,
        CLSCTX_INPROC_SERVER,
        __uuidof(IBidiSpl2),
        reinterpret_cast<void**>(&bidi));
    if (FAILED(result) || bidi == nullptr) {
        if (uninitialize) CoUninitialize();
        return {};
    }
    result = bidi->BindDevice(
        queue_name.c_str(), BIDI_ACCESS_USER);
    if (FAILED(result)) {
        bidi->Release();
        if (uninitialize) CoUninitialize();
        return {};
    }

    constexpr wchar_t request_text[] =
        LR"(<bidi:Get xmlns:bidi="http://schemas.microsoft.com/windows/2005/03/printing/bidi"><Query schema="\Printer.Configuration.DuplexUnit:Installed"/><Query schema="\Printer.Consumables"/></bidi:Get>)";
    BSTR request = SysAllocString(request_text);
    BSTR response = nullptr;
    if (request != nullptr) {
        result = bidi->SendRecvXMLString(request, &response);
        SysFreeString(request);
    } else {
        result = E_OUTOFMEMORY;
    }
    bidi->UnbindDevice();
    bidi->Release();

    std::wstring xml;
    if (SUCCEEDED(result) && response != nullptr) {
        const UINT length = SysStringLen(response);
        if (length <= 1024U * 1024U) {
            xml.assign(response, response + length);
        }
    }
    if (response != nullptr) {
        SysFreeString(response);
    }
    if (uninitialize) {
        CoUninitialize();
    }
    if (xml.empty()) {
        return {};
    }

    BidiData data;

    constexpr wchar_t prefix[] = L"\\Printer.Consumables.";
    std::map<std::wstring, RawConsumable> raw;
    std::size_t position = 0;
    while ((position = xml.find(L"<Schema ", position)) !=
           std::wstring::npos) {
        const std::size_t tag_end = xml.find(L'>', position);
        const std::size_t block_end =
            xml.find(L"</Schema>", tag_end);
        if (tag_end == std::wstring::npos ||
            block_end == std::wstring::npos) {
            break;
        }
        const std::size_t name_start =
            xml.find(L"name=\"", position);
        if (name_start == std::wstring::npos ||
            name_start > tag_end) {
            position = block_end + 9;
            continue;
        }
        const std::size_t name_content = name_start + 6;
        const std::size_t name_end =
            xml.find(L'"', name_content);
        if (name_end == std::wstring::npos ||
            name_end > tag_end) {
            position = block_end + 9;
            continue;
        }
        const std::wstring schema =
            xml.substr(name_content, name_end - name_content);
        if (schema == L"\\Printer.Configuration.DuplexUnit:Installed") {
            const std::wstring value = xml_value(
                xml.substr(tag_end + 1, block_end - tag_end - 1),
                L"BIDI_BOOL");
            if (value == L"true") {
                data.duplex_unit_installed = true;
            } else if (value == L"false") {
                data.duplex_unit_installed = false;
            }
            position = block_end + 9;
            continue;
        }
        if (schema.rfind(prefix, 0) != 0) {
            position = block_end + 9;
            continue;
        }
        const std::size_t property_separator =
            schema.find(L':', std::size(prefix) - 1);
        if (property_separator == std::wstring::npos) {
            position = block_end + 9;
            continue;
        }
        const std::wstring identifier = schema.substr(
            std::size(prefix) - 1,
            property_separator - (std::size(prefix) - 1));
        const std::wstring property =
            schema.substr(property_separator + 1);
        RawConsumable& consumable = raw[identifier];
        consumable.identifier = identifier;
        const std::wstring block = xml.substr(
            tag_end + 1, block_end - tag_end - 1);
        if (property == L"Type") {
            consumable.type = xml_value(block, L"BIDI_STRING");
        } else if (property == L"Color") {
            consumable.color = xml_value(block, L"BIDI_STRING");
        } else if (property == L"Model") {
            consumable.model = xml_value(block, L"BIDI_STRING");
        } else if (property == L"Installed") {
            consumable.installed =
                xml_value(block, L"BIDI_BOOL") != L"false";
        } else if (property == L"Level") {
            try {
                consumable.level = std::stoi(
                    xml_value(block, L"BIDI_INT"));
            } catch (...) {
                consumable.level = -1;
            }
        }
        position = block_end + 9;
    }

    std::vector<PrinterConsumable> consumables;
    for (const auto& [identifier, raw_consumable] : raw) {
        if (!raw_consumable.installed) {
            continue;
        }
        PrinterConsumable consumable;
        consumable.name = utf8_from_wide(
            raw_consumable.model.empty()
                ? identifier
                : raw_consumable.model);
        consumable.type =
            consumable_type_keyword(raw_consumable.type);
        consumable.color =
            consumable_color(raw_consumable.color);
        consumable.level_percent = std::clamp(
            raw_consumable.level, std::int32_t{-1}, std::int32_t{100});
        consumables.push_back(std::move(consumable));
    }
    data.consumables = std::move(consumables);
    return data;
}
void map_status(DWORD status, PrinterCapabilities& capabilities) {
    constexpr DWORD stopped_flags = PRINTER_STATUS_PAUSED |
        PRINTER_STATUS_ERROR | PRINTER_STATUS_OFFLINE |
        PRINTER_STATUS_PAPER_JAM | PRINTER_STATUS_PAPER_OUT |
        PRINTER_STATUS_DOOR_OPEN | PRINTER_STATUS_USER_INTERVENTION |
        PRINTER_STATUS_NOT_AVAILABLE;
    constexpr DWORD processing_flags = PRINTER_STATUS_PRINTING |
        PRINTER_STATUS_PROCESSING | PRINTER_STATUS_BUSY |
        PRINTER_STATUS_IO_ACTIVE;
    if ((status & stopped_flags) != 0) {
        capabilities.state = PrinterState::stopped;
    } else if ((status & processing_flags) != 0) {
        capabilities.state = PrinterState::processing;
    } else {
        capabilities.state = PrinterState::idle;
    }
    if ((status & PRINTER_STATUS_PAUSED) != 0) {
        capabilities.reasons.push_back(PrinterStatusReason::paused);
    }
    if ((status & PRINTER_STATUS_PAPER_OUT) != 0) {
        capabilities.reasons.push_back(PrinterStatusReason::media_empty);
    }
    if ((status & PRINTER_STATUS_PAPER_JAM) != 0) {
        capabilities.reasons.push_back(PrinterStatusReason::media_jam);
    }
    if ((status & PRINTER_STATUS_DOOR_OPEN) != 0) {
        capabilities.reasons.push_back(PrinterStatusReason::door_open);
    }
    if ((status & PRINTER_STATUS_OFFLINE) != 0) {
        capabilities.reasons.push_back(PrinterStatusReason::offline);
    }
    if ((status & (PRINTER_STATUS_ERROR | PRINTER_STATUS_USER_INTERVENTION |
                   PRINTER_STATUS_NOT_AVAILABLE)) != 0) {
        capabilities.reasons.push_back(PrinterStatusReason::error);
    }
    if (capabilities.reasons.empty()) {
        capabilities.reasons.push_back(PrinterStatusReason::none);
    }
}

class WindowsPrinterBackend final : public IPrinterBackend {
public:
    std::vector<PrinterInfo> enumerate() override {
        return enumerate_native_printers();
    }

    PrinterCapabilities capabilities(
        const std::wstring& queue_name) override {
        PrinterHandle handle(queue_name);
        std::vector<std::byte> info_buffer = get_printer_info_2(handle.get());
        const auto* info =
            reinterpret_cast<const PRINTER_INFO_2W*>(info_buffer.data());
        const wchar_t* port = info->pPortName == nullptr ? L"" : info->pPortName;
        BidiData bidi = query_bidi_data(queue_name);

        PrinterCapabilities result;
        map_status(info->Status, result);
        const int copies = DeviceCapabilitiesW(
            queue_name.c_str(), port, DC_COPIES, nullptr, nullptr);
        result.max_copies = copies > 0 ? copies : 1;
        const int pages_per_minute = DeviceCapabilitiesW(
            queue_name.c_str(), port, DC_PRINTRATEPPM, nullptr, nullptr);
        result.pages_per_minute =
            pages_per_minute > 0 ? pages_per_minute : 1;
        result.supports_color = DeviceCapabilitiesW(
            queue_name.c_str(), port, DC_COLORDEVICE, nullptr, nullptr) == 1;
        result.supports_duplex =
            DeviceCapabilitiesW(
                queue_name.c_str(), port, DC_DUPLEX, nullptr, nullptr) == 1 &&
            bidi.duplex_unit_installed.value_or(false);

        const int paper_count = DeviceCapabilitiesW(
            queue_name.c_str(), port, DC_PAPERS, nullptr, nullptr);
        if (paper_count > 0) {
            std::vector<WORD> papers(static_cast<std::size_t>(paper_count));
            std::vector<POINT> sizes(static_cast<std::size_t>(paper_count));
            const int returned_papers = DeviceCapabilitiesW(
                queue_name.c_str(),
                port,
                DC_PAPERS,
                reinterpret_cast<LPWSTR>(papers.data()),
                nullptr);
            const int returned_sizes = DeviceCapabilitiesW(
                queue_name.c_str(),
                port,
                DC_PAPERSIZE,
                reinterpret_cast<LPWSTR>(sizes.data()),
                nullptr);
            const int count = std::min(returned_papers, returned_sizes);
            for (int index = 0; index < count; ++index) {
                const std::string keyword = paper_keyword(papers[index]);
                if (!keyword.empty() && sizes[index].x > 0 && sizes[index].y > 0) {
                    result.media.push_back(MediaSize{
                        keyword,
                        papers[index],
                        static_cast<std::uint32_t>(sizes[index].x),
                        static_cast<std::uint32_t>(sizes[index].y)});
                }
            }
        }

        const int resolution_count = DeviceCapabilitiesW(
            queue_name.c_str(), port, DC_ENUMRESOLUTIONS, nullptr, nullptr);
        if (resolution_count > 0) {
            std::vector<LONG> resolutions(
                static_cast<std::size_t>(resolution_count) * 2);
            const int returned = DeviceCapabilitiesW(
                queue_name.c_str(),
                port,
                DC_ENUMRESOLUTIONS,
                reinterpret_cast<LPWSTR>(resolutions.data()),
                nullptr);
            for (int index = 0; index < returned; ++index) {
                const LONG x = resolutions[static_cast<std::size_t>(index) * 2];
                const LONG y = resolutions[static_cast<std::size_t>(index) * 2 + 1];
                if (x > 0 && y > 0) {
                    result.resolutions.push_back(Resolution{x, y});
                }
            }
        }
        const auto mode_bytes =
            default_devmode(handle.get(), queue_name);
        if (mode_bytes.has_value()) {
            const auto* mode = reinterpret_cast<const DEVMODEW*>(
                mode_bytes->data());
            if ((mode->dmFields & DM_PAPERSIZE) != 0) {
                const std::string keyword =
                    paper_keyword(mode->dmPaperSize);
                if (!keyword.empty()) {
                    auto existing = std::find_if(
                        result.media.begin(),
                        result.media.end(),
                        [mode](const MediaSize& media) {
                            return media.dm_paper_size ==
                                static_cast<std::uint16_t>(
                                    mode->dmPaperSize);
                        });
                    if (existing == result.media.end()) {
                        auto [width, height] =
                            paper_dimensions(mode->dmPaperSize);
                        if ((mode->dmFields & DM_PAPERWIDTH) != 0 &&
                            mode->dmPaperWidth > 0) {
                            width = static_cast<std::uint32_t>(
                                mode->dmPaperWidth);
                        }
                        if ((mode->dmFields & DM_PAPERLENGTH) != 0 &&
                            mode->dmPaperLength > 0) {
                            height = static_cast<std::uint32_t>(
                                mode->dmPaperLength);
                        }
                        if (width > 0 && height > 0) {
                            result.media.push_back(MediaSize{
                                keyword,
                                static_cast<std::uint16_t>(
                                    mode->dmPaperSize),
                                width,
                                height});
                        }
                    }
                    if (std::any_of(
                            result.media.begin(),
                            result.media.end(),
                            [&keyword](const MediaSize& media) {
                                return media.ipp_keyword == keyword;
                            })) {
                        result.default_media_keyword = keyword;
                    }
                }
            }
            if ((mode->dmFields & DM_PRINTQUALITY) != 0 &&
                mode->dmPrintQuality > 0) {
                Resolution resolution;
                resolution.x_dpi = mode->dmPrintQuality;
                resolution.y_dpi =
                    (mode->dmFields & DM_YRESOLUTION) != 0 &&
                        mode->dmYResolution > 0
                    ? mode->dmYResolution
                    : mode->dmPrintQuality;
                if (std::none_of(
                        result.resolutions.begin(),
                        result.resolutions.end(),
                        [&resolution](const Resolution& value) {
                            return value.x_dpi ==
                                    resolution.x_dpi &&
                                value.y_dpi ==
                                    resolution.y_dpi;
                        })) {
                    result.resolutions.push_back(resolution);
                }
                result.default_resolution = resolution;
            }
        }
        if (result.resolutions.empty()) {
            const DEVMODEW* mode = mode_bytes.has_value()
                ? reinterpret_cast<const DEVMODEW*>(
                      mode_bytes->data())
                : nullptr;
            HDC device = CreateDCW(
                L"WINSPOOL",
                queue_name.c_str(),
                nullptr,
                mode);
            if (device != nullptr) {
                const int x = GetDeviceCaps(device, LOGPIXELSX);
                const int y = GetDeviceCaps(device, LOGPIXELSY);
                DeleteDC(device);
                if (x > 0 && y > 0) {
                    result.resolutions.push_back(
                        Resolution{x, y});
                }
            }
        }
        if (!result.default_media_keyword.has_value() &&
            !result.media.empty()) {
            result.default_media_keyword =
                result.media.front().ipp_keyword;
        }
        if (!result.default_resolution.has_value() &&
            !result.resolutions.empty()) {
            result.default_resolution =
                result.resolutions.front();
        }
        result.consumables =
            std::move(bidi.consumables);
        return result;
    }
};

}  // namespace

std::unique_ptr<IPrinterBackend> make_windows_printer_backend() {
    return std::make_unique<WindowsPrinterBackend>();
}

}  // namespace airspool
