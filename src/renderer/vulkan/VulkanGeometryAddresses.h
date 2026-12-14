#pragma once

#include <vulkan/vulkan.h>

namespace Iridium {

    // M7.11a: the device addresses of a geometry record's streams: the vertex
    // buffer its draw.z (vertexOffset, in vertices) and the index stream its
    // draw.x (firstIndex) refer to. Zero when unknown or without buffer device
    // addresses. One per geometry record, in the GPU-scene set's binding 4
    // (`GeometryAddresses` in gpu_scene_geometry_access.glsl).
    struct VulkanGeometryAddresses {
        VkDeviceAddress vertices = 0;
        VkDeviceAddress indices = 0;
    };
    static_assert(sizeof(VulkanGeometryAddresses) == 16);

} // namespace Iridium
