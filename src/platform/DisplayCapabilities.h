#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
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

        // The monitor's own EDID (CTA-861 HDR static metadata block) for the active
        // connection. The luminance fields above are Windows' view, which comes from
        // the colour profile associated with the display when there is one (e.g. a
        // vendor "True Black 400" profile) and otherwise from this EDID. Monitors do
        // not report their OSD HDR mode: the EDID is per connection, not per mode.
        std::string monitorName;          // EDID display product name
        // M9d D2: a stable identity for this physical monitor, for per-display
        // calibration: `MAN-PPPP-hhhhhhhh` from the EDID's manufacturer, product
        // code and a hash of its serial number (the serial itself is not kept).
        // Without an EDID it is `device-` plus the device name.
        std::string displayId;
        bool edidHdrMetadata = false;
        float edidMaxLuminanceNits = 0.0f;
        float edidMaxFrameAverageNits = 0.0f;
        float edidMinLuminanceNits = 0.0f;
    };

    // The HDR static metadata of an EDID (base block plus CTA-861 extensions):
    // desired content max luminance, max frame-average and min, in nits. False when
    // the EDID has no such block. Exposed for tests.
    struct EdidHdrMetadata {
        std::string monitorName;
        // M9d D2: see DisplayCapabilities::displayId. Empty when the EDID is too
        // short to hold the identity fields.
        std::string displayId;
        bool present = false;
        float maxLuminanceNits = 0.0f;
        float maxFrameAverageNits = 0.0f;
        float minLuminanceNits = 0.0f;
    };
    [[nodiscard]] EdidHdrMetadata parseEdidHdrMetadata(const uint8_t* edid, size_t size);

    [[nodiscard]] std::optional<DisplayCapabilities> queryDisplayCapabilities(
        GLFWwindow* window);

} // namespace Iridium::Platform
