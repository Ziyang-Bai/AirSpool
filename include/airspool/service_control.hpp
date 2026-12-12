#pragma once

#include <string>
#include <system_error>

namespace airspool {

enum class AirSpoolServiceState {
    not_installed,
    stopped,
    start_pending,
    stop_pending,
    console_running,
    running,
    paused,
    unknown,
};

enum class AirSpoolServiceAction {
    start,
    stop,
    restart,
};

class ServiceControlError final : public std::system_error {
public:
    ServiceControlError(unsigned long error, const char* operation);
};

[[nodiscard]] AirSpoolServiceState query_airspool_service_state();
void control_airspool_service(AirSpoolServiceAction action);
void launch_elevated_service_control(AirSpoolServiceAction action);

[[nodiscard]] const wchar_t* service_action_argument(
    AirSpoolServiceAction action) noexcept;
[[nodiscard]] const char* service_state_name(
    AirSpoolServiceState state) noexcept;

}  // namespace airspool
