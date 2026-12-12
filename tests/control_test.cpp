#include <airspool/control.hpp>
#include <airspool/service_control.hpp>

#include <cstdlib>
#include <iostream>
#include <string>
#include <variant>
#include <vector>

namespace {

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

}  // namespace

int main() {
    airspool::ControlState state;
    state.config.listen_port = 8631;
    state.config.log_level = airspool::LogLevel::debug;
    state.config.printers.push_back({
        L"Test Printer",
        "test-printer",
        "11111111-1111-1111-1111-111111111111",
        true});
    state.printers.push_back(
        {L"Test Printer", L"Test Driver", L"PORT1", true});
    airspool::JobRecord job;
    job.job_id = 42;
    job.printer_resource = "test-printer";
    job.queue_name = L"Test Printer";
    job.document_name = "test.pdf";
    job.document_format = "application/pdf";
    job.state = airspool::JobState::completed;
    job.state_reasons = {"job-completed-successfully"};
    job.options.media_keyword = "iso_a4_210x297mm";
    job.options.copies = 2;
    state.jobs.push_back(job);
    state.discovery_error = "none";

    const auto encoded_state = airspool::encode_control_state(state);
    const auto decoded_state = airspool::decode_control_state(
        {encoded_state.data(), encoded_state.size()});
    if (decoded_state.config.listen_port != 8631 ||
        decoded_state.config.printers.size() != 1 ||
        decoded_state.printers.size() != 1 ||
        decoded_state.jobs.size() != 1 ||
        decoded_state.jobs[0].job_id != 42 ||
        decoded_state.jobs[0].options.copies != 2 ||
        decoded_state.discovery_error != "none") {
        return fail("control state round-trip failed");
    }

    airspool::ControlFrame frame;
    frame.opcode = static_cast<std::uint16_t>(
        airspool::ControlOpcode::get_state);
    frame.request_id = 7;
    frame.payload = encoded_state;
    const auto wire = airspool::encode_control_frame(frame);
    const auto decoded_frame = airspool::decode_control_frame(
        {wire.data(), wire.size()});
    if (decoded_frame.version != airspool::kControlVersion ||
        decoded_frame.request_id != 7 || decoded_frame.payload != encoded_state) {
        return fail("control frame round-trip failed");
    }

    std::vector<std::uint8_t> malformed = wire;
    malformed[12] = 0xFF;
    malformed[13] = 0xFF;
    malformed[14] = 0xFF;
    malformed[15] = 0x7F;
    bool rejected = false;
    try {
        static_cast<void>(airspool::decode_control_frame(
            {malformed.data(), malformed.size()}));
    } catch (const std::exception&) {
        rejected = true;
    }
    if (!rejected) {
        return fail("malformed control length was accepted");
    }

    const airspool::ControlSettings settings{631, airspool::LogLevel::trace};
    const auto settings_bytes = airspool::encode_control_settings(settings);
    const auto decoded_settings = airspool::decode_control_settings(
        {settings_bytes.data(), settings_bytes.size()});
    if (decoded_settings.listen_port != 631 ||
        decoded_settings.log_level != airspool::LogLevel::trace) {
        return fail("control settings round-trip failed");
    }

    const auto printer_name_bytes =
        airspool::encode_control_printer_name(L"Lenovo LJ2200");
    if (airspool::decode_control_printer_name(
            {printer_name_bytes.data(),
             printer_name_bytes.size()}) != L"Lenovo LJ2200") {
        return fail("printer identity payload round-trip failed");
    }

    try {
        const airspool::AirSpoolServiceState service_state =
            airspool::query_airspool_service_state();
        if (std::string(airspool::service_state_name(service_state)).empty()) {
            return fail("SCM service state has no display name");
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }

    if (std::wstring(airspool::service_action_argument(
            airspool::AirSpoolServiceAction::start)) != L"start" ||
        std::wstring(airspool::service_action_argument(
            airspool::AirSpoolServiceAction::stop)) != L"stop" ||
        std::wstring(airspool::service_action_argument(
            airspool::AirSpoolServiceAction::restart)) != L"restart") {
        return fail("service action argument mapping failed");
    }

    std::cout << "Control protocol contract passed.\n";
    return EXIT_SUCCESS;
}
