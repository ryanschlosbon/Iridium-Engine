#ifndef IRIDIUM_VGEO_COMMON_GLSL
#define IRIDIUM_VGEO_COMMON_GLSL

// M8.3: virtualized geometry (cluster DAG) shared declarations. Mirrors
// renderer/rhi/GeometryClusters.h and VulkanClusterGeometryFeature. Requires
// GL_EXT_buffer_reference and GL_EXT_buffer_reference_uvec2.
// M8b.3 (ADR-0021): a primitive's cluster data is an index (hierarchy nodes,
// groups, each cluster's page) and its pages; a page holds whole groups'
// records, local indices and the clusters' own vertices. M8b.4: the pages and
// the page table are reached through the work item (pageBase, pageTable).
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
//   9  M8b.2: the selection's marks. The selection sets one bit per chosen
//      cluster (race-free, order-free); "vgeo.compact" then writes the visible
//      and software lists in (work item, cluster) order, so equal-depth
//      surfaces resolve the same way every run. Layout, in 32-bit words:
//        per pass (first, late), per block of 1024 chunks, five counts
//        (the four pipeline classes, then software), turned into each
//        block's first slot by the finalize pass;
//        then four planes of two words per chunk: first pass mesh, first
//        pass software, late pass mesh, late pass software.
// Pipeline classes: bit 0 alpha-masked, bit 1 two-sided. Lists 0-3 are the
// first pass's classes, lists 4-7 the late pass's.

struct VgeoItem {
    uint primitiveIndex;
    uint firstChunk;
    uvec2 clusterData;     // device address of the GeometryClusterHeader
    uint clusterCount;
    uint classIndex;
    // M8b.4: where the primitive's pages are. pageBase is the address page
    // offsets, vertex names and index offsets count from (the cluster data
    // itself when everything is resident, the page pool when streaming);
    // pageTable is this frame's page table for the primitive: four words per
    // page, the page's offset from pageBase in 16-byte units (0: not
    // resident), its first cluster, and the frame's request word
    // (vgeoRequestPage).
    uvec2 pageBase;
    uvec2 pageTable;
    uint flags;            // bit 0: streamed (selection writes request words)
    uint reserved;
};
const uint VgeoItemStreamed = 1u;
const uint VgeoPageEntryWords = 4u;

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
    uint markChunks;       // M8b.2: chunks the marks buffer holds (a multiple of 1024)
} vgeo;

const uint VgeoMarkBlockChunks = 1024u;
const uint VgeoMarkLists = 5u;         // the four pipeline classes, then software
const uint VgeoMarkSoftwareList = 4u;
#define VGEO_MARKS \
    layout(std430, set = 5, binding = 9) buffer VgeoMarks { \
        uint values[]; \
    } vgeoMarks
uint vgeoMarkBlockWord(uint pass, uint block, uint list) {
    return (pass * (vgeo.markChunks / VgeoMarkBlockChunks) + block) * VgeoMarkLists + list;
}
// The first of a chunk's two words in a plane (pass * 2 + software).
uint vgeoMarkWord(uint plane, uint chunk) {
    return 2u * (vgeo.markChunks / VgeoMarkBlockChunks) * VgeoMarkLists +
        (plane * vgeo.markChunks + chunk) * 2u;
}
// Marks a cluster of a work item as chosen for a plane.
#define VGEO_MARK(plane, item, cluster) \
    atomicOr(vgeoMarks.values[vgeoMarkWord(plane, (item).firstChunk + ((cluster) >> 6u)) + \
        (((cluster) >> 5u) & 1u)], 1u << ((cluster) & 31u))
#else
// M8.7: a shadow view's raster (one view per draw), and since M8b.1 the
// view-generic caster selection (every view of a caster set in one traversal;
// the per-view fields are then read from the set's view records).
layout(push_constant) uniform VgeoShadowParameters {
    mat4 worldToClip;          // raster: the view's world-to-shadow-clip matrix
    float errorTexels;         // (unused by the selection: see VgeoShadowView)
    float worldUnitsPerTexel;  // orthographic views; 0 for perspective views
    uint itemCount;
    uint totalChunks;          // traversal: the node queues' capacity instead
    uint capacity;             // entries per visible list
    uint listBase;             // this view's first list (VgeoShadowViewLists each)
    uint classIndex;           // raster: the class drawn; traversal step and
                               // finalize: the input queue, or 2 for the draws
    uint listCount;            // lists in the counters buffer
    // Perspective views: xyz the view position, w texels per world unit at
    // unit distance (half the resolution times the focal scale). In the
    // software rasterizer's dispatch (orthographic views only): x and y the
    // owner's depth bias constant and slope factors.
    vec4 viewPositionScale;
    // A GPU-scene instance the view does not draw (a reflection probe's own
    // object), or 0xffffffff.
    uint excludedInstance;
    // M8.7 candidate, software-rasterized casters: the view's resolution in
    // texels (0: every cluster keeps the mesh path) and the routing
    // threshold (a cluster's diameter over the square root of its triangle
    // count, in texels).
    uint softwareResolution;
    float softwareTexels;
    uint viewCount;            // selection: the set's views this frame
} vgeoShadow;

