#include <airspool/runtime.hpp>
#include <airspool/discovery.hpp>

#include <airspool/http.hpp>
#include <airspool/job.hpp>
#include <airspool/ipp.hpp>
#include <airspool/render.hpp>
#include <airspool/logger.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <iterator>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <thread>
#include <variant>
#include <vector>

namespace airspool {
namespace {

struct SharedPrinter {
    SharedPrinterConfig config;
    PrinterInfo info;
};

std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}


const wchar_t* operation_name(IppOperation operation) noexcept {
    switch (operation) {
        case IppOperation::print_job:
            return L"Print-Job";
        case IppOperation::validate_job:
            return L"Validate-Job";
        case IppOperation::cancel_job:
            return L"Cancel-Job";
        case IppOperation::get_job_attributes:
            return L"Get-Job-Attributes";
        case IppOperation::get_jobs:
            return L"Get-Jobs";
        case IppOperation::get_printer_attributes:
            return L"Get-Printer-Attributes";
    }
    return L"Unknown";
}

std::string wide_to_utf8(const std::wstring& value) {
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
        throw std::runtime_error("failed to convert printer text to UTF-8");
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
        throw std::runtime_error("failed to convert printer text to UTF-8");
    }
    return result;
}

IppValue string_value(IppValueTag tag, std::string text) {
    return IppValue{tag, std::move(text)};
}

IppAttribute string_attribute(
    std::string name,
    IppValueTag tag,
    const std::string& value) {
    return IppAttribute{
        std::move(name), {string_value(tag, value)}};
}

IppAttribute strings_attribute(
    std::string name,
    IppValueTag tag,
    const std::vector<std::string>& values) {
    IppAttribute attribute;
    attribute.name = std::move(name);
    for (const std::string& value : values) {
        attribute.values.push_back(string_value(tag, value));
    }
    return attribute;
}

IppAttribute integer_attribute(
    std::string name,
    IppValueTag tag,
    std::int32_t value) {
    return IppAttribute{
        std::move(name), {IppValue{tag, value}}};
}

IppAttribute integers_attribute(
    std::string name,
    IppValueTag tag,
    const std::vector<std::int32_t>& values) {
    IppAttribute attribute;
    attribute.name = std::move(name);
    for (const std::int32_t value : values) {
        attribute.values.push_back(IppValue{tag, value});
    }
    return attribute;
}

IppAttribute boolean_attribute(std::string name, bool value) {
    return IppAttribute{
        std::move(name), {IppValue{IppValueTag::boolean, value}}};
}

const IppAttribute* find_attribute(
    const IppMessage& message,
    IppDelimiterTag group_tag,
    const std::string& name) {
    for (const IppGroup& group : message.groups) {
        if (group.tag != group_tag) {
            continue;
        }
        for (const IppAttribute& attribute : group.attributes) {
            if (attribute.name == name) {
                return &attribute;
            }
        }
    }
    return nullptr;
}

IppValue media_collection_value(const MediaSize& media) {
    auto dimensions = std::make_shared<IppCollection>();
    dimensions->members.push_back(integer_attribute(
        "x-dimension",
        IppValueTag::integer,
        static_cast<std::int32_t>(media.width_tenth_mm * 10U)));
    dimensions->members.push_back(integer_attribute(
        "y-dimension",
        IppValueTag::integer,
        static_cast<std::int32_t>(media.height_tenth_mm * 10U)));
    auto collection = std::make_shared<IppCollection>();
    collection->members.push_back(string_attribute(
        "media-size-name", IppValueTag::keyword, media.ipp_keyword));
    collection->members.push_back(IppAttribute{
        "media-size",
        {IppValue{IppValueTag::begin_collection, dimensions}}});
    return IppValue{IppValueTag::begin_collection, collection};
}

const std::string* first_string(const IppAttribute* attribute) {
    if (attribute == nullptr || attribute->values.empty()) {
        return nullptr;
    }
    return std::get_if<std::string>(&attribute->values.front().data);
}

const std::int32_t* first_integer(const IppAttribute& attribute) {
    if (attribute.values.empty()) {
        return nullptr;
    }
    return std::get_if<std::int32_t>(&attribute.values.front().data);
}

bool job_template_attribute(const std::string& name) {
    constexpr const char* prefixes[] = {
        "copies-",
        "finishings-",
        "media-",
        "media-col-",
        "orientation-requested-",
        "output-bin-",
        "print-color-mode-",
        "print-quality-",
        "printer-resolution-",
        "sides-"};
    return std::any_of(
        std::begin(prefixes),
        std::end(prefixes),
        [&name](const char* prefix) {
            return name.rfind(prefix, 0) == 0;
        });
}

bool requested(
    const std::vector<std::string>& requested_attributes,
    const std::string& name) {
    if (requested_attributes.empty()) {
        return true;
    }
    if (std::find(
            requested_attributes.begin(),
            requested_attributes.end(),
            "all") != requested_attributes.end() ||
        std::find(
            requested_attributes.begin(),
            requested_attributes.end(),
            name) != requested_attributes.end()) {
        return true;
    }
    const bool job_template = job_template_attribute(name);
    return (job_template &&
            std::find(
                requested_attributes.begin(),
                requested_attributes.end(),
                "job-template") != requested_attributes.end()) ||
        (!job_template &&
         std::find(
             requested_attributes.begin(),
             requested_attributes.end(),
             "printer-description") != requested_attributes.end());
}

std::vector<std::string> requested_attributes(const IppMessage& request) {
    std::vector<std::string> values;
    const IppAttribute* attribute = find_attribute(
        request,
        IppDelimiterTag::operation_attributes,
        "requested-attributes");
    if (attribute == nullptr) {
        return values;
    }
    for (const IppValue& value : attribute->values) {
        if (const auto* text = std::get_if<std::string>(&value.data)) {
            values.push_back(*text);
        }
    }
    return values;
}

IppMessage make_response(
    const IppMessage& request,
    IppStatus status,
    const std::string& status_message) {
    IppMessage response;
    response.major = request.major;
    response.minor = request.minor;
    response.code = static_cast<std::uint16_t>(status);
    response.request_id = request.request_id;
    response.groups.push_back({
        IppDelimiterTag::operation_attributes,
        {
            string_attribute(
                "attributes-charset", IppValueTag::charset, "utf-8"),
            string_attribute(
                "attributes-natural-language",
                IppValueTag::natural_language,
                "en"),
            string_attribute(
                "status-message",
                IppValueTag::text_without_language,
                status_message),
        }});
    return response;
}

std::optional<IppMessage> validate_common_operation_attributes(
    const IppMessage& request) {
    if (request.groups.empty() ||
        request.groups.front().tag !=
            IppDelimiterTag::operation_attributes) {
        return make_response(
            request,
            IppStatus::client_error_bad_request,
            "Operation attributes are required.");
    }
    const std::vector<IppAttribute>& attributes =
        request.groups.front().attributes;
    if (attributes.size() < 2 ||
        attributes[0].name != "attributes-charset" ||
        attributes[1].name != "attributes-natural-language" ||
        attributes[0].values.size() != 1 ||
        attributes[1].values.size() != 1 ||
        attributes[0].values[0].tag != IppValueTag::charset ||
        attributes[1].values[0].tag != IppValueTag::natural_language) {
        return make_response(
            request,
            IppStatus::client_error_bad_request,
            "attributes-charset and attributes-natural-language must be "
            "the first two operation attributes.");
    }
    const std::string* charset = first_string(&attributes[0]);
    const std::string* language = first_string(&attributes[1]);
    if (charset == nullptr || lower_ascii(*charset) != "utf-8") {
        return make_response(
            request,
            IppStatus::client_error_charset_not_supported,
            "Only utf-8 is supported.");
    }
    if (language == nullptr || language->empty()) {
        return make_response(
            request,
            IppStatus::client_error_bad_request,
            "attributes-natural-language is invalid.");
    }
    for (std::size_t index = 2; index < attributes.size(); ++index) {
        if (attributes[index].name == "attributes-charset" ||
            attributes[index].name == "attributes-natural-language") {
            return make_response(
                request,
                IppStatus::client_error_bad_request,
                "Duplicate required operation attribute.");
        }
    }
    return std::nullopt;
}

