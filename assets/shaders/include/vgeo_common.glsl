#ifndef IRIDIUM_VGEO_COMMON_GLSL
#define IRIDIUM_VGEO_COMMON_GLSL

// M8.3: virtualized geometry (cluster DAG) shared declarations. Mirrors
// renderer/rhi/GeometryClusters.h and VulkanClusterGeometryFeature. Requires
// GL_EXT_buffer_reference and GL_EXT_buffer_reference_uvec2.
//
// Set 5 belongs to the feature:
//   0  work items: one per clustered primitive drawn this frame, ordered by
//      firstChunk (a chunk is 64 consecutive clusters of one primitive)
//   1  counters, mesh draw arguments and the late pass's dispatch size
//   2  visible clusters, `capacity` entries per list: (item, cluster)
//   3  the occlusion depth pyramid (farthest depth per texel, mip 0 is half
//      resolution): last frame's for the first pass, this frame's for the late
//      pass
//   4  clusters the first pass found occluded, retested by the late pass
//   5, 6  the hierarchy traversal's two node queues: (item, node)
//   7  M8.6: software-rasterized clusters, `softwareCapacity` entries per pass:
//      (item, cluster)
//   8  M8.6: one uint64 per pixel, depth bits << 32 | triangle name
//      (include/vgeo_software.glsl)
// Pipeline classes: bit 0 alpha-masked, bit 1 two-sided. Lists 0-3 are the
// first pass's classes, lists 4-7 the late pass's.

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
const uint VgeoListCount = 8u;
const uint VgeoChunkClusters = 64u;
const uint VgeoDispatchWidth = 1024u;
const uint VgeoHeaderWords = 8u;
const uint VgeoRecordWords = 24u;

layout(std430, set = 5, binding = 0) readonly buffer VgeoItems {
    VgeoItem values[];
} vgeoItems;

#ifndef VGEO_SHADOW_PARAMETERS
layout(push_constant) uniform VgeoParameters {
    float errorPixels;
    float viewportHeight;
    uint itemCount;
    uint totalChunks;      // traversal: the node queues' capacity instead
    uint capacity;
    uint classIndex;       // raster: the list drawn; traversal: the input queue
    uint mode;             // finalize: 0 after the first pass, 1 after the late
                           // pass, 2 before a traversal step
    uint occlusion;        // bit 0: test against the pyramid; bit 1: history valid;
                           // bit 2: back-face cone culling; bit 3: hybrid raster
    uint softwareCapacity; // M8.6: software clusters per pass
    float softwarePixels;  // M8.6: the routing threshold (triangle size in pixels)
    uint viewportWidth;
} vgeo;
#else
// M8.7: a shadow view's selection and raster (one view per dispatch or draw).
layout(push_constant) uniform VgeoShadowParameters {
    mat4 worldToClip;          // the view's world-to-shadow-clip matrix
    float errorTexels;         // the level-of-detail cut, in shadow texels
    float worldUnitsPerTexel;  // orthographic views; 0 for perspective views
    uint itemCount;
    uint totalChunks;
    uint capacity;             // entries per visible list
    uint listBase;             // this view's first list (one per pipeline class)
    uint classIndex;           // raster: the class drawn
    uint listCount;            // lists in the counters buffer (views x classes)
    // Perspective views: xyz the view position, w texels per world unit at
    // unit distance (half the resolution times the focal scale).
    vec4 viewPositionScale;
} vgeoShadow;

// The shadow counters: four header words (tested, selected, two spare), then
// listCount visible counts, listCount overflow counts and listCount draw
// arguments of three words each.
#define VGEO_SHADOW_COUNTERS \
    layout(std430, set = 5, binding = 1) buffer VgeoShadowCounters { \
        uint values[]; \
    } vgeoCounters
const uint VgeoShadowHeaderWords = 4u;
uint vgeoShadowVisibleWord(uint list) { return VgeoShadowHeaderWords + list; }
uint vgeoShadowOverflowWord(uint list) {
    return VgeoShadowHeaderWords + vgeoShadow.listCount + list;
}
uint vgeoShadowDrawWord(uint list) {
    return VgeoShadowHeaderWords + 2u * vgeoShadow.listCount + list * 3u;
}
#endif

