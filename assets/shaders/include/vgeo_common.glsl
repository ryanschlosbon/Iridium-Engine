#ifndef IRIDIUM_VGEO_COMMON_GLSL
#define IRIDIUM_VGEO_COMMON_GLSL

// M8.3: virtualized geometry (cluster DAG) shared declarations. Mirrors
// renderer/rhi/GeometryClusters.h and VulkanClusterGeometryFeature. Requires
// GL_EXT_buffer_reference and GL_EXT_buffer_reference_uvec2.
//
// Set 5 belongs to the feature:
//   0  work items: one per clustered primitive drawn this frame, ordered by
//      firstChunk (a chunk is 64 consecutive clusters of one primitive)
//   1  counters and mesh draw arguments, per pipeline class
//   2  visible clusters, `capacity` entries per class: (item, cluster)
// Pipeline classes: bit 0 alpha-masked, bit 1 two-sided.

struct VgeoItem {
    uint primitiveIndex;
    uint firstChunk;
    uvec2 clusterData;     // device address of the GeometryClusterHeader
    uint clusterCount;
    uint classIndex;
    uint baseVertex;       // the primitive's first vertex in its arena stream
    uint geometryIndex;    // base geometry record (vertex stream address)
};

const uint VgeoClassCount = 4u;
const uint VgeoChunkClusters = 64u;
const uint VgeoDispatchWidth = 1024u;
const uint VgeoHeaderWords = 4u;
const uint VgeoRecordWords = 24u;

layout(std430, set = 5, binding = 0) readonly buffer VgeoItems {
    VgeoItem values[];
} vgeoItems;

layout(push_constant) uniform VgeoParameters {
    float errorPixels;
    float viewportHeight;
    uint itemCount;
    uint totalChunks;
    uint capacity;
    uint classIndex;
    uint debugMode;
    uint reserved;
} vgeo;

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer
    VgeoWords { uint values[]; };

struct VgeoCluster {
    vec4 boundsSphere;
    vec4 refinedSphere;
    vec4 parentSphere;
    float refinedError;
    float parentError;
    uint vertexRefStart;
    uint localIndexStart;
    uint triangleCount;
    uint vertexCount;
    uint level;
};

vec4 vgeoSphere(VgeoWords words, uint base) {
    return vec4(uintBitsToFloat(words.values[base]),
        uintBitsToFloat(words.values[base + 1u]),
        uintBitsToFloat(words.values[base + 2u]),
        uintBitsToFloat(words.values[base + 3u]));
}

VgeoCluster vgeoReadCluster(VgeoWords words, uint cluster) {
    uint base = VgeoHeaderWords + cluster * VgeoRecordWords;
    VgeoCluster result;
    result.boundsSphere = vgeoSphere(words, base);
    result.refinedSphere = vgeoSphere(words, base + 4u);
    result.parentSphere = vgeoSphere(words, base + 8u);
    result.refinedError = uintBitsToFloat(words.values[base + 16u]);
    result.parentError = uintBitsToFloat(words.values[base + 17u]);
    result.vertexRefStart = words.values[base + 18u];
    result.localIndexStart = words.values[base + 19u];
    uint counts = words.values[base + 20u];
    result.triangleCount = counts & 0xffu;
    result.vertexCount = (counts >> 8u) & 0xffu;
    result.level = words.values[base + 21u];
    return result;
}

#endif