std::string reason_keyword(PrinterStatusReason reason) {
    switch (reason) {
        case PrinterStatusReason::none:
            return "none";
        case PrinterStatusReason::paused:
            return "paused";
        case PrinterStatusReason::media_empty:
            return "media-empty";
        case PrinterStatusReason::media_jam:
            return "media-jam";
        case PrinterStatusReason::door_open:
            return "door-open";
        case PrinterStatusReason::offline:
            return "offline";
        case PrinterStatusReason::error:
            return "other";
    }
    return "other";
}

std::vector<IppAttribute> printer_attributes(
    const SharedPrinter& printer,
    const PrinterCapabilities& capabilities,
    const std::string& printer_uri,
    std::int32_t queued_job_count,
    std::int32_t printer_up_time,
    const std::vector<std::string>& selected) {
    std::vector<IppAttribute> attributes;
    const auto add = [&attributes, &selected](IppAttribute attribute) {
        if (requested(selected, attribute.name)) {
            attributes.push_back(std::move(attribute));
        }
    };

    add(string_attribute(
        "charset-configured", IppValueTag::charset, "utf-8"));
    add(strings_attribute(
        "charset-supported", IppValueTag::charset, {"utf-8"}));
    add(string_attribute(
        "natural-language-configured",
        IppValueTag::natural_language,
        "en"));
    add(strings_attribute(
        "generated-natural-language-supported",
        IppValueTag::natural_language,
        {"en"}));
    add(string_attribute(
        "printer-name",
        IppValueTag::name_without_language,
        wide_to_utf8(printer.info.name)));
    add(string_attribute(
        "printer-uuid",
        IppValueTag::uri,
        "urn:uuid:" + printer.config.uuid));
    add(string_attribute(
        "printer-info",
        IppValueTag::text_without_language,
        wide_to_utf8(printer.info.name)));
    add(string_attribute(
        "printer-make-and-model",
        IppValueTag::text_without_language,
        wide_to_utf8(printer.info.driver_name)));
    add(string_attribute(
        "printer-location",
        IppValueTag::text_without_language,
        "Windows"));
    std::string more_info = printer_uri;
    more_info.replace(0, 3, "http");
    const std::size_t resource_path = more_info.find("/printers/");
    if (resource_path != std::string::npos) {
        more_info.resize(resource_path + 1);
    }
    add(string_attribute(
        "printer-more-info", IppValueTag::uri, more_info));
    add(integer_attribute(
        "printer-up-time",
        IppValueTag::integer,
        printer_up_time));
    add(string_attribute(
        "printer-uri-supported", IppValueTag::uri, printer_uri));
    add(strings_attribute(
        "uri-authentication-supported", IppValueTag::keyword, {"none"}));
    add(strings_attribute(
        "uri-security-supported", IppValueTag::keyword, {"none"}));
    add(strings_attribute(
        "ipp-versions-supported", IppValueTag::keyword, {"1.1", "2.0"}));
    add(integers_attribute(
        "operations-supported",
        IppValueTag::enum_value,
        {
            static_cast<std::int32_t>(IppOperation::print_job),
            static_cast<std::int32_t>(IppOperation::validate_job),
            static_cast<std::int32_t>(IppOperation::cancel_job),
            static_cast<std::int32_t>(IppOperation::get_job_attributes),
            static_cast<std::int32_t>(IppOperation::get_jobs),
            static_cast<std::int32_t>(IppOperation::get_printer_attributes),
        }));
    add(boolean_attribute("multiple-document-jobs-supported", false));
    add(boolean_attribute("printer-is-accepting-jobs", true));
    add(integer_attribute(
        "queued-job-count", IppValueTag::integer, queued_job_count));
    add(integer_attribute(
        "printer-state",
        IppValueTag::enum_value,
        static_cast<std::int32_t>(capabilities.state)));
    std::vector<std::string> reasons;
    for (const PrinterStatusReason reason : capabilities.reasons) {
        reasons.push_back(reason_keyword(reason));
    }
    if (reasons.empty()) {
        reasons.push_back("none");
    }
    add(strings_attribute(
        "printer-state-reasons", IppValueTag::keyword, reasons));
    add(strings_attribute(
        "compression-supported",
        IppValueTag::keyword,
        {"none"}));
    add(string_attribute(
        "pdl-override-supported",
        IppValueTag::keyword,
        "not-attempted"));
    add(integer_attribute(
        "finishings-default", IppValueTag::enum_value, 3));
    add(integers_attribute(
        "finishings-supported", IppValueTag::enum_value, {3}));
    add(string_attribute(
        "output-bin-default", IppValueTag::keyword, "face-down"));
    add(strings_attribute(
        "output-bin-supported", IppValueTag::keyword, {"face-down"}));
    add(integer_attribute(
        "print-quality-default", IppValueTag::enum_value, 4));
    add(integers_attribute(
        "print-quality-supported", IppValueTag::enum_value, {4}));
    add(integer_attribute(
        "pages-per-minute",
        IppValueTag::integer,
        capabilities.pages_per_minute));
    if (capabilities.supports_color) {
        add(integer_attribute(
            "pages-per-minute-color",
            IppValueTag::integer,
            capabilities.pages_per_minute));
    }
    if (!capabilities.consumables.empty()) {
        std::vector<std::string> names;
        std::vector<std::string> types;
        std::vector<std::string> colors;
        std::vector<std::int32_t> levels;
        std::vector<std::int32_t> low_levels;
        std::vector<std::int32_t> high_levels;
        names.reserve(capabilities.consumables.size());
        types.reserve(capabilities.consumables.size());
        colors.reserve(capabilities.consumables.size());
        levels.reserve(capabilities.consumables.size());
        low_levels.reserve(capabilities.consumables.size());
        high_levels.reserve(capabilities.consumables.size());
        for (const PrinterConsumable& consumable :
             capabilities.consumables) {
            names.push_back(consumable.name);
            types.push_back(consumable.type);
            colors.push_back(consumable.color);
            levels.push_back(consumable.level_percent);
            low_levels.push_back(0);
            high_levels.push_back(100);
        }
        add(strings_attribute(
            "marker-names",
            IppValueTag::name_without_language,
            names));
        add(strings_attribute(
            "marker-types", IppValueTag::keyword, types));
        add(strings_attribute(
            "marker-colors",
            IppValueTag::name_without_language,
            colors));
        add(integers_attribute(
            "marker-levels",
            IppValueTag::integer,
            levels));
        add(integers_attribute(
            "marker-low-levels",
            IppValueTag::integer,
            low_levels));
        add(integers_attribute(
            "marker-high-levels",
            IppValueTag::integer,
            high_levels));
    }
    add(string_attribute(
        "document-format-default",
        IppValueTag::mime_media_type,
        "application/pdf"));
    add(strings_attribute(
        "document-format-supported",
        IppValueTag::mime_media_type,
        airprint_document_formats()));
    add(strings_attribute(
        "urf-supported",
        IppValueTag::keyword,
        airprint_urf_supported(capabilities)));

    if (!capabilities.media.empty()) {
        std::vector<std::string> media;
        for (const MediaSize& size : capabilities.media) {
            media.push_back(size.ipp_keyword);
        }
        const MediaSize* default_media =
            &capabilities.media.front();
        if (capabilities.default_media_keyword.has_value()) {
            const auto configured_default = std::find_if(
                capabilities.media.begin(),
                capabilities.media.end(),
                [&capabilities](const MediaSize& size) {
                    return size.ipp_keyword ==
                        *capabilities.default_media_keyword;
                });
            if (configured_default != capabilities.media.end()) {
                default_media = &*configured_default;
            }
        }
        add(string_attribute(
            "media-default",
            IppValueTag::keyword,
            default_media->ipp_keyword));
        add(strings_attribute(
            "media-supported", IppValueTag::keyword, media));
        add(strings_attribute(
            "media-col-supported",
            IppValueTag::keyword,
            {"media-size", "media-size-name"}));
        add(IppAttribute{
            "media-col-default",
            {media_collection_value(*default_media)}});
        add(IppAttribute{
            "media-col-ready",
            {media_collection_value(*default_media)}});
        IppAttribute media_col_database;
        media_col_database.name = "media-col-database";
        for (const MediaSize& size : capabilities.media) {
            media_col_database.values.push_back(
                media_collection_value(size));
        }
        if (std::find(
                selected.begin(),
                selected.end(),
                media_col_database.name) != selected.end()) {
            attributes.push_back(std::move(media_col_database));
        }
    }
    add(integer_attribute(
        "copies-default", IppValueTag::integer, 1));
    add(IppAttribute{
        "copies-supported",
        {IppValue{
            IppValueTag::range_of_integer,
            IppRange{1, std::max(capabilities.max_copies, 1)}}}});

    std::vector<std::string> sides{"one-sided"};
    if (capabilities.supports_duplex) {
        sides.push_back("two-sided-long-edge");
        sides.push_back("two-sided-short-edge");
    }
    add(string_attribute(
        "sides-default", IppValueTag::keyword, "one-sided"));
    add(strings_attribute(
        "sides-supported", IppValueTag::keyword, sides));
    add(boolean_attribute("color-supported", capabilities.supports_color));
    std::vector<std::string> color_modes{"monochrome"};
    if (capabilities.supports_color) {
        color_modes.push_back("color");
    }
    add(string_attribute(
        "print-color-mode-default",
        IppValueTag::keyword,
        capabilities.supports_color ? "color" : "monochrome"));
    add(strings_attribute(
        "print-color-mode-supported", IppValueTag::keyword, color_modes));
    add(integer_attribute(
        "orientation-requested-default", IppValueTag::enum_value, 3));
    add(integers_attribute(
        "orientation-requested-supported",
        IppValueTag::enum_value,
        {3, 4}));

    if (!capabilities.resolutions.empty()) {
        IppAttribute supported;
        supported.name = "printer-resolution-supported";
        const Resolution* default_resolution =
            &capabilities.resolutions.front();
        for (const Resolution& resolution : capabilities.resolutions) {
            supported.values.push_back(IppValue{
                IppValueTag::resolution,
                IppResolution{
                    resolution.x_dpi, resolution.y_dpi, 3}});
            if (capabilities.default_resolution.has_value() &&
                resolution.x_dpi ==
                    capabilities.default_resolution->x_dpi &&
                resolution.y_dpi ==
                    capabilities.default_resolution->y_dpi) {
                default_resolution = &resolution;
            }
        }
        add(IppAttribute{
            "printer-resolution-default",
            {IppValue{
                IppValueTag::resolution,
                IppResolution{
                    default_resolution->x_dpi,
                    default_resolution->y_dpi,
                    3}}}});
        add(std::move(supported));
    }
    return attributes;
}