// M8b.1: one view of a caster set (set 5, binding 4 of a caster set; mirrors
// VulkanClusterGeometryFeature::ShadowViewRecord). Any light-space or capture
// view: a directional cascade, a spot light, a point-light or probe face, and
// later a virtual shadow map's page set.
struct VgeoShadowView {
    mat4 worldToClip;
    vec4 viewPositionScale;    // perspective: xyz position, w texels at unit distance
    vec4 clipRect;             // the part of clip space drawn: NDC min xy, max xy
    float worldUnitsPerTexel;  // orthographic views; 0 for perspective views
    float errorTexels;         // the level-of-detail cut, in the view's texels
    uint excludedInstance;
    uint softwareResolution;
    float softwareTexels;
    uint flags;                // VgeoShadowView* bits
    uint pageSlot;             // VgeoShadowViewPages: the level's virtual shadow map slot
    uint reserved1;
};
// Back-face cone culling of one-sided clusters (off in the reference selection).
const uint VgeoShadowViewConeCull = 1u;
// M7.8.2d: the view is a virtual shadow clip level. Only the pages drawn this
// frame are selected for, and a cluster is written once per such page.
const uint VgeoShadowViewPages = 2u;
#define VGEO_SHADOW_VIEWS \
    layout(std430, set = 5, binding = 4) readonly buffer VgeoShadowViews { \
        VgeoShadowView values[]; \
    } vgeoShadowViews

// A view's lists: one per pipeline class (bit 0 alpha-masked, bit 1 drawn
// two-sided), then its software list (opaque clusters of either sidedness;
// the compute rasterizer reads each item's own class).
const uint VgeoShadowViewLists = 5u;
const uint VgeoShadowSoftwareClass = 4u;
// A workgroup count the compute dispatch may always have.
const uint VgeoShadowSoftwareLimit = 65535u;
// As VgeoSoftwareMaxDiameter (vgeo_software.glsl).
const float VgeoShadowSoftwareMaxDiameter = 80.0;

// The shadow counters: sixteen header words, then listCount visible counts,
// listCount overflow counts and listCount draw arguments of three words each.
#define VGEO_SHADOW_COUNTERS \
    layout(std430, set = 5, binding = 1) buffer VgeoShadowCounters { \
        uint values[]; \
    } vgeoCounters
const uint VgeoShadowHeaderWords = 16u;
const uint VgeoShadowTestedWord = 0u;
const uint VgeoShadowSelectedWord = 1u;
const uint VgeoShadowQueueOverflowWord = 2u;
const uint VgeoShadowVisitedNodesWord = 3u;
const uint VgeoShadowQueueCountWord = 4u;      // two words, one per node queue
const uint VgeoShadowBackfaceWord = 6u;
const uint VgeoShadowSeededWord = 7u;          // (view, caster) pairs in view
const uint VgeoShadowTraverseDispatchWord = 8u; // three words
const uint VgeoShadowOversizeWord = 11u;       // virtual: clusters over 8 x 8 pages
uint vgeoShadowVisibleWord(uint list) { return VgeoShadowHeaderWords + list; }
uint vgeoShadowOverflowWord(uint list) {
    return VgeoShadowHeaderWords + vgeoShadow.listCount + list;
}
uint vgeoShadowDrawWord(uint list) {
    return VgeoShadowHeaderWords + 2u * vgeoShadow.listCount + list * 3u;
}
// The view's software merge draw (a VkDrawIndirectCommand).
uint vgeoShadowMergeWord(uint view) {
    return VgeoShadowHeaderWords + 5u * vgeoShadow.listCount + view * 4u;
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
        uint culledNodes; \
        uint reserved2[2]; \
        uint softwareCount[2]; \
        uint softwareOverflow[2]; \
        uint softwareDispatch[6]; \
        uint mergeDraw[8]; \
    } vgeoCounters

#include "vgeo_occlusion.glsl"

#include "vgeo_vertex.glsl"

struct VgeoCluster {
    vec4 boundsSphere;
    vec4 refinedSphere;
    vec4 parentSphere;
    vec4 coneAxisCutoff;   // back-face cone; cutoff 1 means no usable cone
    float refinedError;
    float parentError;
    // In VgeoWords(item.pageBase): the word the cluster's page starts at,
    // the word of its first vertex (VgeoVertexWords each; also the vertex's
    // name in the visibility payload), and, from the start of the page, the
    // byte of its first local index.
    uint pageWord;
    uint vertexWord;
    uint localIndexByte;
    uint triangleCount;
    uint vertexCount;
    uint level;
    uint refinedPage;      // the finer group's page, 0xFFFFFFFF for original geometry
};