#define VGEO_COUNTERS \
    layout(std430, set = 5, binding = 1) buffer VgeoCounters { \
        uint visibleCount[VgeoListCount]; \
        uint overflowCount[VgeoListCount]; \
        uint drawArguments[VgeoListCount * 3u]; \
        uint selectedClusters; \
        uint retestCount; \
        uint lateDispatch[3]; \
        uint occludedClusters; \
        uint reserved[2]; \
        uint queueCount[2]; \
        uint traverseDispatch[3]; \
        uint testedClusters; \
        uint queueOverflow; \
        uint visitedNodes; \
        uint backfaceClusters; \
        uint reserved2[3]; \
        uint softwareCount[2]; \
        uint softwareOverflow[2]; \
        uint softwareDispatch[6]; \
    } vgeoCounters

// True when a world-space sphere is behind everything the pyramid recorded.
// Conservative: any doubt (near-plane crossing, orthographic view, off-screen)
// answers false. `projection` supplies the depth mapping and focal scales;
// `viewProjection` is the matrix the pyramid's depth was rendered with.
bool vgeoOccluded(sampler2D pyramid, mat4 viewProjection, mat4 projection,
        vec3 centre, float radius) {
    if (projection[2][3] == 0.0) return false;
    vec4 clip = viewProjection * vec4(centre, 1.0);
    float nearestW = clip.w - radius;
    if (nearestW <= 1.0e-3) return false;
    vec2 ndc = clip.xy / clip.w;
    vec2 halfExtent = radius * (abs(vec2(projection[0][0], projection[1][1])) + abs(ndc)) /
        nearestW;
    vec2 lowUv = clamp((ndc - halfExtent) * 0.5 + 0.5, vec2(0.0), vec2(1.0));
    vec2 highUv = clamp((ndc + halfExtent) * 0.5 + 0.5, vec2(0.0), vec2(1.0));
    if (any(greaterThanEqual(lowUv, highUv))) return false;
    vec2 size = vec2(textureSize(pyramid, 0));
    vec2 texels = (highUv - lowUv) * size;
    float mip = ceil(log2(max(max(texels.x, texels.y), 1.0)));
    mip = min(mip, float(textureQueryLevels(pyramid) - 1));
    // At this mip the rectangle spans at most two texels each way.
    float farthest = max(
        max(textureLod(pyramid, lowUv, mip).r, textureLod(pyramid, highUv, mip).r),
        max(textureLod(pyramid, vec2(lowUv.x, highUv.y), mip).r,
            textureLod(pyramid, vec2(highUv.x, lowUv.y), mip).r));
    // ndc z of a point at clip w: z = P22 / P23 + P32 / w (clip.w = P23 * view z).
    float nearestDepth = projection[2][2] / projection[2][3] +
        projection[3][2] / nearestW;
    return nearestDepth > farthest;
}

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer
    VgeoWords { uint values[]; };

struct VgeoCluster {
    vec4 boundsSphere;
    vec4 refinedSphere;
    vec4 parentSphere;
    vec4 coneAxisCutoff;   // back-face cone; cutoff 1 means no usable cone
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
    result.coneAxisCutoff = vgeoSphere(words, base + 12u);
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

struct VgeoNode {
    vec4 sphere;
    float error;
    uint group;        // 0xFFFFFFFF for an internal node
    uint firstChild;
    uint childCount;
};

VgeoNode vgeoReadNode(VgeoWords words, uint node) {
    uint base = (words.values[4] >> 2u) + node * 8u;
    VgeoNode result;
    result.sphere = vgeoSphere(words, base);
    result.error = uintBitsToFloat(words.values[base + 4u]);
    result.group = words.values[base + 5u];
    result.firstChild = words.values[base + 6u];
    result.childCount = words.values[base + 7u];
    return result;
}

// x: first cluster, y: cluster count.
uvec2 vgeoReadGroup(VgeoWords words, uint group) {
    uint base = (words.values[7] >> 2u) + group * 2u;
    return uvec2(words.values[base], words.values[base + 1u]);
}

#endif
