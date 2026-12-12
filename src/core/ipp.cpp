#include <airspool/ipp.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace airspool {
namespace {

constexpr std::size_t kMaximumAttributeBytes = 1024 * 1024;
constexpr std::size_t kMaximumValues = 4096;
constexpr unsigned kMaximumCollectionDepth = 8;

struct NeedMore {};

class ParseFailure final : public std::runtime_error {
public:
    ParseFailure(std::size_t offset, const std::string& reason)
        : std::runtime_error(reason), offset_(offset) {}
    std::size_t offset() const noexcept { return offset_; }

private:
    std::size_t offset_;
};

class Reader final {
public:
    explicit Reader(ByteView bytes) : bytes_(bytes) {}

    std::size_t position() const noexcept { return position_; }

    std::uint8_t peek_u8() const {
        require(1);
        return bytes_.data[position_];
    }

    std::uint8_t read_u8() {
        require(1);
        return bytes_.data[position_++];
    }

    std::uint16_t read_u16() {
        require(2);
        const std::uint16_t value =
            static_cast<std::uint16_t>(bytes_.data[position_]) << 8U |
            static_cast<std::uint16_t>(bytes_.data[position_ + 1]);
        position_ += 2;
        return value;
    }

    std::uint32_t read_u32() {
        require(4);
        const std::uint32_t value =
            static_cast<std::uint32_t>(bytes_.data[position_]) << 24U |
            static_cast<std::uint32_t>(bytes_.data[position_ + 1]) << 16U |
            static_cast<std::uint32_t>(bytes_.data[position_ + 2]) << 8U |
            static_cast<std::uint32_t>(bytes_.data[position_ + 3]);
        position_ += 4;
        return value;
    }

    std::vector<std::uint8_t> read_bytes(std::size_t size) {
        require(size);
        std::vector<std::uint8_t> result(
            bytes_.data + position_, bytes_.data + position_ + size);
        position_ += size;
        return result;
    }

private:
    void require(std::size_t size) const {
        if (size > bytes_.size || position_ > bytes_.size - size) {
            throw NeedMore{};
        }
    }