vec4 vgeoSphere(VgeoWords words, uint base) {
    return vec4(uintBitsToFloat(words.values[base]),
        uintBitsToFloat(words.values[base + 1u]),
        uintBitsToFloat(words.values[base + 2u]),
        uintBitsToFloat(words.values[base + 3u]));
}

// M8b.4: pages may be absent. A page table entry's first word is zero then.
bool vgeoPageResident(VgeoItem item, uint page) {
    return VgeoWords(item.pageTable).values[page * VgeoPageEntryWords] != 0u;
}
uint vgeoClusterPage(VgeoItem item, uint cluster) {
    VgeoWords words = VgeoWords(item.clusterData);
    return words.values[(words.values[2] >> 2u) + cluster];
}
bool vgeoClusterResident(VgeoItem item, uint cluster) {
    return vgeoPageResident(item, vgeoClusterPage(item, cluster));
}
// The cut with missing pages: a cluster whose finer group is fine enough to
// replace it stays drawn while that group's page is absent. Every cluster
// simplified from one group names the same finer page, so neighbours agree
// and the cut stays closed. Sound only while a page is never resident without
// the pages of the coarser groups above it (page order guarantees that for a
// prefix; the streamer keeps it true).
layout(buffer_reference, std430, buffer_reference_align = 4) buffer
    VgeoPageTable { uint values[]; };
// M8b.4 streaming: records that this frame used (a resident page) or wanted
// (an absent one) `page` of a streamed primitive, with a priority (the
// projected error involved, larger is more urgent). The CPU reads the words
// once the frame has retired: this is the engine's one GPU readback.
void vgeoRequestPage(VgeoItem item, uint page, float priority) {
    if ((item.flags & VgeoItemStreamed) == 0u) return;
    atomicMax(VgeoPageTable(item.pageTable).values[page * VgeoPageEntryWords + 2u],
        floatBitsToUint(max(priority, 1.0e-6)));
}

// A caster view (a shadow map, a probe capture) wanting an absent page also
// says so in the entry's fourth word: a cached map is drawn again when a page
// its view wanted arrives, and only then.
void vgeoRequestCasterPage(VgeoItem item, uint page, float priority) {
    if ((item.flags & VgeoItemStreamed) == 0u) return;
    vgeoRequestPage(item, page, priority);
    atomicMax(VgeoPageTable(item.pageTable).values[page * VgeoPageEntryWords + 3u], 1u);
}

bool vgeoRefinedAvailable(VgeoItem item, uint refinedPage) {
    return refinedPage == 0xffffffffu || vgeoPageResident(item, refinedPage);
}

// The cluster's page must be resident (vgeoClusterResident).
VgeoCluster vgeoReadCluster(VgeoItem item, uint cluster) {
    // The cluster's page, then the page's place (in 16-byte units) and its
    // first cluster.
    VgeoWords table = VgeoWords(item.pageTable);
    uint entry = vgeoClusterPage(item, cluster) * VgeoPageEntryWords;
    uint pageWord = table.values[entry] * 4u;
    VgeoWords words = VgeoWords(item.pageBase);
    uint base = pageWord + (cluster - table.values[entry + 1u]) * VgeoRecordWords;
    VgeoCluster result;
    result.pageWord = pageWord;
    result.boundsSphere = vgeoSphere(words, base);
    result.refinedSphere = vgeoSphere(words, base + 4u);
    result.parentSphere = vgeoSphere(words, base + 8u);
    result.coneAxisCutoff = vgeoSphere(words, base + 12u);
    result.refinedError = uintBitsToFloat(words.values[base + 16u]);
    result.parentError = uintBitsToFloat(words.values[base + 17u]);
    result.vertexWord = pageWord + words.values[base + 18u];
    result.localIndexByte = words.values[base + 19u];
    uint counts = words.values[base + 20u];
    result.triangleCount = counts & 0xffu;
    result.vertexCount = (counts >> 8u) & 0xffu;
    result.level = words.values[base + 21u];
    result.refinedPage = words.values[base + 22u];
    return result;
}

struct VgeoNode {
    vec4 sphere;
    float error;
    uint group;        // 0xFFFFFFFF for an internal node
    uint firstChild;
    uint childCount;
    vec4 cullSphere;   // the triangles of every cluster below the node
};

VgeoNode vgeoReadNode(VgeoWords words, uint node) {
    uint base = (words.values[4] >> 2u) + node * 12u;
    VgeoNode result;
    result.sphere = vgeoSphere(words, base);
    result.error = uintBitsToFloat(words.values[base + 4u]);
    result.group = words.values[base + 5u];
    result.firstChild = words.values[base + 6u];
    result.childCount = words.values[base + 7u];
    result.cullSphere = vgeoSphere(words, base + 8u);
    return result;
}

// x: first cluster, y: cluster count.
uvec2 vgeoReadGroup(VgeoWords words, uint group) {
    uint base = (words.values[7] >> 2u) + group * 2u;
    return uvec2(words.values[base], words.values[base + 1u]);
}

#endif
