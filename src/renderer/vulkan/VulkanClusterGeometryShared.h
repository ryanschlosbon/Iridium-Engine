#pragma once

// Private to the cluster geometry feature's translation units
// (VulkanClusterGeometryFeature.cpp: resources; ...Select.cpp: the main
// view's selection and raster; ...Casters.cpp: shadow and probe casters).

#include "renderer/vulkan/VulkanResourceAllocator.h"

#include <stdexcept>
#include <string>

namespace Iridium::ClusterGeometryDetail {

    inline constexpr uint32_t kChunkClusters = 64;
    inline constexpr uint32_t kDispatchWidth = 1024;
    // The fragment stage is the software raster merge (M8.6).
    // The vertex stage is the software raster merge's (it reads the tile
    // marks).
    inline constexpr VkShaderStageFlags kFeatureStages = VK_SHADER_STAGE_COMPUTE_BIT |
        VK_SHADER_STAGE_MESH_BIT_EXT | VK_SHADER_STAGE_FRAGMENT_BIT |
        VK_SHADER_STAGE_VERTEX_BIT;

    // Bytes of tile marks after the per-pixel words: one bit per 64-pixel
    // tile (include/vgeo_software_tiles.glsl), in whole 64-bit words.
    constexpr VkDeviceSize tileMarkBytes(uint32_t width, uint32_t height) {
        const VkDeviceSize tiles = static_cast<VkDeviceSize>((width + 63u) / 64u) *
            ((height + 63u) / 64u);
        return (tiles + 63u) / 64u * 8u;
    }

    inline void require(VkResult result, const char* what) {
        if (result != VK_SUCCESS)
            throw std::runtime_error(std::string("Virtualized geometry: ") + what);
    }

    inline VkBufferMemoryBarrier bufferBarrier(const VulkanBufferResource& buffer,
        VkAccessFlags source, VkAccessFlags destination) {
        VkBufferMemoryBarrier barrier{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
        barrier.srcAccessMask = source;
        barrier.dstAccessMask = destination;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = buffer.buffer;
        barrier.size = VK_WHOLE_SIZE;
        return barrier;
    }

    inline constexpr VkAccessFlags kShaderReadWrite =
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;

} // namespace Iridium::ClusterGeometryDetail