    ByteView bytes_;
    std::size_t position_{0};
};

bool valid_utf8(const std::vector<std::uint8_t>& value) {
    std::size_t index = 0;
    while (index < value.size()) {
        const std::uint8_t first = value[index++];
        if (first <= 0x7F) {
            continue;
        }
        unsigned remaining = 0;
        std::uint32_t codepoint = 0;
        if ((first & 0xE0U) == 0xC0U) {
            remaining = 1;
            codepoint = first & 0x1FU;
            if (codepoint < 2) {
                return false;
            }
        } else if ((first & 0xF0U) == 0xE0U) {
            remaining = 2;
            codepoint = first & 0x0FU;
        } else if ((first & 0xF8U) == 0xF0U) {
            remaining = 3;
            codepoint = first & 0x07U;
        } else {
            return false;
        }
        if (index + remaining > value.size()) {
            return false;
        }
        for (unsigned offset = 0; offset < remaining; ++offset) {
            const std::uint8_t continuation = value[index++];
            if ((continuation & 0xC0U) != 0x80U) {
                return false;
            }
            codepoint = (codepoint << 6U) | (continuation & 0x3FU);
        }
        if ((remaining == 2 && codepoint < 0x800U) ||
            (remaining == 3 && codepoint < 0x10000U) ||
            codepoint > 0x10FFFFU ||
            (codepoint >= 0xD800U && codepoint <= 0xDFFFU)) {
            return false;
        }
    }
    return true;
}

bool is_delimiter(std::uint8_t tag) {
    return tag >= 0x01 && tag <= 0x09;
}

bool is_out_of_band(IppValueTag tag) {
    const std::uint8_t value = static_cast<std::uint8_t>(tag);
    return value >= 0x10 && value <= 0x17 && value != 0x14;
}

bool is_string_tag(IppValueTag tag) {
    switch (tag) {
        case IppValueTag::text_without_language:
        case IppValueTag::name_without_language:
        case IppValueTag::keyword:
        case IppValueTag::uri:
        case IppValueTag::uri_scheme:
        case IppValueTag::charset:
        case IppValueTag::natural_language:
        case IppValueTag::mime_media_type:
            return true;
        default:
            return false;
    }
}

bool valid_value_tag(std::uint8_t tag) {
    if ((tag >= 0x10 && tag <= 0x17 && tag != 0x14) ||
        tag == 0x21 || tag == 0x22 || tag == 0x23 ||
        (tag >= 0x30 && tag <= 0x37) ||
        tag == 0x41 || tag == 0x42 ||
        (tag >= 0x44 && tag <= 0x4A)) {
        return true;
    }
    return false;
}

std::int32_t signed_u32(const std::vector<std::uint8_t>& bytes) {
    const std::uint32_t value =
        static_cast<std::uint32_t>(bytes[0]) << 24U |
        static_cast<std::uint32_t>(bytes[1]) << 16U |
        static_cast<std::uint32_t>(bytes[2]) << 8U |
        static_cast<std::uint32_t>(bytes[3]);
    return static_cast<std::int32_t>(value);
}

std::shared_ptr<IppCollection> parse_collection(
    Reader& reader,
    unsigned depth,
    std::size_t& value_count);

IppValue parse_value(
    Reader& reader,
    IppValueTag tag,
    std::vector<std::uint8_t> bytes,
    unsigned depth,
    std::size_t& value_count) {
    if (++value_count > kMaximumValues) {
        throw ParseFailure(reader.position(), "too many IPP values");
    }
    IppValue value;
    value.tag = tag;
    if (is_out_of_band(tag)) {
        if (!bytes.empty()) {
            throw ParseFailure(reader.position(), "out-of-band value is not empty");
        }
        value.data = IppOutOfBand{};
        return value;
    }
    switch (tag) {
        case IppValueTag::integer:
        case IppValueTag::enum_value:
            if (bytes.size() != 4) {
                throw ParseFailure(reader.position(), "integer value length is not 4");
            }
            value.data = signed_u32(bytes);
            return value;
        case IppValueTag::boolean:
            if (bytes.size() != 1 || bytes[0] > 1) {
                throw ParseFailure(reader.position(), "invalid boolean value");
            }
            value.data = bytes[0] != 0;
            return value;
        case IppValueTag::octet_string:
            value.data = std::move(bytes);
            return value;
        case IppValueTag::date_time: {
            if (bytes.size() != 11) {
                throw ParseFailure(reader.position(), "date-time value length is not 11");
            }
            IppDateTime date;
            std::copy(bytes.begin(), bytes.end(), date.bytes.begin());
            value.data = date;
            return value;
        }
        case IppValueTag::resolution: {
            if (bytes.size() != 9 || (bytes[8] != 3 && bytes[8] != 4)) {
                throw ParseFailure(reader.position(), "invalid resolution value");
            }
            IppResolution resolution;
            resolution.x = signed_u32(
                std::vector<std::uint8_t>(bytes.begin(), bytes.begin() + 4));
            resolution.y = signed_u32(
                std::vector<std::uint8_t>(bytes.begin() + 4, bytes.begin() + 8));
            resolution.units = bytes[8];
            if (resolution.x <= 0 || resolution.y <= 0) {
                throw ParseFailure(reader.position(), "non-positive resolution");
            }
            value.data = resolution;
            return value;
        }
        case IppValueTag::range_of_integer: {
            if (bytes.size() != 8) {
                throw ParseFailure(reader.position(), "range value length is not 8");
            }
            IppRange range;
            range.lower = signed_u32(
                std::vector<std::uint8_t>(bytes.begin(), bytes.begin() + 4));
            range.upper = signed_u32(
                std::vector<std::uint8_t>(bytes.begin() + 4, bytes.end()));
            if (range.lower > range.upper) {
                throw ParseFailure(reader.position(), "reversed integer range");
            }
            value.data = range;
            return value;
        }
        case IppValueTag::begin_collection:
            if (!bytes.empty() || depth >= kMaximumCollectionDepth) {
                throw ParseFailure(reader.position(), "invalid collection start");
            }
            value.data = parse_collection(reader, depth + 1, value_count);
            return value;
        case IppValueTag::text_with_language:
        case IppValueTag::name_with_language: {
            if (bytes.size() < 4) {
                throw ParseFailure(reader.position(), "localized value is truncated");
            }
            const std::size_t language_size =
                static_cast<std::size_t>(bytes[0]) << 8U | bytes[1];
            if (language_size + 4 > bytes.size()) {
                throw ParseFailure(reader.position(), "localized language is truncated");
            }
            const std::size_t text_length_offset = 2 + language_size;
            const std::size_t text_size =
                static_cast<std::size_t>(bytes[text_length_offset]) << 8U |
                bytes[text_length_offset + 1];
            if (text_length_offset + 2 + text_size != bytes.size()) {
                throw ParseFailure(reader.position(), "localized text length mismatch");
            }
            const std::vector<std::uint8_t> language(
                bytes.begin() + 2, bytes.begin() + 2 + language_size);
            const std::vector<std::uint8_t> text(
                bytes.begin() + text_length_offset + 2, bytes.end());
            if (!valid_utf8(language) || !valid_utf8(text)) {
                throw ParseFailure(reader.position(), "localized value is not UTF-8");
            }
            value.data = IppLocalizedString{
                std::string(language.begin(), language.end()),
                std::string(text.begin(), text.end())};
            return value;
        }
        default:
            if (is_string_tag(tag)) {
                if (!valid_utf8(bytes)) {
                    throw ParseFailure(reader.position(), "character value is not UTF-8");
                }
                value.data = std::string(bytes.begin(), bytes.end());
                return value;
            }
            throw ParseFailure(reader.position(), "unsupported IPP value tag");
    }
}

struct Record {
    IppValueTag tag;
    std::vector<std::uint8_t> name;
    std::vector<std::uint8_t> value;
};

Record read_record(Reader& reader) {
    const std::size_t offset = reader.position();
    const std::uint8_t raw_tag = reader.read_u8();
    if (!valid_value_tag(raw_tag)) {
        throw ParseFailure(offset, "unknown IPP value tag");
    }
    Record record;
    record.tag = static_cast<IppValueTag>(raw_tag);
    record.name = reader.read_bytes(reader.read_u16());
    record.value = reader.read_bytes(reader.read_u16());
    if (reader.position() > kMaximumAttributeBytes) {
        throw ParseFailure(reader.position(), "IPP attributes exceed 1 MiB");
    }
    return record;
}

std::shared_ptr<IppCollection> parse_collection(
    Reader& reader,
    unsigned depth,
    std::size_t& value_count) {
    auto collection = std::make_shared<IppCollection>();
    while (true) {
        Record marker = read_record(reader);
        if (marker.tag == IppValueTag::end_collection) {
            if (!marker.name.empty() || !marker.value.empty()) {
                throw ParseFailure(reader.position(), "invalid collection end");
            }
            return collection;
        }
        if (marker.tag != IppValueTag::member_attribute_name ||
            !marker.name.empty() || marker.value.empty() ||
            !valid_utf8(marker.value)) {
            throw ParseFailure(reader.position(), "invalid collection member name");
        }
        IppAttribute member;
        member.name.assign(marker.value.begin(), marker.value.end());
        while (true) {
            const std::uint8_t next = reader.peek_u8();
            if (next == static_cast<std::uint8_t>(
                            IppValueTag::member_attribute_name) ||
                next == static_cast<std::uint8_t>(IppValueTag::end_collection)) {
                break;
            }
            Record value_record = read_record(reader);
            if (!value_record.name.empty()) {
                throw ParseFailure(
                    reader.position(), "collection value has a non-empty name");
            }
            member.values.push_back(parse_value(
                reader,
                value_record.tag,
                std::move(value_record.value),
                depth,
                value_count));
        }
        if (member.values.empty()) {
            throw ParseFailure(reader.position(), "collection member has no value");
        }
        collection->members.push_back(std::move(member));
    }
}

bool valid_delimiter_order(
    IppDelimiterTag tag,
    bool first,
    bool operation_seen) {
    if (first) {
        return tag == IppDelimiterTag::operation_attributes;
    }
    return tag != IppDelimiterTag::operation_attributes || !operation_seen;
}

void append_u8(std::vector<std::uint8_t>& output, std::uint8_t value) {
    output.push_back(value);
}

void append_u16(std::vector<std::uint8_t>& output, std::uint16_t value) {
    output.push_back(static_cast<std::uint8_t>(value >> 8U));
    output.push_back(static_cast<std::uint8_t>(value));
}

void append_u32(std::vector<std::uint8_t>& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>(value >> 24U));
    output.push_back(static_cast<std::uint8_t>(value >> 16U));
    output.push_back(static_cast<std::uint8_t>(value >> 8U));
    output.push_back(static_cast<std::uint8_t>(value));
}

