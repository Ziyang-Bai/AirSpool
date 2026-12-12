#include <airspool/ipp.hpp>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace {

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

airspool::IppValue text_value(
    airspool::IppValueTag tag,
    const std::string& text) {
    return airspool::IppValue{tag, text};
}

}  // namespace

int main() {
    using namespace airspool;

    IppMessage request;
    request.code = static_cast<std::uint16_t>(
        IppOperation::get_printer_attributes);
    request.request_id = 0x01020304;
    IppGroup operation;
    operation.tag = IppDelimiterTag::operation_attributes;
    operation.attributes.push_back({
        "attributes-charset",
        {text_value(IppValueTag::charset, "utf-8")}});
    operation.attributes.push_back({
        "attributes-natural-language",
        {text_value(IppValueTag::natural_language, "en")}});
    operation.attributes.push_back({
        "printer-uri",
        {text_value(
            IppValueTag::uri, "ipp://localhost:631/printers/test")}});
    request.groups.push_back(operation);

    const std::vector<std::uint8_t> encoded = serialize_ipp(request);
    const IppParseResult parsed =
        parse_ipp_prefix(ByteView{encoded.data(), encoded.size()});
    const auto* success = std::get_if<IppParseSuccess>(&parsed);
    if (success == nullptr || success->consumed != encoded.size() ||
        success->message.code != request.code ||
        success->message.request_id != request.request_id ||
        success->message.groups.size() != 1 ||
        success->message.groups[0].attributes.size() != 3) {
        return fail("basic IPP round-trip failed");
    }
    if (serialize_ipp(success->message) != encoded) {
        return fail("IPP serialization is not canonical");
    }

    std::vector<std::uint8_t> with_document = encoded;
    with_document.insert(with_document.end(), {0x25, 0x50, 0x44, 0x46});
    const auto document_result = parse_ipp_prefix(
        ByteView{with_document.data(), with_document.size()});
    const auto* document_success =
        std::get_if<IppParseSuccess>(&document_result);
    if (document_success == nullptr ||
        document_success->consumed != encoded.size()) {
        return fail("IPP document boundary was not preserved");
    }

    for (std::size_t size = 0; size < encoded.size(); ++size) {
        const IppParseResult partial =
            parse_ipp_prefix(ByteView{encoded.data(), size});
        if (!std::holds_alternative<IppNeedMoreData>(partial)) {
            return fail("truncated valid message did not request more data");
        }
    }

    auto collection = std::make_shared<IppCollection>();
    collection->members.push_back({
        "x-dimension",
        {IppValue{IppValueTag::integer, std::int32_t{21000}}}});
    collection->members.push_back({
        "y-dimension",
        {IppValue{IppValueTag::integer, std::int32_t{29700}}}});

    IppMessage collection_message;
    collection_message.code = static_cast<std::uint16_t>(
        IppOperation::validate_job);
    collection_message.groups.push_back({
        IppDelimiterTag::operation_attributes,
        {{"media-col",
          {IppValue{IppValueTag::begin_collection, collection}}}}});
    const std::vector<std::uint8_t> collection_bytes =
        serialize_ipp(collection_message);
    const IppParseResult collection_result = parse_ipp_prefix(
        ByteView{collection_bytes.data(), collection_bytes.size()});
    const auto* collection_success =
        std::get_if<IppParseSuccess>(&collection_result);
    if (collection_success == nullptr) {
        return fail("collection parse failed");
    }
    const auto* collection_pointer =
        std::get_if<std::shared_ptr<IppCollection>>(
            &collection_success->message.groups[0]
                 .attributes[0]
                 .values[0]
                 .data);
    if (collection_pointer == nullptr || !*collection_pointer ||
        (*collection_pointer)->members.size() != 2) {
        return fail("collection members were not preserved");
    }

    IppMessage scalar_message;
    scalar_message.code = static_cast<std::uint16_t>(IppOperation::print_job);
    IppAttribute scalars;
    scalars.name = "test-values";
    scalars.values.push_back(
        IppValue{IppValueTag::integer, std::int32_t{-42}});
    scalar_message.groups.push_back(
        {IppDelimiterTag::operation_attributes, {scalars}});
    IppAttribute resolution;
    resolution.name = "printer-resolution";
    resolution.values.push_back(IppValue{
        IppValueTag::resolution, IppResolution{300, 600, 3}});
    scalar_message.groups.push_back(
        {IppDelimiterTag::job_attributes, {resolution}});
    const std::vector<std::uint8_t> scalar_bytes =
        serialize_ipp(scalar_message);
    if (!std::holds_alternative<IppParseSuccess>(parse_ipp_prefix(
            ByteView{scalar_bytes.data(), scalar_bytes.size()}))) {
        return fail("scalar type parse failed");
    }

    std::vector<std::uint8_t> invalid = encoded;
    invalid[9] = 0x7F;
    if (!std::holds_alternative<IppParseError>(parse_ipp_prefix(
            ByteView{invalid.data(), invalid.size()}))) {
        return fail("unknown value tag was accepted");
    }

    std::cout << "IPP codec contract passed.\n";
    return EXIT_SUCCESS;
}
