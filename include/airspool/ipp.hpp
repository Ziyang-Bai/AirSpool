#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace airspool {

enum class IppOperation : std::uint16_t {
    print_job = 0x0002,
    validate_job = 0x0004,
    cancel_job = 0x0008,
    get_job_attributes = 0x0009,
    get_jobs = 0x000A,
    get_printer_attributes = 0x000B,
};

enum class IppStatus : std::uint16_t {
    successful_ok = 0x0000,
    successful_ok_ignored_or_substituted_attributes = 0x0001,
    client_error_bad_request = 0x0400,
    client_error_forbidden = 0x0401,
    client_error_not_possible = 0x0404,
    client_error_not_found = 0x0406,
    client_error_charset_not_supported = 0x040D,
    client_error_request_entity_too_large = 0x0408,
    client_error_document_format_not_supported = 0x040A,
    client_error_attributes_or_values_not_supported = 0x040B,
    client_error_conflicting_attributes = 0x040E,
    client_error_document_format_error = 0x0411,
    server_error_internal_error = 0x0500,
    server_error_operation_not_supported = 0x0501,
    server_error_service_unavailable = 0x0502,
    server_error_version_not_supported = 0x0503,
    server_error_not_accepting_jobs = 0x0506,
    server_error_busy = 0x0507,
};

enum class IppDelimiterTag : std::uint8_t {
    operation_attributes = 0x01,
    job_attributes = 0x02,
    end_of_attributes = 0x03,
    printer_attributes = 0x04,
    unsupported_attributes = 0x05,
    subscription_attributes = 0x06,
    event_notification_attributes = 0x07,
    resource_attributes = 0x08,
    document_attributes = 0x09,
};

enum class IppValueTag : std::uint8_t {
    unsupported = 0x10,
    default_value = 0x11,
    unknown = 0x12,
    no_value = 0x13,
    not_settable = 0x15,
    delete_attribute = 0x16,
    admin_define = 0x17,
    integer = 0x21,
    boolean = 0x22,
    enum_value = 0x23,
    octet_string = 0x30,
    date_time = 0x31,
    resolution = 0x32,
    range_of_integer = 0x33,
    begin_collection = 0x34,
    text_with_language = 0x35,
    name_with_language = 0x36,
    end_collection = 0x37,
    text_without_language = 0x41,
    name_without_language = 0x42,
    keyword = 0x44,
    uri = 0x45,
    uri_scheme = 0x46,
    charset = 0x47,
    natural_language = 0x48,
    mime_media_type = 0x49,
    member_attribute_name = 0x4A,
};

struct ByteView {
    const std::uint8_t* data{nullptr};
    std::size_t size{0};
};

struct IppOutOfBand {};

struct IppResolution {
    std::int32_t x{0};
    std::int32_t y{0};
    std::uint8_t units{3};
};

struct IppRange {
    std::int32_t lower{0};
    std::int32_t upper{0};
};

struct IppDateTime {
    std::array<std::uint8_t, 11> bytes{};
};

struct IppLocalizedString {
    std::string language;
    std::string text;
};

struct IppCollection;

using IppValueData = std::variant<
    IppOutOfBand,
    std::int32_t,
    bool,
    std::vector<std::uint8_t>,
    std::string,
    IppResolution,
    IppRange,
    IppDateTime,
    IppLocalizedString,
    std::shared_ptr<IppCollection>>;

struct IppValue {
    IppValueTag tag{IppValueTag::no_value};
    IppValueData data{IppOutOfBand{}};
};

struct IppAttribute {
    std::string name;
    std::vector<IppValue> values;
};

struct IppCollection {
    std::vector<IppAttribute> members;
};

struct IppGroup {
    IppDelimiterTag tag{IppDelimiterTag::operation_attributes};
    std::vector<IppAttribute> attributes;
};

struct IppMessage {
    std::uint8_t major{2};
    std::uint8_t minor{0};
    std::uint16_t code{0};
    std::uint32_t request_id{1};
    std::vector<IppGroup> groups;
};

struct IppNeedMoreData {};

struct IppParseError {
    std::size_t offset{0};
    std::string reason;
};

struct IppParseSuccess {
    IppMessage message;
    std::size_t consumed{0};
};

using IppParseResult =
    std::variant<IppNeedMoreData, IppParseError, IppParseSuccess>;

[[nodiscard]] IppParseResult parse_ipp_prefix(ByteView bytes);
[[nodiscard]] std::vector<std::uint8_t> serialize_ipp(
    const IppMessage& message);

}  // namespace airspool
