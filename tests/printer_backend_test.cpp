#include <airspool/printer.hpp>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <system_error>

int main() {
    try {
        std::unique_ptr<airspool::IPrinterBackend> backend =
            airspool::make_windows_printer_backend();
        const std::vector<airspool::PrinterInfo> printers =
            backend->enumerate();

        std::size_t default_printer_count = 0;
        for (const airspool::PrinterInfo& printer : printers) {
            if (printer.name.empty()) {
                std::cerr << "Printer enumeration returned an empty queue name.\n";
                return EXIT_FAILURE;
            }
            if (printer.is_default) {
                ++default_printer_count;
            }
        }

        if (default_printer_count > 1) {
            std::cerr << "Printer enumeration marked more than one default queue.\n";
            return EXIT_FAILURE;
        }

        if (!printers.empty()) {
            const airspool::PrinterCapabilities capabilities =
                backend->capabilities(printers.front().name);
            if (capabilities.max_copies < 1 || capabilities.reasons.empty()) {
                std::cerr << "Printer capabilities violated core invariants.\n";
                return EXIT_FAILURE;
            }
            if (!capabilities.media.empty() &&
                (!capabilities.default_media_keyword.has_value() ||
                 std::none_of(
                     capabilities.media.begin(),
                     capabilities.media.end(),
                     [&capabilities](
                         const airspool::MediaSize& media) {
                         return media.ipp_keyword ==
                             *capabilities.default_media_keyword;
                     }))) {
                std::cerr << "Default media is not in the supported set.\n";
                return EXIT_FAILURE;
            }
            if (!capabilities.resolutions.empty() &&
                (!capabilities.default_resolution.has_value() ||
                 std::none_of(
                     capabilities.resolutions.begin(),
                     capabilities.resolutions.end(),
                     [&capabilities](
                         const airspool::Resolution& resolution) {
                         return resolution.x_dpi ==
                                 capabilities.default_resolution->x_dpi &&
                             resolution.y_dpi ==
                                 capabilities.default_resolution->y_dpi;
                     }))) {
                std::cerr << "Default resolution is not in the supported set.\n";
                return EXIT_FAILURE;
            }
        }

        std::cout << printers.size() << " Windows printer(s) detected.\n";
        return EXIT_SUCCESS;
    } catch (const std::system_error& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
