#include "service_host.hpp"

int wmain(int argc, wchar_t** argv) {
    return airspool::service::run_service_or_console(argc, argv);
}