bool contains_string(
    const IppAttribute& attribute,
    const std::vector<std::string>& accepted) {
    const std::string* value = first_string(&attribute);
    return value != nullptr &&
        std::find(accepted.begin(), accepted.end(), *value) != accepted.end();
}

const std::string* media_from_collection(const IppAttribute& attribute) {
    if (attribute.values.empty()) {
        return nullptr;
    }
    const auto* pointer = std::get_if<std::shared_ptr<IppCollection>>(
        &attribute.values.front().data);
    if (pointer == nullptr || !*pointer) {
        return nullptr;
    }
    for (const IppAttribute& member : (*pointer)->members) {
        if (member.name == "media-size-name") {
            return first_string(&member);
        }
    }
    return nullptr;
}

const MediaSize* media_size_from_collection(
    const IppAttribute& attribute,
    const PrinterCapabilities& capabilities) {
    if (attribute.values.empty()) {
        return nullptr;
    }
    const auto* collection = std::get_if<std::shared_ptr<IppCollection>>(
        &attribute.values.front().data);
    if (collection == nullptr || !*collection) {
        return nullptr;
    }
    for (const IppAttribute& member : (*collection)->members) {
        if (member.name == "media-size") {
            const auto* size_collection =
                member.values.empty()
                ? nullptr
                : std::get_if<std::shared_ptr<IppCollection>>(
                      &member.values.front().data);
            if (size_collection == nullptr || !*size_collection) {
                return nullptr;
            }
            const std::int32_t* x = nullptr;
            const std::int32_t* y = nullptr;
            for (const IppAttribute& dimension : (*size_collection)->members) {
                if (dimension.name == "x-dimension") {
                    x = first_integer(dimension);
                } else if (dimension.name == "y-dimension") {
                    y = first_integer(dimension);
                }
            }
            if (x == nullptr || y == nullptr) {
                return nullptr;
            }
            const auto found = std::find_if(
                capabilities.media.begin(),
                capabilities.media.end(),
                [x, y](const MediaSize& media) {
                    return static_cast<std::int32_t>(
                               media.width_tenth_mm * 10U) == *x &&
                        static_cast<std::int32_t>(
                            media.height_tenth_mm * 10U) == *y;
                });
            return found == capabilities.media.end() ? nullptr : &*found;
        }
    }
    const std::string* named = media_from_collection(attribute);
    if (named == nullptr) {
        return nullptr;
    }
    const auto found = std::find_if(
        capabilities.media.begin(),
        capabilities.media.end(),
        [named](const MediaSize& media) {
            return media.ipp_keyword == *named;
        });
    return found == capabilities.media.end() ? nullptr : &*found;
}