void append_record(
    std::vector<std::uint8_t>& output,
    IppValueTag tag,
    const std::string& name,
    const std::vector<std::uint8_t>& value) {
    if (name.size() > std::numeric_limits<std::uint16_t>::max() ||
        value.size() > std::numeric_limits<std::uint16_t>::max()) {
        throw std::invalid_argument("IPP name/value exceeds 65535 bytes");
    }
    append_u8(output, static_cast<std::uint8_t>(tag));
    append_u16(output, static_cast<std::uint16_t>(name.size()));
    output.insert(output.end(), name.begin(), name.end());
    append_u16(output, static_cast<std::uint16_t>(value.size()));
    output.insert(output.end(), value.begin(), value.end());
}

std::vector<std::uint8_t> encode_value(const IppValue& value) {
    std::vector<std::uint8_t> result;
    if (is_out_of_band(value.tag)) {
        if (!std::holds_alternative<IppOutOfBand>(value.data)) {
            throw std::invalid_argument("IPP out-of-band type mismatch");
        }
        return result;
    }
    switch (value.tag) {
        case IppValueTag::integer:
        case IppValueTag::enum_value: {
            const auto* integer = std::get_if<std::int32_t>(&value.data);
            if (integer == nullptr) {
                throw std::invalid_argument("IPP integer type mismatch");
            }
            append_u32(result, static_cast<std::uint32_t>(*integer));
            return result;
        }
        case IppValueTag::boolean: {
            const auto* boolean = std::get_if<bool>(&value.data);
            if (boolean == nullptr) {
                throw std::invalid_argument("IPP boolean type mismatch");
            }
            result.push_back(*boolean ? 1 : 0);
            return result;
        }
        case IppValueTag::octet_string: {
            const auto* bytes =
                std::get_if<std::vector<std::uint8_t>>(&value.data);
            if (bytes == nullptr) {
                throw std::invalid_argument("IPP octet string type mismatch");
            }
            return *bytes;
        }
        case IppValueTag::date_time: {
            const auto* date = std::get_if<IppDateTime>(&value.data);
            if (date == nullptr) {
                throw std::invalid_argument("IPP date-time type mismatch");
            }
            result.assign(date->bytes.begin(), date->bytes.end());
            return result;
        }
        case IppValueTag::resolution: {
            const auto* resolution = std::get_if<IppResolution>(&value.data);
            if (resolution == nullptr || resolution->x <= 0 ||
                resolution->y <= 0 ||
                (resolution->units != 3 && resolution->units != 4)) {
                throw std::invalid_argument("IPP resolution type mismatch");
            }
            append_u32(result, static_cast<std::uint32_t>(resolution->x));
            append_u32(result, static_cast<std::uint32_t>(resolution->y));
            result.push_back(resolution->units);
            return result;
        }
        case IppValueTag::range_of_integer: {
            const auto* range = std::get_if<IppRange>(&value.data);
            if (range == nullptr || range->lower > range->upper) {
                throw std::invalid_argument("IPP range type mismatch");
            }
            append_u32(result, static_cast<std::uint32_t>(range->lower));
            append_u32(result, static_cast<std::uint32_t>(range->upper));
            return result;
        }
        case IppValueTag::text_with_language:
        case IppValueTag::name_with_language: {
            const auto* localized =
                std::get_if<IppLocalizedString>(&value.data);
            if (localized == nullptr || localized->language.size() > 65535 ||
                localized->text.size() > 65535) {
                throw std::invalid_argument("IPP localized type mismatch");
            }
            const std::vector<std::uint8_t> language(
                localized->language.begin(), localized->language.end());
            const std::vector<std::uint8_t> text(
                localized->text.begin(), localized->text.end());
            if (!valid_utf8(language) || !valid_utf8(text)) {
                throw std::invalid_argument("IPP localized value is not UTF-8");
            }
            append_u16(result, static_cast<std::uint16_t>(language.size()));
            result.insert(result.end(), language.begin(), language.end());
            append_u16(result, static_cast<std::uint16_t>(text.size()));
            result.insert(result.end(), text.begin(), text.end());
            return result;
        }
        case IppValueTag::begin_collection:
            if (!std::holds_alternative<std::shared_ptr<IppCollection>>(
                    value.data)) {
                throw std::invalid_argument("IPP collection type mismatch");
            }
            return result;
        default:
            if (is_string_tag(value.tag)) {
                const auto* text = std::get_if<std::string>(&value.data);
                if (text == nullptr) {
                    throw std::invalid_argument("IPP string type mismatch");
                }
                result.assign(text->begin(), text->end());
                if (!valid_utf8(result)) {
                    throw std::invalid_argument("IPP string is not UTF-8");
                }
                return result;
            }
            throw std::invalid_argument("unsupported IPP value tag");
    }
}

