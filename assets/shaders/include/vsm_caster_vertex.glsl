// M7.8.2: the vertex stage of indexed casters drawn into virtual shadow pages.
// gl_InstanceIndex is the command's record {primitive, physical page}. The vertex is
// projected by the page's map slot, placed inside the page's pool tile, and clipped to
// the tile with four clip distances (ADR-0022 section 5). Define VSM_CASTER_MASKED for
// the alpha-masked variant (directional_shadow_gpu_scene_mask.frag's inputs).

layout(location = 0) in vec3 inPosition;
#ifdef VSM_CASTER_MASKED
layout(location = 1) in vec4 inColor;
layout(location = 3) in vec2 inTexCoord0;
layout(location = 5) in vec2 inTexCoord1;

layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec2 fragTexCoord0;
layout(location = 2) out vec2 fragTexCoord1;
layout(location = 3) flat out uint fragMaterialIndex;
#endif

out gl_PerVertex {
    vec4 gl_Position;
    float gl_ClipDistance[4];
};

#define VSM_TABLE_ACCESS readonly
#include "include/vsm_common.glsl"
#include "include/vsm_raster.glsl"
#include "include/vsm_casters.glsl"

layout(std430, set = VSM_SET, binding = 8) readonly buffer VsmCasterRecords {
    uvec2 records[];
} vsmCasterRecords;

struct GpuSceneTransform { vec4 row0; vec4 row1; vec4 row2; };
struct GpuSceneInstance {
    vec4 worldBoundsSphere; vec4 worldBoundsMin; vec4 worldBoundsMax;
    uvec4 references; uvec4 state;
};
struct GpuScenePrimitive { uvec4 binding; uvec4 state; uvec4 revisions; };
layout(std430, set = 3, binding = 0) readonly buffer Transforms {
    GpuSceneTransform values[];
} transforms;
layout(std430, set = 3, binding = 1) readonly buffer Instances {
    GpuSceneInstance values[];
} instances;
layout(std430, set = 3, binding = 2) readonly buffer Primitives {
    GpuScenePrimitive values[];
} primitives;

mat4 renderMatrixForPrimitive(uint primitiveIndex) {
    uint instanceIndex = primitives.values[primitiveIndex].binding.x;
    uint transformIndex = instances.values[instanceIndex].references.x;
    GpuSceneTransform value = transforms.values[transformIndex];
    return mat4(
        vec4(value.row0.x, value.row1.x, value.row2.x, 0.0),
        vec4(value.row0.y, value.row1.y, value.row2.y, 0.0),
        vec4(value.row0.z, value.row1.z, value.row2.z, 0.0),
        vec4(value.row0.w, value.row1.w, value.row2.w, 1.0));
}

void main() {
    uvec2 record = vsmCasterRecords.records[gl_InstanceIndex];
    uint primitiveIndex = record.x;
    uint page = record.y;
    VsmPageRecord pageRecord = vsmPages.pages[page];
    VsmSlot slot = vsmSlots.slots[pageRecord.entry / VsmEntriesPerSlot];
    vec4 clip = slot.worldToClip * renderMatrixForPrimitive(primitiveIndex) *
        vec4(inPosition, 1.0);
    // Directional levels are orthographic (w is 1).
    vec2 cell = vsmPageCell(slot, pageRecord, clip.xy / clip.w);
    gl_Position = vec4(vsmTileNdc(page, cell), clip.z / clip.w, 1.0);
    gl_ClipDistance[0] = cell.x;
    gl_ClipDistance[1] = 1.0 - cell.x;
    gl_ClipDistance[2] = cell.y;
    gl_ClipDistance[3] = 1.0 - cell.y;
#ifdef VSM_CASTER_MASKED
    fragColor = inColor;
    fragTexCoord0 = inTexCoord0;
    fragTexCoord1 = inTexCoord1;
    // The material table index is the handle's low 20 bits.
    fragMaterialIndex = primitives.values[primitiveIndex].binding.z & 0x000fffffu;
#endif
}