PrintOptions resolve_print_options(
    const IppMessage& request,
    const PrinterCapabilities& capabilities) {
    PrintOptions options;
    if (capabilities.default_media_keyword.has_value()) {
        options.media_keyword =
            capabilities.default_media_keyword;
    } else if (!capabilities.media.empty()) {
        options.media_keyword =
            capabilities.media.front().ipp_keyword;
    }
    options.color_mode = capabilities.supports_color
        ? PrintColorMode::color
        : PrintColorMode::monochrome;
    if (capabilities.default_resolution.has_value()) {
        options.x_dpi =
            capabilities.default_resolution->x_dpi;
        options.y_dpi =
            capabilities.default_resolution->y_dpi;
    } else if (!capabilities.resolutions.empty()) {
        options.x_dpi = capabilities.resolutions.front().x_dpi;
        options.y_dpi = capabilities.resolutions.front().y_dpi;
    }
    for (const IppGroup& group : request.groups) {
        if (group.tag != IppDelimiterTag::job_attributes) {
            continue;
        }
        for (const IppAttribute& attribute : group.attributes) {
            if (attribute.name == "media") {
                const std::string* media = first_string(&attribute);
                if (media != nullptr && std::any_of(
                        capabilities.media.begin(),
                        capabilities.media.end(),
                        [media](const MediaSize& value) {
                            return value.ipp_keyword == *media;
                        })) {
                    options.media_keyword = *media;
                }
            } else if (attribute.name == "media-col") {
                const MediaSize* media =
                    media_size_from_collection(attribute, capabilities);
                if (media != nullptr) {
                    options.media_keyword = media->ipp_keyword;
                }
            } else if (attribute.name == "copies") {
                const std::int32_t* copies = first_integer(attribute);
                if (copies != nullptr && *copies >= 1 &&
                    *copies <= std::max(capabilities.max_copies, 1)) {
                    options.copies = *copies;
                }
            } else if (attribute.name == "orientation-requested") {
                const std::int32_t* orientation = first_integer(attribute);
                if (orientation != nullptr && *orientation == 4) {
                    options.orientation = PrintOrientation::landscape;
                }
            } else if (attribute.name == "print-color-mode") {
                const std::string* color = first_string(&attribute);
                if (color != nullptr && *color == "color" &&
                    capabilities.supports_color) {
                    options.color_mode = PrintColorMode::color;
                } else if (color != nullptr && *color == "monochrome") {
                    options.color_mode = PrintColorMode::monochrome;
                }

            } else if (attribute.name == "sides") {
                const std::string* sides = first_string(&attribute);
                if (sides != nullptr && *sides == "two-sided-long-edge" &&
                    capabilities.supports_duplex) {
                    options.sides = PrintSides::two_sided_long_edge;
                } else if (
                    sides != nullptr && *sides == "two-sided-short-edge" &&
                    capabilities.supports_duplex) {
                    options.sides = PrintSides::two_sided_short_edge;
                }
            } else if (
                attribute.name == "printer-resolution" &&
                !attribute.values.empty()) {
                if (const auto* resolution = std::get_if<IppResolution>(
                        &attribute.values.front().data)) {
                    if (std::any_of(
                            capabilities.resolutions.begin(),
                            capabilities.resolutions.end(),
                            [resolution](const Resolution& available) {
                                return available.x_dpi == resolution->x &&
                                    available.y_dpi == resolution->y;
                            })) {
                        options.x_dpi = resolution->x;
                        options.y_dpi = resolution->y;
                    }
                }
            }
        }
    }
    return options;
}
std::vector<IppAttribute> job_attributes(
    const JobRecord& job,
    const std::string& printer_uri,
    const std::string& job_uri,
    const std::vector<std::string>& selected) {
    std::vector<IppAttribute> attributes;
    const auto add = [&attributes, &selected](IppAttribute attribute) {
        if (requested(selected, attribute.name)) {
            attributes.push_back(std::move(attribute));
        }
    };
    add(integer_attribute(
        "job-id", IppValueTag::integer, static_cast<std::int32_t>(job.job_id)));
    add(string_attribute("job-uri", IppValueTag::uri, job_uri));
    add(string_attribute(
        "job-name",
        IppValueTag::name_without_language,
        job.document_name.empty() ? "Untitled" : job.document_name));
    add(string_attribute(
        "job-originating-user-name",
        IppValueTag::name_without_language,
        job.requesting_user));
    add(string_attribute(
        "job-printer-uri", IppValueTag::uri, printer_uri));
    add(integer_attribute(
        "job-state",
        IppValueTag::enum_value,
        static_cast<std::int32_t>(job.state)));
    add(strings_attribute(
        "job-state-reasons",
        IppValueTag::keyword,
        job.state_reasons.empty()
            ? std::vector<std::string>{"none"}
            : job.state_reasons));
    add(integer_attribute(
        "time-at-creation",
        IppValueTag::integer,
        static_cast<std::int32_t>(std::min<std::uint64_t>(
            job.created_unix_seconds,
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int32_t>::max())))));
    add(string_attribute(
        "document-format",
        IppValueTag::mime_media_type,
        job.document_format));
    add(integer_attribute(
        "job-impressions-completed",
        IppValueTag::integer,
        job.impressions_completed));
    add(integer_attribute(
        "copies", IppValueTag::integer, job.options.copies));
    if (job.options.media_keyword.has_value()) {
        add(string_attribute(
            "media",
            IppValueTag::keyword,
            *job.options.media_keyword));
    }
    add(string_attribute(
        "sides",
        IppValueTag::keyword,
        job.options.sides == PrintSides::two_sided_long_edge
            ? "two-sided-long-edge"
            : job.options.sides == PrintSides::two_sided_short_edge
                ? "two-sided-short-edge"
                : "one-sided"));
    add(string_attribute(
        "print-color-mode",
        IppValueTag::keyword,
        job.options.color_mode == PrintColorMode::color
            ? "color"
            : "monochrome"));
    add(integer_attribute(
        "orientation-requested",
        IppValueTag::enum_value,
        job.options.orientation == PrintOrientation::landscape ? 4 : 3));
    if (job.options.x_dpi.has_value() && job.options.y_dpi.has_value()) {
        add(IppAttribute{
            "printer-resolution",
            {IppValue{
                IppValueTag::resolution,
                IppResolution{
                    *job.options.x_dpi, *job.options.y_dpi, 3}}}});
    }
    return attributes;
}

std::optional<std::uint32_t> requested_job_id(
    const IppMessage& request,
    const std::optional<std::uint32_t>& route_job_id) {
    if (route_job_id.has_value()) {
        return route_job_id;
    }
    const IppAttribute* id_attribute = find_attribute(
        request, IppDelimiterTag::operation_attributes, "job-id");
    if (id_attribute != nullptr) {
        const std::int32_t* id = first_integer(*id_attribute);
        if (id != nullptr && *id > 0) {
            return static_cast<std::uint32_t>(*id);
        }
    }
    const std::string* uri = first_string(find_attribute(
        request, IppDelimiterTag::operation_attributes, "job-uri"));
    if (uri == nullptr) {
        return std::nullopt;
    }
    const std::size_t slash = uri->find_last_of('/');
    if (slash == std::string::npos || slash + 1 == uri->size()) {
        return std::nullopt;
    }
    const std::string text = uri->substr(slash + 1);
    if (!std::all_of(text.begin(), text.end(), [](char value) {
            return value >= '0' && value <= '9';
        })) {
        return std::nullopt;
    }
    try {
        const unsigned long parsed = std::stoul(text);
        if (parsed == 0 ||
            parsed > std::numeric_limits<std::uint32_t>::max()) {
            return std::nullopt;
        }
        return static_cast<std::uint32_t>(parsed);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

bool terminal_job(JobState state) {
    return state == JobState::completed || state == JobState::canceled ||
        state == JobState::aborted;
}

IppMessage validate_job(
    const IppMessage& request,
    const SharedPrinter& printer,
    const PrinterCapabilities& capabilities,
    const std::string& route) {
    std::vector<IppAttribute> unsupported;
    const std::string* charset = first_string(find_attribute(
        request,
        IppDelimiterTag::operation_attributes,
        "attributes-charset"));
    const std::string* language = first_string(find_attribute(
        request,
        IppDelimiterTag::operation_attributes,
        "attributes-natural-language"));
    const std::string* uri = first_string(find_attribute(
        request,
        IppDelimiterTag::operation_attributes,
        "printer-uri"));
    if (charset == nullptr || lower_ascii(*charset) != "utf-8" ||
        language == nullptr || uri == nullptr ||
        uri->find(route) == std::string::npos) {
        return make_response(
            request, IppStatus::client_error_bad_request, "Invalid target attributes.");
    }

    const IppAttribute* format = find_attribute(
        request,
        IppDelimiterTag::operation_attributes,
        "document-format");
    if (format != nullptr &&
        !contains_string(
            *format,
            airprint_document_formats())) {
        unsupported.push_back(*format);
    }

    for (const IppGroup& group : request.groups) {
        if (group.tag != IppDelimiterTag::job_attributes) {
            continue;
        }
        for (const IppAttribute& attribute : group.attributes) {
            bool supported = false;
            if (attribute.name == "copies") {
                const std::int32_t* copies = first_integer(attribute);
                supported = copies != nullptr && *copies >= 1 &&
                    *copies <= std::max(capabilities.max_copies, 1);
            } else if (attribute.name == "sides") {
                const std::vector<std::string> sides = capabilities.supports_duplex
                    ? std::vector<std::string>{
                          "one-sided",
                          "two-sided-long-edge",
                          "two-sided-short-edge"}
                    : std::vector<std::string>{"one-sided"};
                supported = contains_string(attribute, sides);
            } else if (attribute.name == "print-color-mode") {
                supported = contains_string(
                    attribute,
                    capabilities.supports_color
                        ? std::vector<std::string>{"monochrome", "color"}
                        : std::vector<std::string>{"monochrome"});
            } else if (attribute.name == "media") {
                const std::string* media = first_string(&attribute);
                supported = media != nullptr && std::any_of(
                    capabilities.media.begin(),
                    capabilities.media.end(),
                    [media](const MediaSize& size) {
                        return size.ipp_keyword == *media;
                    });
            } else if (attribute.name == "media-col") {
                supported =
                    media_size_from_collection(attribute, capabilities) !=
                    nullptr;
            } else if (attribute.name == "printer-resolution") {
                if (!attribute.values.empty()) {
                    if (const auto* resolution = std::get_if<IppResolution>(
                            &attribute.values.front().data)) {
                        supported = std::any_of(
                            capabilities.resolutions.begin(),
                            capabilities.resolutions.end(),
                            [resolution](const Resolution& available) {
                                return available.x_dpi == resolution->x &&
                                    available.y_dpi == resolution->y;
                            });
                    }
                }
            } else if (attribute.name == "orientation-requested") {
                const std::int32_t* orientation = first_integer(attribute);
                supported = orientation != nullptr &&
                    (*orientation == 3 || *orientation == 4);
            }
            if (!supported) {
                unsupported.push_back(attribute);
            }
        }
    }

    bool fidelity = false;
    const IppAttribute* fidelity_attribute = find_attribute(
        request,
        IppDelimiterTag::operation_attributes,
        "ipp-attribute-fidelity");
    if (fidelity_attribute != nullptr && !fidelity_attribute->values.empty()) {
        if (const auto* value = std::get_if<bool>(
                &fidelity_attribute->values.front().data)) {
            fidelity = *value;
        }
    }
    IppStatus status = IppStatus::successful_ok;
    if (!unsupported.empty()) {
        status = fidelity
            ? IppStatus::client_error_attributes_or_values_not_supported
            : IppStatus::successful_ok_ignored_or_substituted_attributes;
    }
    IppMessage response = make_response(
        request,
        status,
        unsupported.empty() ? "successful-ok" : "Unsupported values present.");
    if (!unsupported.empty()) {
        response.groups.push_back(
            {IppDelimiterTag::unsupported_attributes, std::move(unsupported)});
    }
    static_cast<void>(printer);
    return response;
}

HttpResponse ipp_http_response(const IppMessage& message) {
    std::size_t attribute_count = 0;
    for (const IppGroup& group : message.groups) {
        attribute_count += group.attributes.size();
    }
    log(
        message.code >= 0x0400
            ? LogLevel::warning
            : LogLevel::debug,
        L"ipp",
        L"Response status-code=" +
            std::to_wstring(message.code) +
            L", request-id=" +
            std::to_wstring(message.request_id) +
            L", groups=" +
            std::to_wstring(message.groups.size()) +
            L", attributes=" +
            std::to_wstring(attribute_count) + L'.');
    HttpResponse response;
    response.headers.emplace_back("Content-Type", "application/ipp");
    response.body = serialize_ipp(message);
    return response;
}

HttpResponse text_response(int status, std::string reason, std::string body) {
    HttpResponse response;
    response.status = status;
    response.reason = std::move(reason);
    response.headers.emplace_back("Content-Type", "text/plain; charset=utf-8");
    response.body.assign(body.begin(), body.end());
    return response;
}

void write_all(HANDLE file, const std::uint8_t* data, std::size_t size) {
    std::size_t offset = 0;
    while (offset < size) {
        DWORD written = 0;
        const DWORD requested = static_cast<DWORD>(std::min<std::size_t>(
            size - offset,
            static_cast<std::size_t>(std::numeric_limits<DWORD>::max())));
        if (WriteFile(file, data + offset, requested, &written, nullptr) == FALSE ||
            written == 0) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "WriteFile(print job)");
        }
        offset += written;
    }
}