void serialize_collection(
    std::vector<std::uint8_t>& output,
    const IppCollection& collection,
    unsigned depth,
    std::size_t& value_count);

void serialize_value_record(
    std::vector<std::uint8_t>& output,
    const IppValue& value,
    const std::string& name,
    unsigned depth,
    std::size_t& value_count) {
    if (++value_count > kMaximumValues) {
        throw std::invalid_argument("too many IPP values");
    }
    const std::vector<std::uint8_t> encoded = encode_value(value);
    append_record(output, value.tag, name, encoded);
    if (value.tag == IppValueTag::begin_collection) {
        if (depth >= kMaximumCollectionDepth) {
            throw std::invalid_argument("IPP collection nesting is too deep");
        }
        const auto& pointer =
            std::get<std::shared_ptr<IppCollection>>(value.data);
        if (!pointer) {
            throw std::invalid_argument("null IPP collection");
        }
        serialize_collection(output, *pointer, depth + 1, value_count);
    }
}

void serialize_collection(
    std::vector<std::uint8_t>& output,
    const IppCollection& collection,
    unsigned depth,
    std::size_t& value_count) {
    for (const IppAttribute& member : collection.members) {
        if (member.name.empty() || member.values.empty()) {
            throw std::invalid_argument("invalid IPP collection member");
        }
        append_record(
            output,
            IppValueTag::member_attribute_name,
            {},
            std::vector<std::uint8_t>(member.name.begin(), member.name.end()));
        for (const IppValue& value : member.values) {
            serialize_value_record(output, value, {}, depth, value_count);
        }
    }
    append_record(output, IppValueTag::end_collection, {}, {});
}

}  // namespace

