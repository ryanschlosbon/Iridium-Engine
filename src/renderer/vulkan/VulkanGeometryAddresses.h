#pragma once

#include <vulkan/vulkan.h>

namespace Iridium {

    // M7.11a: the device addresses of a geometry record's streams: the vertex
    // buffer its draw.z (vertexOffset, in vertices) and the index stream its
    // draw.x (firstIndex) refer to. Zero when unknown or without buffer device
    // addresses. One per geometry record, in the GPU-scene set's binding 4
    // (`GeometryAddresses` in gpu_scene_geometry_access.glsl).
    // M8b.3 (ADR-0021): `clusters` is the record's cluster data
    // (GeometryClusters.h), zero when it has none; the visibility resolve
    // reads a cluster draw's vertices from it.
    struct VulkanGeometryAddresses {
        VkDeviceAddress vertices = 0;
        VkDeviceAddress indices = 0;
        VkDeviceAddress clusters = 0;
    };
    static_assert(sizeof(VulkanGeometryAddresses) == 24);

    // M8.3: where a geometry record's cluster data lives (GeometryClusters.h),
    // or all zero when the geometry has none. One per geometry record, in the
    // virtualized-geometry feature's own table (`VgeoClusterTable` in
    // vgeo_common.glsl); the GPU-scene set is unchanged.
    struct VulkanGeometryClusterAddress {
        VkDeviceAddress data = 0;
        uint32_t clusterCount = 0;
        // Nodes on the longest root-to-leaf path of the hierarchy (0:
        // unknown). The CPU sizes the traversal with it; shaders ignore it.
        uint32_t hierarchyDepth = 0;
        // M8b.4: the address page offsets, vertex names and index offsets
        // count from, and the primitive's page table (GeometryClusterPageEntry).
        // With everything resident both lie inside `data`.
        VkDeviceAddress pageBase = 0;
        VkDeviceAddress pageTable = 0;
        // Streamed primitives: the id of their page table in the page pool
        // (pageTable is then per frame slot and resolved by the consumer).
        uint32_t pageTableId = 0xffffffffu;
        uint32_t reserved = 0;
    };
    static_assert(sizeof(VulkanGeometryClusterAddress) == 40);

} // namespace Iridium
