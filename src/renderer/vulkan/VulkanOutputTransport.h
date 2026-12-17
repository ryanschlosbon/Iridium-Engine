#pragma once

#include "renderer/color/OutputTransformConfig.h"

#include <span>
#include <string>
#include <vulkan/vulkan.h>

namespace Iridium {

    struct VulkanOutputTransportSelection {
        Color::OutputTransport requested = Color::OutputTransport::SdrSrgb;
        Color::OutputTransport effective = Color::OutputTransport::SdrSrgb;
        VkSurfaceFormatKHR surfaceFormat{};
        bool usedSdrFallback = false;
        bool hdrMetadataEnabled = false;
        std::string diagnostic;
    };

    [[nodiscard]] VulkanOutputTransportSelection selectVulkanOutputTransport(
        Color::OutputTransport requested,
        std::span<const VkSurfaceFormatKHR> availableFormats,
        bool hdrMetadataSupported);

    // M9c C4: the HDR10 static metadata the swapchain sends.
    //   - Mastering display: P3-D65 primaries (the limiting gamut every output operator
    //     renders into), the operator's peak and the display's black level.
    //   - MaxCLL = the peak: every operator is fitted to it and the output pass clamps
    //     to it, so the content never exceeds what the display reports. A display
    //     that honours metadata then needs no tone mapping of its own.
    //   - MaxFALL = 0 (unknown, CTA-861.3): the frame average depends on the scene.
    [[nodiscard]] VkHdrMetadataEXT makeHdr10Metadata(float peakNits, float blackNits) noexcept;

} // namespace Iridium