IppParseResult parse_ipp_prefix(ByteView bytes) {
    try {
        Reader reader(bytes);
        IppMessage message;
        message.major = reader.read_u8();
        message.minor = reader.read_u8();
        if (!((message.major == 1 && message.minor == 1) ||
              (message.major == 2 && message.minor == 0))) {
            throw ParseFailure(0, "unsupported IPP version");
        }
        message.code = reader.read_u16();
        message.request_id = reader.read_u32();

        bool first_group = true;
        bool operation_seen = false;
        std::size_t value_count = 0;
        IppGroup* group = nullptr;
        IppAttribute* attribute = nullptr;
        for (;;) {
            if (reader.position() > kMaximumAttributeBytes) {
                throw ParseFailure(reader.position(), "IPP attributes exceed 1 MiB");
            }
            const std::uint8_t next = reader.peek_u8();
            if (is_delimiter(next)) {
                const auto delimiter =
                    static_cast<IppDelimiterTag>(reader.read_u8());
                if (delimiter == IppDelimiterTag::end_of_attributes) {
                    if (first_group) {
                        throw ParseFailure(
                            reader.position() - 1, "IPP message has no groups");
                    }
                    return IppParseSuccess{std::move(message), reader.position()};
                }
                if (!valid_delimiter_order(
                        delimiter, first_group, operation_seen)) {
                    throw ParseFailure(
                        reader.position() - 1, "invalid IPP group ordering");
                }
                if (delimiter == IppDelimiterTag::operation_attributes) {
                    operation_seen = true;
                }
                message.groups.push_back({delimiter, {}});
                group = &message.groups.back();
                attribute = nullptr;
                first_group = false;
                continue;
            }
            if (group == nullptr) {
                throw ParseFailure(reader.position(), "value appears before group");
            }
            Record record = read_record(reader);
            if (record.tag == IppValueTag::member_attribute_name ||
                record.tag == IppValueTag::end_collection) {
                throw ParseFailure(reader.position(), "collection marker at top level");
            }
            if (!record.name.empty()) {
                if (!valid_utf8(record.name)) {
                    throw ParseFailure(reader.position(), "attribute name is not UTF-8");
                }
                group->attributes.push_back({
                    std::string(record.name.begin(), record.name.end()), {}});
                attribute = &group->attributes.back();
            } else if (attribute == nullptr) {
                throw ParseFailure(
                    reader.position(), "first attribute name is empty");
            } else if (!attribute->values.empty() &&
                       attribute->values.front().tag != record.tag) {
                throw ParseFailure(
                    reader.position(), "continuation value tag mismatch");
            }
            attribute->values.push_back(parse_value(
                reader,
                record.tag,
                std::move(record.value),
                0,
                value_count));
        }
    } catch (const NeedMore&) {
        return IppNeedMoreData{};
    } catch (const ParseFailure& error) {
        return IppParseError{error.offset(), error.what()};
    } catch (const std::exception& error) {
        return IppParseError{0, error.what()};
    }
}

