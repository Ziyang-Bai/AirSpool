#include <airspool/config.hpp>
#include <airspool/http.hpp>
#include <airspool/ipp.hpp>
#include <airspool/job.hpp>
#include <airspool/printer.hpp>
#include <airspool/runtime.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace {

class FakePrinterBackend final : public airspool::IPrinterBackend {
public:
    std::vector<airspool::PrinterInfo> enumerate() override {
        return {{L"Test Printer", L"Test Driver", L"PORT1", true}};
    }

    airspool::PrinterCapabilities capabilities(const std::wstring&) override {
        airspool::PrinterCapabilities result;
        result.media.push_back(
            {"na_letter_8.5x11in", 1, 2159, 2794});
        result.media.push_back(
            {"iso_a4_210x297mm", 9, 2100, 2970});
        result.resolutions.push_back({600, 600});
        result.resolutions.push_back({300, 300});
        result.default_media_keyword = "iso_a4_210x297mm";
        result.max_copies = 9;
        result.default_resolution = airspool::Resolution{300, 300};
        result.consumables.push_back(
            {"Black toner", "toner", "#000000", 73});
        result.supports_color = true;
        result.supports_duplex = true;
        result.reasons.push_back(airspool::PrinterStatusReason::none);
        return result;
    }
};

void send_all(SOCKET socket, const std::vector<std::uint8_t>& data) {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const int sent = send(
            socket,
            reinterpret_cast<const char*>(data.data() + offset),
            static_cast<int>(data.size() - offset),
            0);
        if (sent <= 0) {
            throw std::runtime_error("send failed");
        }
        offset += static_cast<std::size_t>(sent);
    }
}

std::vector<std::uint8_t> request(
    std::uint16_t port,
    const std::string& path,
    const std::vector<std::uint8_t>& body) {
    SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    InetPtonA(AF_INET, "127.0.0.1", &address.sin_addr);
    if (connect(
            socket,
            reinterpret_cast<const sockaddr*>(&address),
            sizeof(address)) == SOCKET_ERROR) {
        closesocket(socket);
        throw std::runtime_error("connect failed");
    }
    const std::string head =
        "POST " + path + " HTTP/1.1\r\nHost: localhost:" +
        std::to_string(port) +
        "\r\nContent-Type: application/ipp\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\n\r\n";
    std::vector<std::uint8_t> wire(head.begin(), head.end());
    wire.insert(wire.end(), body.begin(), body.end());
    send_all(socket, wire);
    shutdown(socket, SD_SEND);
    std::vector<std::uint8_t> response;
    std::array<std::uint8_t, 4096> buffer{};
    for (;;) {
        const int amount = recv(
            socket,
            reinterpret_cast<char*>(buffer.data()),
            static_cast<int>(buffer.size()),
            0);
        if (amount <= 0) {
            break;
        }
        response.insert(response.end(), buffer.begin(), buffer.begin() + amount);
    }
    closesocket(socket);
    return response;
}

airspool::IppMessage base_request(airspool::IppOperation operation) {
    using namespace airspool;
    IppMessage request;
    request.code = static_cast<std::uint16_t>(operation);
    request.request_id = 77;
    request.groups.push_back({
        IppDelimiterTag::operation_attributes,
        {
            {"attributes-charset",
             {IppValue{IppValueTag::charset, std::string("utf-8")}}},
            {"attributes-natural-language",
             {IppValue{
                 IppValueTag::natural_language, std::string("en")}}},
            {"printer-uri",
             {IppValue{
                 IppValueTag::uri,
                 std::string("ipp://localhost/printers/test-printer")}}},
        }});
    return request;
}

std::vector<std::uint8_t> ipp_body(
    const std::vector<std::uint8_t>& response) {
    const std::string marker = "\r\n\r\n";
    const auto position = std::search(
        response.begin(),
        response.end(),
        marker.begin(),
        marker.end());
    if (position == response.end()) {
        throw std::runtime_error("HTTP response has no header terminator");
    }
    return std::vector<std::uint8_t>(position + marker.size(), response.end());
}