bool document_magic_matches(
    const std::string& format,
    const std::vector<std::uint8_t>& prefix) {
    if (format == "image/jpeg") {
        return prefix.size() >= 3 && prefix[0] == 0xFF &&
            prefix[1] == 0xD8 && prefix[2] == 0xFF;
    }
    if (format == "image/png") {
        constexpr std::uint8_t signature[] = {
            0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
        return prefix.size() >= sizeof(signature) &&
            std::equal(
                std::begin(signature), std::end(signature), prefix.begin());
    }
    if (format == "application/pdf") {
        constexpr char signature[] = "%PDF-";
        return prefix.size() >= sizeof(signature) - 1 &&
            std::equal(
                signature,
                signature + sizeof(signature) - 1,
                prefix.begin());
    }
    if (format == "image/urf") {
        constexpr std::uint8_t signature[] = {
            'U', 'N', 'I', 'R', 'A', 'S', 'T', 0};
        return prefix.size() >= sizeof(signature) &&
            std::equal(
                std::begin(signature), std::end(signature), prefix.begin());
    }
    return false;
}

}  // namespace

class Runtime::Impl final {
public:
    void start(
        const AppConfig& config,
        IPrinterBackend& backend,
        const std::wstring& data_root) {
        if (server_.running()) {
            throw std::logic_error("runtime is already running");
        }
        config_ = config;
        started_tick_ = GetTickCount();
        backend_ = &backend;
        jobs_ = std::make_unique<JobStore>(data_root);
        jobs_->initialize();
        for (const JobRecord& retained : jobs_->list()) {
            if (retained.state == JobState::processing ||
                retained.state == JobState::processing_stopped) {
                JobRecord interrupted = retained;
                interrupted.state = JobState::aborted;
                interrupted.state_reasons = {"service-off-line"};
                DeleteFileW(interrupted.spool_path.c_str());
                jobs_->update(interrupted);
            }
        }
        executor_ = std::make_unique<JobExecutor>(*jobs_);
        executor_->start();
        for (const JobRecord& retained : jobs_->list()) {
            if (retained.state == JobState::pending) {
                executor_->enqueue(retained.job_id);
            }
        }
        printers_.clear();
        const std::vector<PrinterInfo> available = backend.enumerate();
        for (const SharedPrinterConfig& configured : config.printers) {
            if (!configured.enabled) {
                continue;
            }
            const auto match = std::find_if(
                available.begin(),
                available.end(),
                [&configured](const PrinterInfo& printer) {
                    return printer.name == configured.queue_name;
                });
            if (match != available.end()) {
                printers_.push_back(SharedPrinter{configured, *match});
            }
        }
        const std::string address = printers_.empty() ? "127.0.0.1" : "0.0.0.0";
        server_.start(
            address,
            config.listen_port,
            [this](const HttpRequestHead& request, BodyReader& body) {
                return handle(request, body);
            });
        start_discovery();
    }

    void stop() noexcept {
        server_.stop();
        discovery_stopping_ = true;
        if (discovery_start_thread_.joinable()) {
            discovery_start_thread_.join();
        }
        if (discovery_) {
            discovery_->stop();
            discovery_.reset();
        }
        if (executor_) {
            executor_->stop();
            executor_.reset();
        }
        printers_.clear();
        backend_ = nullptr;
        jobs_.reset();
        discovery_stopping_ = false;
    }

    bool running() const noexcept { return server_.running(); }
    std::uint16_t port() const noexcept { return server_.port(); }

    std::vector<JobRecord> jobs() const {
        return jobs_ ? jobs_->list() : std::vector<JobRecord>{};
    }

    void cancel_job(std::uint32_t job_id) {
        if (executor_) {
            executor_->cancel(job_id);
        }
    }