std::vector<std::uint8_t> serialize_ipp(const IppMessage& message) {
    if (!((message.major == 1 && message.minor == 1) ||
          (message.major == 2 && message.minor == 0)) ||
        message.groups.empty() ||
        message.groups.front().tag != IppDelimiterTag::operation_attributes) {
        throw std::invalid_argument("invalid IPP message header/groups");
    }

    std::vector<std::uint8_t> output;
    output.reserve(1024);
    append_u8(output, message.major);
    append_u8(output, message.minor);
    append_u16(output, message.code);
    append_u32(output, message.request_id);

    bool operation_seen = false;
    std::size_t value_count = 0;
    for (std::size_t group_index = 0; group_index < message.groups.size();
         ++group_index) {
        const IppGroup& group = message.groups[group_index];
        if (!valid_delimiter_order(
                group.tag, group_index == 0, operation_seen) ||
            group.tag == IppDelimiterTag::end_of_attributes) {
            throw std::invalid_argument("invalid IPP group ordering");
        }
        if (group.tag == IppDelimiterTag::operation_attributes) {
            operation_seen = true;
        }
        append_u8(output, static_cast<std::uint8_t>(group.tag));
        for (const IppAttribute& attribute : group.attributes) {
            if (attribute.name.empty() || attribute.values.empty()) {
                throw std::invalid_argument("invalid IPP attribute");
            }
            const std::vector<std::uint8_t> name_bytes(
                attribute.name.begin(), attribute.name.end());
            if (!valid_utf8(name_bytes)) {
                throw std::invalid_argument("IPP attribute name is not UTF-8");
            }
            for (std::size_t value_index = 0;
                 value_index < attribute.values.size();
                 ++value_index) {
                if (value_index > 0 &&
                    attribute.values[value_index].tag !=
                        attribute.values.front().tag) {
                    throw std::invalid_argument("IPP continuation tag mismatch");
                }
                serialize_value_record(
                    output,
                    attribute.values[value_index],
                    value_index == 0 ? attribute.name : std::string{},
                    0,
                    value_count);
            }
        }
    }
    append_u8(output, static_cast<std::uint8_t>(
                          IppDelimiterTag::end_of_attributes));
    if (output.size() > kMaximumAttributeBytes) {
        throw std::invalid_argument("IPP attributes exceed 1 MiB");
    }
    return output;
}

}  // namespace airspool
