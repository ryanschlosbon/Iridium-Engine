#pragma once

#include <array>
#include <optional>
#include <string>

struct GLFWwindow;

namespace Iridium::Platform {

    // M9c C3 (correction K2): what the operating system reports about the monitor a
    // window is on. On Windows this is DXGI IDXGIOutput6::GetDesc1 for the output
    // whose monitor contains the window: the EDID/driver HDR luminance range and
    // primaries. Values are as reported; callers sanitise them (some monitors report
    // 0 or 10,000). Empty where the query is unsupported or fails.
    struct DisplayCapabilities {
        std::string deviceName;          // e.g. \\.\DISPLAY1
        float maxLuminanceNits = 0.0f;   // peak (small highlight)
        float minLuminanceNits = 0.0f;
        float maxFullFrameLuminanceNits = 0.0f;
        // CIE 1931 xy of the red, green, blue primaries and white point.
        std::array<float, 8> primariesXy{};
        bool hdrColorSpaceActive = false; // Windows HDR is on for this output
        uint32_t bitsPerColor = 0;
    };

    [[nodiscard]] std::optional<DisplayCapabilities> queryDisplayCapabilities(
        GLFWwindow* window);

} // namespace Iridium::Platform