    std::string discovery_error() const {
        std::lock_guard<std::mutex> lock(discovery_mutex_);
        return discovery_error_;
    }

private:
    void start_discovery() {
        {
            std::lock_guard<std::mutex> lock(discovery_mutex_);
            discovery_error_.clear();
        }
        if (printers_.empty()) {
            return;
        }
        try {
            discovery_ = make_embedded_discovery_publisher();
        } catch (const std::exception& error) {
            {
                std::lock_guard<std::mutex> lock(discovery_mutex_);
                discovery_error_ = error.what();
            }
            log(LogLevel::warning, L"discovery", L"Embedded mDNS is unavailable.");
            return;
        }
        discovery_stopping_ = false;
        try {
            discovery_start_thread_ = std::thread([this]() {
                try {
                    std::vector<DiscoveryPrinter> discovered;
                    discovered.reserve(printers_.size());
                    for (const SharedPrinter& printer : printers_) {
                        if (discovery_stopping_) {
                            return;
                        }
                        PrinterCapabilities capabilities =
                            backend_->capabilities(
                                printer.info.name);
                        log(
                            LogLevel::info,
                            L"printer",
                            L"Capabilities for '" +
                                printer.info.name +
                                L"': state=" +
                                std::to_wstring(
                                    static_cast<std::int32_t>(
                                        capabilities.state)) +
                                L", media=" +
                                std::to_wstring(
                                    capabilities.media.size()) +
                                L", resolutions=" +
                                std::to_wstring(
                                    capabilities.resolutions.size()) +
                                L", consumables=" +
                                std::to_wstring(
                                    capabilities.consumables.size()) +
                                L", color=" +
                                (capabilities.supports_color
                                    ? L"true"
                                    : L"false") +
                                L", duplex=" +
                                (capabilities.supports_duplex
                                    ? L"true."
                                    : L"false."));
                        std::wstring defaults =
                            L"Defaults for '" +
                            printer.info.name +
                            L"': media=";
                        if (capabilities.default_media_keyword.has_value()) {
                            defaults.append(
                                capabilities.default_media_keyword->begin(),
                                capabilities.default_media_keyword->end());
                        } else {
                            defaults.append(L"none");
                        }
                        defaults.append(L", resolution=");
                        if (capabilities.default_resolution.has_value()) {
                            defaults.append(std::to_wstring(
                                capabilities.default_resolution->x_dpi));
                            defaults.push_back(L'x');
                            defaults.append(std::to_wstring(
                                capabilities.default_resolution->y_dpi));
                            defaults.append(L"dpi");
                        } else {
                            defaults.append(L"none");
                        }
                        defaults.append(
                            L", max-copies=" +
                            std::to_wstring(
                                capabilities.max_copies) +
                            L", ppm=" +
                            std::to_wstring(
                                capabilities.pages_per_minute) +
                            L'.');
                        log(
                            LogLevel::info,
                            L"printer",
                            defaults);

                        std::wstring details =
                            L"Supported media for '" +
                            printer.info.name + L"': ";
                        for (std::size_t index = 0;
                             index < capabilities.media.size();
                             ++index) {
                            if (index != 0) {
                                details.push_back(L',');
                            }
                            details.append(
                                capabilities.media[index]
                                    .ipp_keyword.begin(),
                                capabilities.media[index]
                                    .ipp_keyword.end());
                        }
                        details.append(L"; resolutions=");
                        for (std::size_t index = 0;
                             index < capabilities.resolutions.size();
                             ++index) {
                            if (index != 0) {
                                details.push_back(L',');
                            }
                            details.append(std::to_wstring(
                                capabilities.resolutions[index]
                                    .x_dpi));
                            details.push_back(L'x');
                            details.append(std::to_wstring(
                                capabilities.resolutions[index]
                                    .y_dpi));
                        }
                        details.push_back(L'.');
                        log(
                            LogLevel::debug,
                            L"printer",
                            details);
                        discovered.push_back(DiscoveryPrinter{
                            printer.config.resource_id,
                            printer.config.uuid,
                            printer.info.name,
                            printer.info.driver_name,
                            std::move(capabilities)});
                    }
                    if (!discovery_stopping_) {
                        discovery_->publish(discovered, config_.listen_port);
                    }
                } catch (const std::exception& error) {
                    {
                        std::lock_guard<std::mutex> lock(discovery_mutex_);
                        discovery_error_ = error.what();
                    }
                    log(
                        LogLevel::error,
                        L"discovery",
                        L"Embedded mDNS publication failed.");
                }
            });
        } catch (...) {
            discovery_.reset();
            throw;
        }
    }

