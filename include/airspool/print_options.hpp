#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace airspool {

enum class PrintOrientation {
    portrait,
    landscape,
};

enum class PrintColorMode {
    monochrome,
    color,
};

enum class PrintSides {
    one_sided,
    two_sided_long_edge,
    two_sided_short_edge,
};

struct PrintOptions {
    std::optional<std::string> media_keyword;
    PrintOrientation orientation{PrintOrientation::portrait};
    std::int32_t copies{1};
    PrintColorMode color_mode{PrintColorMode::monochrome};
    PrintSides sides{PrintSides::one_sided};
    std::optional<std::int32_t> x_dpi;
    std::optional<std::int32_t> y_dpi;
};

}  // namespace airspool