bool has_attribute(
    const airspool::IppMessage& message,
    const std::string& name) {
    for (const auto& group : message.groups) {
        for (const auto& attribute : group.attributes) {
            if (attribute.name == name) {
                return true;
            }
        }
    }

    return false;
}

bool has_string_value(
    const airspool::IppMessage& message,
    const std::string& name,
    const std::string& expected) {
    for (const auto& group : message.groups) {
        for (const auto& attribute : group.attributes) {
            if (attribute.name != name ||
                attribute.values.empty()) {
                continue;
            }
            const auto* value = std::get_if<std::string>(
                &attribute.values.front().data);
            return value != nullptr && *value == expected;
        }
    }
    return false;
}

bool has_resolution_value(
    const airspool::IppMessage& message,
    const std::string& name,
    std::int32_t x,
    std::int32_t y) {
    for (const auto& group : message.groups) {
        for (const auto& attribute : group.attributes) {
            if (attribute.name != name ||
                attribute.values.empty()) {
                continue;
            }
            const auto* value =
                std::get_if<airspool::IppResolution>(
                    &attribute.values.front().data);
            return value != nullptr &&
                value->x == x && value->y == y;
        }
    }
    return false;
}

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

}  // namespace

int main() {
    wchar_t temporary_path[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temporary_path);
    const std::wstring data_root = std::wstring(temporary_path) +
        L"AirSpoolVirtualPrinterTest-" +
        std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(data_root.c_str(), nullptr);

    WSADATA data{};
    WSAStartup(MAKEWORD(2, 2), &data);
    try {
        FakePrinterBackend backend;
        airspool::AppConfig config;
        config.listen_port = 0;
        config.printers.push_back({
            L"Test Printer",
            "test-printer",
            "11111111-1111-1111-1111-111111111111",
            true});
        airspool::Runtime runtime;
        runtime.start(config, backend, data_root);

        airspool::IppMessage get = base_request(
            airspool::IppOperation::get_printer_attributes);
        get.groups[0].attributes.push_back({
            "requested-attributes",
            {
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("printer-name")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("printer-uuid")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("media-supported")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("media-default")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("sides-supported")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("media-col-supported")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("compression-supported")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("pdl-override-supported")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("printer-location")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("printer-more-info")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("printer-up-time")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("finishings-default")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("finishings-supported")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("output-bin-default")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("output-bin-supported")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("print-quality-default")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("print-quality-supported")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("pages-per-minute")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("marker-names")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("marker-types")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("marker-colors")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("marker-levels")},
                airspool::IppValue{
                    airspool::IppValueTag::keyword,
                    std::string("printer-resolution-default")},
            }});
        const std::vector<std::uint8_t> get_response = request(
            runtime.port(),
            "/printers/test-printer",
            airspool::serialize_ipp(get));
        const std::vector<std::uint8_t> get_body = ipp_body(get_response);
        const auto parsed_get = airspool::parse_ipp_prefix(
            {get_body.data(), get_body.size()});
        const auto* get_success =
            std::get_if<airspool::IppParseSuccess>(&parsed_get);
        if (get_success == nullptr || get_success->message.code != 0 ||
            !has_attribute(get_success->message, "printer-name") ||
            !has_attribute(get_success->message, "printer-uuid") ||
            !has_attribute(get_success->message, "media-supported") ||
            !has_string_value(
                get_success->message,
                "media-default",
                "iso_a4_210x297mm") ||
            !has_resolution_value(
                get_success->message,
                "printer-resolution-default",
                300,
                300) ||
            !has_attribute(get_success->message, "sides-supported") ||
            !has_attribute(
                get_success->message,
                "media-col-supported") ||
            !has_attribute(get_success->message, "compression-supported") ||
            !has_attribute(
                get_success->message,
                "pdl-override-supported") ||
            !has_attribute(get_success->message, "printer-location") ||
            !has_attribute(get_success->message, "printer-more-info") ||
            !has_attribute(get_success->message, "printer-up-time") ||
            !has_attribute(get_success->message, "finishings-default") ||
            !has_attribute(get_success->message, "finishings-supported") ||
            !has_attribute(get_success->message, "output-bin-default") ||
            !has_attribute(get_success->message, "output-bin-supported") ||
            !has_attribute(get_success->message, "print-quality-default") ||
            !has_attribute(get_success->message, "print-quality-supported") ||
            !has_attribute(get_success->message, "pages-per-minute") ||
            !has_string_value(
                get_success->message,
                "marker-names",
                "Black toner") ||
            !has_string_value(
                get_success->message,
                "marker-types",
                "toner") ||
            !has_string_value(
                get_success->message,
                "marker-colors",
                "#000000") ||
            !has_attribute(
                get_success->message,
                "marker-levels") ||
            has_attribute(get_success->message, "copies-supported")) {
            return fail("Get-Printer-Attributes response is incorrect");
        }

        airspool::IppMessage printer_description = base_request(
            airspool::IppOperation::get_printer_attributes);
        printer_description.groups[0].attributes.push_back({
            "requested-attributes",
            {airspool::IppValue{
                airspool::IppValueTag::keyword,
                std::string("printer-description")}}});
        const auto printer_description_wire = request(
            runtime.port(),
            "/printers/test-printer",
            airspool::serialize_ipp(printer_description));
        const auto printer_description_body =
            ipp_body(printer_description_wire);
        const auto printer_description_result =
            airspool::parse_ipp_prefix(
                {printer_description_body.data(),
                 printer_description_body.size()});
        const auto* printer_description_success =
            std::get_if<airspool::IppParseSuccess>(
                &printer_description_result);
        if (printer_description_success == nullptr ||
            printer_description_success->message.code != 0 ||
            !has_attribute(
                printer_description_success->message,
                "printer-name") ||
            !has_attribute(
                printer_description_success->message,
                "document-format-supported") ||
            has_attribute(
                printer_description_success->message,
                "copies-default")) {
            return fail(
                "printer-description requested group is incorrect");
        }


        airspool::IppMessage bad_request_id = get;
        bad_request_id.request_id = 0;
        const auto bad_id_wire = request(
            runtime.port(),
            "/printers/test-printer",
            airspool::serialize_ipp(bad_request_id));
        const auto bad_id_body = ipp_body(bad_id_wire);
        const auto bad_id_result = airspool::parse_ipp_prefix(
            {bad_id_body.data(), bad_id_body.size()});
        const auto* bad_id_success =
            std::get_if<airspool::IppParseSuccess>(&bad_id_result);
        if (bad_id_success == nullptr ||
            bad_id_success->message.code != static_cast<std::uint16_t>(
                airspool::IppStatus::client_error_bad_request) ||
            has_attribute(bad_id_success->message, "printer-uri-supported")) {
            return fail("request-id 0 was not rejected");
        }

        const std::vector<std::uint8_t> no_groups = {
            1, 1, 0, 11, 0, 0, 0, 1, 3};
        const auto no_groups_wire = request(
            runtime.port(),
            "/printers/test-printer",
            no_groups);
        const auto no_groups_body = ipp_body(no_groups_wire);
        const auto no_groups_result = airspool::parse_ipp_prefix(
            {no_groups_body.data(), no_groups_body.size()});
        const auto* no_groups_success =
            std::get_if<airspool::IppParseSuccess>(&no_groups_result);
        if (no_groups_success == nullptr ||
            no_groups_success->message.major != 1 ||
            no_groups_success->message.minor != 1 ||
            no_groups_success->message.code != static_cast<std::uint16_t>(
                airspool::IppStatus::client_error_bad_request)) {
            return fail("malformed IPP response did not preserve version");
        }

        airspool::IppMessage missing_language = get;
        missing_language.groups[0].attributes.erase(
            missing_language.groups[0].attributes.begin() + 1);
        const auto missing_language_wire = request(
            runtime.port(),
            "/printers/test-printer",
            airspool::serialize_ipp(missing_language));
        const auto missing_language_body = ipp_body(missing_language_wire);
        const auto missing_language_result = airspool::parse_ipp_prefix(
            {missing_language_body.data(), missing_language_body.size()});
        const auto* missing_language_success =
            std::get_if<airspool::IppParseSuccess>(
                &missing_language_result);
        if (missing_language_success == nullptr ||
            missing_language_success->message.code !=
                static_cast<std::uint16_t>(
                    airspool::IppStatus::client_error_bad_request) ||
            has_attribute(
                missing_language_success->message,
                "printer-uri-supported")) {
            return fail("missing required operation attribute was accepted");
        }

        airspool::IppMessage missing_printer_uri = get;
        auto& operation_attributes =
            missing_printer_uri.groups[0].attributes;
        operation_attributes.erase(std::remove_if(
            operation_attributes.begin(),
            operation_attributes.end(),
            [](const airspool::IppAttribute& attribute) {
                return attribute.name == "printer-uri";
            }),
            operation_attributes.end());
        const auto missing_uri_wire = request(
            runtime.port(),
            "/printers/test-printer",
            airspool::serialize_ipp(missing_printer_uri));
        const auto missing_uri_body = ipp_body(missing_uri_wire);
        const auto missing_uri_result = airspool::parse_ipp_prefix(
            {missing_uri_body.data(), missing_uri_body.size()});
        const auto* missing_uri_success =
            std::get_if<airspool::IppParseSuccess>(&missing_uri_result);
        if (missing_uri_success == nullptr ||
            missing_uri_success->message.code !=
                static_cast<std::uint16_t>(
                    airspool::IppStatus::client_error_bad_request) ||
            has_attribute(
                missing_uri_success->message,
                "printer-uri-supported")) {
            return fail("missing printer-uri was accepted");
        }

        std::vector<std::uint8_t> unsupported_version =
            airspool::serialize_ipp(get);
        unsupported_version[0] = 0;
        unsupported_version[1] = 0;
        const auto unsupported_version_wire = request(
            runtime.port(),
            "/printers/test-printer",
            unsupported_version);
        const auto unsupported_version_body =
            ipp_body(unsupported_version_wire);
        const auto unsupported_version_result = airspool::parse_ipp_prefix(
            {unsupported_version_body.data(),
             unsupported_version_body.size()});
        const auto* unsupported_version_success =
            std::get_if<airspool::IppParseSuccess>(
                &unsupported_version_result);
        if (unsupported_version_success == nullptr ||
            unsupported_version_success->message.major != 1 ||
            unsupported_version_success->message.minor != 1 ||
            unsupported_version_success->message.code !=
                static_cast<std::uint16_t>(
                    airspool::IppStatus::
                        server_error_version_not_supported)) {
            return fail("unsupported IPP version response is incorrect");
        }

        airspool::IppMessage validate = base_request(
            airspool::IppOperation::validate_job);
        validate.groups.push_back({
            airspool::IppDelimiterTag::job_attributes,
            {{"copies",
              {airspool::IppValue{
                  airspool::IppValueTag::integer,
                  std::int32_t{10}}}}}});
        const auto validate_wire = request(
            runtime.port(),
            "/printers/test-printer",
            airspool::serialize_ipp(validate));
        const auto validate_body = ipp_body(validate_wire);
        const auto validate_result = airspool::parse_ipp_prefix(
            {validate_body.data(), validate_body.size()});
        const auto* validate_success =
            std::get_if<airspool::IppParseSuccess>(&validate_result);
        if (validate_success == nullptr ||
            validate_success->message.code != static_cast<std::uint16_t>(
                airspool::IppStatus::successful_ok_ignored_or_substituted_attributes) ||
            !has_attribute(validate_success->message, "copies")) {
            return fail("Validate-Job unsupported value response is incorrect");
        }

        airspool::IppMessage print = base_request(
            airspool::IppOperation::print_job);
        print.groups[0].attributes.push_back({
            "document-format",
            {airspool::IppValue{
                airspool::IppValueTag::mime_media_type,
                std::string("application/pdf")}}});
        print.groups.push_back({
            airspool::IppDelimiterTag::job_attributes,
            {
                {"media",
                 {airspool::IppValue{
                     airspool::IppValueTag::keyword,
                     std::string("iso_a4_210x297mm")}}},
                {"copies",
                 {airspool::IppValue{
                     airspool::IppValueTag::integer,
                     std::int32_t{2}}}},
                {"orientation-requested",
                 {airspool::IppValue{
                     airspool::IppValueTag::enum_value,
                     std::int32_t{4}}}},
                {"print-color-mode",
                 {airspool::IppValue{
                     airspool::IppValueTag::keyword,
                     std::string("monochrome")}}},
                {"sides",
                 {airspool::IppValue{
                     airspool::IppValueTag::keyword,
                     std::string("two-sided-long-edge")}}},
                {"printer-resolution",
                 {airspool::IppValue{
                     airspool::IppValueTag::resolution,
                     airspool::IppResolution{300, 300, 3}}}},
            }});
        std::vector<std::uint8_t> print_request =
            airspool::serialize_ipp(print);
        constexpr char pdf[] = "%PDF-1.4\n";
        print_request.insert(print_request.end(), pdf, pdf + sizeof(pdf) - 1);
        const auto print_wire = request(
            runtime.port(),
            "/printers/test-printer",
            print_request);
        const auto print_body = ipp_body(print_wire);
        const auto print_result = airspool::parse_ipp_prefix(
            {print_body.data(), print_body.size()});
        const auto* print_success =
            std::get_if<airspool::IppParseSuccess>(&print_result);
        if (print_success == nullptr ||
            print_success->message.code != static_cast<std::uint16_t>(
                airspool::IppStatus::successful_ok)) {
            return fail("Print-Job intake did not accept the document");
        }
        for (int attempt = 0; attempt < 40; ++attempt) {
            if (GetFileAttributesW(
                    (data_root + L"\\spool\\1.job").c_str()) ==
                INVALID_FILE_ATTRIBUTES) {
                break;
            }
            Sleep(50);
        }

        airspool::IppMessage get_job = base_request(
            airspool::IppOperation::get_job_attributes);
        get_job.groups[0].attributes.push_back({
            "job-id",
            {airspool::IppValue{
                airspool::IppValueTag::integer,
                std::int32_t{1}}}});
        const auto get_job_wire = request(
            runtime.port(),
            "/printers/test-printer/jobs/1",
            airspool::serialize_ipp(get_job));
        const auto get_job_body = ipp_body(get_job_wire);
        const auto get_job_result = airspool::parse_ipp_prefix(
            {get_job_body.data(), get_job_body.size()});
        const auto* get_job_success =
            std::get_if<airspool::IppParseSuccess>(&get_job_result);
        if (get_job_success == nullptr ||
            get_job_success->message.code != 0 ||
            !has_attribute(get_job_success->message, "job-state")) {
            return fail("Get-Job-Attributes did not return the retained job");
        }

        airspool::IppMessage get_jobs = base_request(
            airspool::IppOperation::get_jobs);
        get_jobs.groups[0].attributes.push_back({
            "which-jobs",
            {airspool::IppValue{
                airspool::IppValueTag::keyword,
                std::string("completed")}}});
        const auto get_jobs_wire = request(
            runtime.port(),
            "/printers/test-printer",
            airspool::serialize_ipp(get_jobs));
        const auto get_jobs_body = ipp_body(get_jobs_wire);
        const auto get_jobs_result = airspool::parse_ipp_prefix(
            {get_jobs_body.data(), get_jobs_body.size()});
        const auto* get_jobs_success =
            std::get_if<airspool::IppParseSuccess>(&get_jobs_result);
        if (get_jobs_success == nullptr ||
            get_jobs_success->message.code != 0 ||
            !has_attribute(get_jobs_success->message, "job-id") ||
            !has_attribute(get_jobs_success->message, "job-uri") ||
            has_attribute(get_jobs_success->message, "job-state")) {
            return fail("Get-Jobs did not return completed history");
        }

        airspool::IppMessage cancel = base_request(
            airspool::IppOperation::cancel_job);
        cancel.groups[0].attributes.push_back({
            "job-id",
            {airspool::IppValue{
                airspool::IppValueTag::integer,
                std::int32_t{1}}}});
        const auto cancel_wire = request(
            runtime.port(),
            "/printers/test-printer/jobs/1",
            airspool::serialize_ipp(cancel));
        const auto cancel_body = ipp_body(cancel_wire);
        const auto cancel_result = airspool::parse_ipp_prefix(
            {cancel_body.data(), cancel_body.size()});
        const auto* cancel_success =
            std::get_if<airspool::IppParseSuccess>(&cancel_result);
        if (cancel_success == nullptr ||
            cancel_success->message.code != static_cast<std::uint16_t>(
                airspool::IppStatus::client_error_not_possible)) {
            return fail("Cancel-Job accepted a terminal job");
        }

        runtime.stop();
        airspool::JobStore reloaded(data_root);
        reloaded.initialize();
        const auto stored_job = reloaded.get(1);
        if (!stored_job.has_value() ||
            stored_job->state != airspool::JobState::aborted ||
            stored_job->options.media_keyword !=
                std::optional<std::string>{"iso_a4_210x297mm"} ||
            stored_job->options.copies != 2 ||
            stored_job->options.orientation !=
                airspool::PrintOrientation::landscape ||
            stored_job->options.color_mode !=
                airspool::PrintColorMode::monochrome ||
            stored_job->options.sides !=
                airspool::PrintSides::two_sided_long_edge ||
            stored_job->options.x_dpi != std::optional<std::int32_t>{300} ||
            stored_job->options.y_dpi != std::optional<std::int32_t>{300} ||
            GetFileAttributesW(
                (data_root + L"\\spool\\1.job").c_str()) !=
                INVALID_FILE_ATTRIBUTES) {
            return fail("failed print did not become an aborted retained job");
        }

        airspool::JobRecord interrupted = *stored_job;
        interrupted.state = airspool::JobState::processing;
        interrupted.state_reasons = {"job-printing"};
        interrupted.spool_path = data_root + L"\\spool\\1.job";
        HANDLE interrupted_file = CreateFileW(
            interrupted.spool_path.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (interrupted_file == INVALID_HANDLE_VALUE) {
            return fail("failed to create interrupted job fixture");
        }
        CloseHandle(interrupted_file);
        reloaded.update(interrupted);
        airspool::Runtime recovery_runtime;
        recovery_runtime.start(config, backend, data_root);
        recovery_runtime.stop();
        airspool::JobStore recovery_check(data_root);
        recovery_check.initialize();
        const auto recovered_job = recovery_check.get(1);
        if (!recovered_job.has_value() ||
            recovered_job->state != airspool::JobState::aborted ||
            recovered_job->state_reasons !=
                std::vector<std::string>{"service-off-line"} ||
            GetFileAttributesW(interrupted.spool_path.c_str()) !=
                INVALID_FILE_ATTRIBUTES) {
            return fail("interrupted print job was not recovered");
        }
        reloaded.remove(1);
        DeleteFileW((data_root + L"\\jobs\\next-id").c_str());
        RemoveDirectoryW((data_root + L"\\jobs").c_str());
        RemoveDirectoryW((data_root + L"\\spool").c_str());
        RemoveDirectoryW(data_root.c_str());
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        DeleteFileW((data_root + L"\\spool\\1.part").c_str());
        DeleteFileW((data_root + L"\\spool\\1.job").c_str());
        DeleteFileW((data_root + L"\\jobs\\1.meta").c_str());
        DeleteFileW((data_root + L"\\jobs\\next-id").c_str());
        RemoveDirectoryW((data_root + L"\\jobs").c_str());
        RemoveDirectoryW((data_root + L"\\spool").c_str());
        RemoveDirectoryW(data_root.c_str());
        WSACleanup();
        return EXIT_FAILURE;
    }
    WSACleanup();
    std::cout << "Virtual printer contract passed.\n";
    return EXIT_SUCCESS;
}