    HttpResponse handle_print(
        const HttpRequestHead& http_request,
        BodyReader& body,
        const IppMessage& ipp_request,
        const SharedPrinter& printer,
        const PrinterCapabilities& capabilities,
        const std::string& route,
        const std::vector<std::uint8_t>& document_prefix) {
        IppMessage validation =
            validate_job(ipp_request, printer, capabilities, route);
        if (validation.code >= 0x0400) {
            return ipp_http_response(validation);
        }
        const std::string* format = first_string(find_attribute(
            ipp_request,
            IppDelimiterTag::operation_attributes,
            "document-format"));
        if (format == nullptr ||
            std::find(
                airprint_document_formats().begin(),
                airprint_document_formats().end(),
                *format) == airprint_document_formats().end()) {
            return ipp_http_response(make_response(
                ipp_request,
                IppStatus::client_error_document_format_not_supported,
                "The document format is not supported."));
        }
        const std::string* compression = first_string(find_attribute(
            ipp_request,
            IppDelimiterTag::operation_attributes,
            "compression"));
        if (compression != nullptr && *compression != "none") {
            return ipp_http_response(make_response(
                ipp_request,
                IppStatus::client_error_attributes_or_values_not_supported,
                "Document compression is not supported."));
        }

        const std::uint32_t job_id = jobs_->reserve_job_id();
        const std::wstring part_path = jobs_->spool_directory() + L"\\" +
            std::to_wstring(job_id) + L".part";
        const std::wstring final_path = jobs_->spool_directory() + L"\\" +
            std::to_wstring(job_id) + L".job";
        HANDLE file = CreateFileW(
            part_path.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return ipp_http_response(make_response(
                ipp_request,
                IppStatus::server_error_internal_error,
                "Unable to create the spool file."));
        }

        std::vector<std::uint8_t> magic;
        magic.reserve(8);
        std::uint64_t total = 0;
        bool too_large = false;
        bool job_added = false;
        try {
            const auto consume = [&](const std::uint8_t* data, std::size_t size) {
                if (size > 512ULL * 1024ULL * 1024ULL - total) {
                    too_large = true;
                    throw std::length_error("print job exceeds 512 MiB");
                }
                const std::size_t magic_amount =
                    std::min<std::size_t>(8 - magic.size(), size);
                magic.insert(magic.end(), data, data + magic_amount);
                write_all(file, data, size);
                total += size;
            };
            if (!document_prefix.empty()) {
                consume(document_prefix.data(), document_prefix.size());
            }
            std::array<std::uint8_t, 64 * 1024> buffer{};
            for (;;) {
                const std::size_t amount = body.read(
                    buffer.data(), buffer.size());
                if (amount == 0) {
                    break;
                }
                consume(buffer.data(), amount);
            }
            if (total == 0 || !document_magic_matches(*format, magic)) {
                CloseHandle(file);
                file = INVALID_HANDLE_VALUE;
                DeleteFileW(part_path.c_str());
                return ipp_http_response(make_response(
                    ipp_request,
                    IppStatus::client_error_document_format_error,
                    "Document bytes do not match document-format."));
            }
            if (FlushFileBuffers(file) == FALSE) {
                throw std::system_error(
                    static_cast<int>(GetLastError()),
                    std::system_category(),
                    "FlushFileBuffers(print job)");
            }
            CloseHandle(file);
            file = INVALID_HANDLE_VALUE;
            if (MoveFileExW(
                    part_path.c_str(),
                    final_path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ==
                FALSE) {
                throw std::system_error(
                    static_cast<int>(GetLastError()),
                    std::system_category(),
                    "MoveFileExW(print job)");
            }

            const std::string* requesting_user = first_string(find_attribute(
                ipp_request,
                IppDelimiterTag::operation_attributes,
                "requesting-user-name"));
            const std::string* document_name = first_string(find_attribute(
                ipp_request,
                IppDelimiterTag::operation_attributes,
                "document-name"));
            JobRecord job;
            job.job_id = job_id;
            job.printer_resource = printer.config.resource_id;
            job.queue_name = printer.info.name;
            job.requesting_user =
                requesting_user == nullptr ? "anonymous" : *requesting_user;
            job.document_name =
                document_name == nullptr ? "Untitled" : *document_name;
            job.document_format = *format;
            job.options = resolve_print_options(ipp_request, capabilities);
            job.state = JobState::pending;
            job.state_reasons = { "none" };
            job.created_unix_seconds = unix_time_now();
            job.spool_path = final_path;
            jobs_->add(job);
            job_added = true;
            executor_->enqueue(job_id);
            std::wstring accepted =
                L"Accepted job " + std::to_wstring(job_id) +
                L" for queue '" + job.queue_name +
                L"', format=";
            accepted.append(format->begin(), format->end());
            accepted.push_back(L'.');
            log(LogLevel::info, L"print", accepted);

            const std::string* host =
                find_header(http_request.headers, "Host");
            const std::string authority = host == nullptr
                ? "localhost:" + std::to_string(config_.listen_port)
                : *host;
            validation.groups.push_back({
                IppDelimiterTag::job_attributes,
                {
                    integer_attribute(
                        "job-id",
                        IppValueTag::integer,
                        static_cast<std::int32_t>(job_id)),
                    string_attribute(
                        "job-uri",
                        IppValueTag::uri,
                        "ipp://" + authority + route + "/jobs/" +
                            std::to_string(job_id)),
                    integer_attribute(
                        "job-state",
                        IppValueTag::enum_value,
                        static_cast<std::int32_t>(JobState::pending)),
                    string_attribute(
                        "job-state-reasons",
                        IppValueTag::keyword,
                        "none"),
                }});
            return ipp_http_response(validation);
        } catch (const std::exception& error) {
            if (file != INVALID_HANDLE_VALUE) {
                CloseHandle(file);
            }
            DeleteFileW(part_path.c_str());
            DeleteFileW(final_path.c_str());
            if (job_added) {
                jobs_->remove(job_id);
            }
            return ipp_http_response(make_response(
                ipp_request,
                too_large
                    ? IppStatus::client_error_request_entity_too_large
                    : IppStatus::server_error_internal_error,
                error.what()));
        }
    }

    HttpResponse handle(const HttpRequestHead& request, BodyReader& body) {
        std::wstring request_line = L"Request ";
        request_line.append(request.method.begin(), request.method.end());
        request_line.push_back(L' ');
        request_line.append(request.target.begin(), request.target.end());
        log(LogLevel::info, L"http", request_line);
        if (request.method == "GET" && request.target == "/") {
            std::string listing = "AirSpool\n";
            for (const SharedPrinter& printer : printers_) {
                listing.append(wide_to_utf8(printer.info.name))
                    .append(" /printers/")
                    .append(printer.config.resource_id)
                    .push_back('\n');
            }
            return text_response(200, "OK", std::move(listing));
        }
        constexpr char prefix[] = "/printers/";
        if (request.method != "POST" ||
            request.target.rfind(prefix, 0) != 0) {
            return text_response(404, "Not Found", "404 Not Found\n");
        }
        std::string resource_path =
            request.target.substr(sizeof(prefix) - 1);
        const std::size_t query = resource_path.find('?');
        if (query != std::string::npos) {
            resource_path.resize(query);
        }
        const std::size_t slash = resource_path.find('/');
        const std::string resource = resource_path.substr(0, slash);
        std::optional<std::uint32_t> route_job_id;
        if (slash != std::string::npos) {
            const std::string suffix = resource_path.substr(slash);
            constexpr char jobs_prefix[] = "/jobs/";
            if (suffix.rfind(jobs_prefix, 0) != 0) {
                return text_response(404, "Not Found", "404 Not Found\n");
            }
            const std::string id_text =
                suffix.substr(sizeof(jobs_prefix) - 1);
            if (id_text.empty() ||
                !std::all_of(id_text.begin(), id_text.end(), [](char value) {
                    return value >= '0' && value <= '9';
                })) {
                return text_response(404, "Not Found", "404 Not Found\n");
            }
            try {
                const unsigned long parsed = std::stoul(id_text);
                if (parsed == 0 ||
                    parsed > std::numeric_limits<std::uint32_t>::max()) {
                    return text_response(404, "Not Found", "404 Not Found\n");
                }
                route_job_id = static_cast<std::uint32_t>(parsed);
            } catch (const std::exception&) {
                return text_response(404, "Not Found", "404 Not Found\n");
            }
        }
        auto printer = std::find_if(
            printers_.begin(),
            printers_.end(),
            [&resource](const SharedPrinter& value) {
                return value.config.resource_id == resource;
            });
        if (printer == printers_.end()) {
            return text_response(404, "Not Found", "404 Not Found\n");
        }
        const std::string* content_type =
            find_header(request.headers, "Content-Type");
        if (content_type == nullptr ||
            lower_ascii(*content_type) != "application/ipp") {
            return text_response(
                415, "Unsupported Media Type", "415 Unsupported Media Type\n");
        }
        std::vector<std::uint8_t> attribute_bytes;
        std::vector<std::uint8_t> document_prefix;
        IppParseSuccess parsed_success;
        const auto malformed_header = [&attribute_bytes]() {
            IppMessage malformed;
            if (attribute_bytes.size() >= 2 &&
                ((attribute_bytes[0] == 1 && attribute_bytes[1] == 1) ||
                 (attribute_bytes[0] == 2 && attribute_bytes[1] == 0))) {
                malformed.major = attribute_bytes[0];
                malformed.minor = attribute_bytes[1];
            }
            if (attribute_bytes.size() >= 8) {
                malformed.request_id =
                    static_cast<std::uint32_t>(attribute_bytes[4]) << 24U |
                    static_cast<std::uint32_t>(attribute_bytes[5]) << 16U |
                    static_cast<std::uint32_t>(attribute_bytes[6]) << 8U |
                    static_cast<std::uint32_t>(attribute_bytes[7]);
            }
            return malformed;
        };
        bool parsed_complete = false;
        std::array<std::uint8_t, 8192> buffer{};
        while (!parsed_complete) {
            const std::size_t amount = body.read(buffer.data(), buffer.size());
            if (amount != 0) {
                attribute_bytes.insert(
                    attribute_bytes.end(),
                    buffer.begin(),
                    buffer.begin() + amount);
            }
            const IppParseResult parsed = parse_ipp_prefix(
                ByteView{attribute_bytes.data(), attribute_bytes.size()});
            if (const auto* success = std::get_if<IppParseSuccess>(&parsed)) {
                parsed_success = *success;
                document_prefix.assign(
                    attribute_bytes.begin() +
                        static_cast<std::ptrdiff_t>(success->consumed),
                    attribute_bytes.end());
                parsed_complete = true;
                break;
            }
            if (const auto* error = std::get_if<IppParseError>(&parsed)) {
                IppMessage malformed = malformed_header();
                const bool unsupported_version =
                    error->reason == "unsupported IPP version";
                if (unsupported_version && attribute_bytes.size() >= 2) {
                    malformed.major = attribute_bytes[0] >= 2 ? 2 : 1;
                    malformed.minor = attribute_bytes[0] >= 2 ? 0 : 1;
                }
                return ipp_http_response(make_response(
                    malformed,
                    unsupported_version
                        ? IppStatus::server_error_version_not_supported
                        : IppStatus::client_error_bad_request,
                    error->reason));
            }
            if (attribute_bytes.size() > 1024 * 1024) {
                return text_response(
                    413, "Payload Too Large", "413 Payload Too Large\n");
            }
            if (amount == 0) {
                IppMessage malformed = malformed_header();
                return ipp_http_response(make_response(
                    malformed,
                    IppStatus::client_error_bad_request,
                    "Truncated IPP request."));
            }
        }

        const IppMessage& ipp_request = parsed_success.message;
        if (ipp_request.request_id == 0 ||
            ipp_request.request_id > 0x7FFFFFFFU) {
            return ipp_http_response(make_response(
                ipp_request,
                IppStatus::client_error_bad_request,
                "request-id must be between 1 and 2147483647."));
        }
        if (const auto common_error =
                validate_common_operation_attributes(ipp_request)) {
            return ipp_http_response(*common_error);
        }
        const std::string route = "/printers/" + resource;
        const IppOperation operation =
            static_cast<IppOperation>(ipp_request.code);
        std::wstring operation_message =
            L"Operation " + std::wstring(operation_name(operation)) +
            L", request-id=" +
            std::to_wstring(ipp_request.request_id) +
            L", resource='";
        operation_message.append(resource.begin(), resource.end());
        operation_message.append(L"'.");
        log(LogLevel::info, L"ipp", operation_message);
        const std::string* requested_printer_uri = first_string(
            find_attribute(
                ipp_request,
                IppDelimiterTag::operation_attributes,
                "printer-uri"));
        const bool requires_printer_uri =
            operation == IppOperation::print_job ||
            operation == IppOperation::validate_job ||
            operation == IppOperation::get_printer_attributes ||
            operation == IppOperation::get_jobs;
        if (requires_printer_uri && requested_printer_uri == nullptr) {
            return ipp_http_response(make_response(
                ipp_request,
                IppStatus::client_error_bad_request,
                "printer-uri operation attribute is required."));
        }
        if (requested_printer_uri != nullptr &&
            requested_printer_uri->find(route) == std::string::npos) {
            return ipp_http_response(make_response(
                ipp_request,
                IppStatus::client_error_not_found,
                "printer-uri does not identify this printer."));
        }
        PrinterCapabilities capabilities;
        try {
            capabilities = backend_->capabilities(printer->info.name);
        } catch (const std::exception& error) {
            log(LogLevel::error, L"ipp", L"Printer capability query failed.");
            return ipp_http_response(make_response(
                ipp_request,
                IppStatus::server_error_service_unavailable,
                error.what()));
        }

        const std::string* host = find_header(request.headers, "Host");
        const std::string authority = host == nullptr
            ? "localhost:" + std::to_string(config_.listen_port)
            : *host;
        const std::string printer_uri = "ipp://" + authority + route;

        switch (static_cast<IppOperation>(ipp_request.code)) {
            case IppOperation::get_printer_attributes: {
                const std::vector<JobRecord> current_jobs = jobs_->list();
                const std::int32_t queued = static_cast<std::int32_t>(
                    std::count_if(
                        current_jobs.begin(),
                        current_jobs.end(),
                        [&resource](const JobRecord& job) {
                            return job.printer_resource == resource &&
                                !terminal_job(job.state);
                        }));
                IppMessage response = make_response(
                    ipp_request, IppStatus::successful_ok, "successful-ok");
                response.groups.push_back({
                    IppDelimiterTag::printer_attributes,
                    printer_attributes(
                        *printer,
                        capabilities,
                        printer_uri,
                        queued,
                        static_cast<std::int32_t>(
                            (GetTickCount() - started_tick_) / 1000U),
                        requested_attributes(ipp_request))});
                return ipp_http_response(response);
            }
            case IppOperation::validate_job:
                return ipp_http_response(validate_job(
                    ipp_request, *printer, capabilities, route));
            case IppOperation::print_job:
                return handle_print(
                    request,
                    body,
                    ipp_request,
                    *printer,
                    capabilities,
                    route,
                    document_prefix);
            case IppOperation::get_job_attributes: {
                const std::optional<std::uint32_t> id =
                    requested_job_id(ipp_request, route_job_id);
                if (!id.has_value()) {
                    return ipp_http_response(make_response(
                        ipp_request,
                        IppStatus::client_error_bad_request,
                        "A valid job-id or job-uri is required."));
                }
                const std::optional<JobRecord> job = jobs_->get(*id);
                if (!job.has_value() ||
                    job->printer_resource != resource) {
                    return ipp_http_response(make_response(
                        ipp_request,
                        IppStatus::client_error_not_found,
                        "The job was not found."));
                }
                IppMessage response = make_response(
                    ipp_request, IppStatus::successful_ok, "successful-ok");
                response.groups.push_back({
                    IppDelimiterTag::job_attributes,
                    job_attributes(
                        *job,
                        printer_uri,
                        printer_uri + "/jobs/" + std::to_string(*id),
                        requested_attributes(ipp_request))});
                return ipp_http_response(response);
            }
            case IppOperation::get_jobs: {
                std::string which = "not-completed";
                if (const std::string* value = first_string(find_attribute(
                        ipp_request,
                        IppDelimiterTag::operation_attributes,
                        "which-jobs"))) {
                    which = *value;
                }
                if (which != "not-completed" && which != "completed" &&
                    which != "all") {
                    return ipp_http_response(make_response(
                        ipp_request,
                        IppStatus::client_error_attributes_or_values_not_supported,
                        "which-jobs is not supported."));
                }
                bool my_jobs = false;
                const IppAttribute* my_jobs_attribute = find_attribute(
                    ipp_request,
                    IppDelimiterTag::operation_attributes,
                    "my-jobs");
                if (my_jobs_attribute != nullptr &&
                    !my_jobs_attribute->values.empty()) {
                    if (const auto* value = std::get_if<bool>(
                            &my_jobs_attribute->values.front().data)) {
                        my_jobs = *value;
                    }
                }
                const std::string* user = first_string(find_attribute(
                    ipp_request,
                    IppDelimiterTag::operation_attributes,
                    "requesting-user-name"));
                std::int32_t limit = std::numeric_limits<std::int32_t>::max();
                const IppAttribute* limit_attribute = find_attribute(
                    ipp_request,
                    IppDelimiterTag::operation_attributes,
                    "limit");
                if (limit_attribute != nullptr) {
                    const std::int32_t* value = first_integer(*limit_attribute);
                    if (value == nullptr || *value < 1) {
                        return ipp_http_response(make_response(
                            ipp_request,
                            IppStatus::client_error_attributes_or_values_not_supported,
                            "limit is invalid."));
                    }
                    limit = *value;
                }
                IppMessage response = make_response(
                    ipp_request, IppStatus::successful_ok, "successful-ok");
                auto selected = requested_attributes(ipp_request);
                if (selected.empty()) {
                    selected = {"job-id", "job-uri"};
                }
                for (const JobRecord& job : jobs_->list()) {
                    if (job.printer_resource != resource ||
                        (which == "completed" && !terminal_job(job.state)) ||
                        (which == "not-completed" && terminal_job(job.state)) ||
                        (my_jobs &&
                         (user == nullptr || job.requesting_user != *user))) {
                        continue;
                    }
                    response.groups.push_back({
                        IppDelimiterTag::job_attributes,
                        job_attributes(
                            job,
                            printer_uri,
                            printer_uri + "/jobs/" +
                                std::to_string(job.job_id),
                            selected)});
                    if (--limit == 0) {
                        break;
                    }
                }
                return ipp_http_response(response);
            }
            case IppOperation::cancel_job: {
                const std::optional<std::uint32_t> id =
                    requested_job_id(ipp_request, route_job_id);
                const std::optional<JobRecord> job =
                    id.has_value() ? jobs_->get(*id) : std::nullopt;
                if (!id.has_value() || !job.has_value() ||
                    job->printer_resource != resource) {
                    return ipp_http_response(make_response(
                        ipp_request,
                        IppStatus::client_error_not_found,
                        "The job was not found."));
                }
                if (terminal_job(job->state)) {
                    return ipp_http_response(make_response(
                        ipp_request,
                        IppStatus::client_error_not_possible,
                        "The job is already terminal."));
                }
                executor_->cancel(*id);
                return ipp_http_response(make_response(
                    ipp_request,
                    IppStatus::successful_ok,
                    "successful-ok"));
            }
            default:
                return ipp_http_response(make_response(
                    ipp_request,
                    IppStatus::server_error_operation_not_supported,
                    "Operation is not supported."));
        }
    }

    HttpServer server_;
    AppConfig config_;
    IPrinterBackend* backend_{nullptr};
    std::vector<SharedPrinter> printers_;
    std::unique_ptr<JobStore> jobs_;
    std::unique_ptr<JobExecutor> executor_;
    std::unique_ptr<IDiscoveryPublisher> discovery_;
    std::thread discovery_start_thread_;
    std::atomic<bool> discovery_stopping_{false};
    mutable std::mutex discovery_mutex_;
    std::string discovery_error_;
    DWORD started_tick_{0};
};

Runtime::Runtime() : impl_(std::make_unique<Impl>()) {}
Runtime::~Runtime() = default;

void Runtime::start(
    const AppConfig& config,
    IPrinterBackend& printer_backend,
    const std::wstring& data_root) {
    impl_->start(config, printer_backend, data_root);
}

void Runtime::stop() noexcept {
    impl_->stop();
}

std::vector<JobRecord> Runtime::jobs() const {
    return impl_->jobs();
}

void Runtime::cancel_job(std::uint32_t job_id) {
    impl_->cancel_job(job_id);
}

std::string Runtime::discovery_error() const {
    return impl_->discovery_error();
}

bool Runtime::running() const noexcept {
    return impl_->running();
}

std::uint16_t Runtime::port() const noexcept {
    return impl_->port();
}

}  // namespace airspool
