#ifndef IRIDIUM_GPU_SCENE_RECORDS_GLSL
#define IRIDIUM_GPU_SCENE_RECORDS_GLSL

// M7.11b: the ADR-0014 GPU-scene tables (set 4, bindings 0-3), as the
// GPU-scene vertex shaders declare them, for the visibility raster and
// resolve. Binding 4, the geometry address table, is in
// gpu_scene_geometry_access.glsl.

struct GpuSceneTransform { vec4 row0; vec4 row1; vec4 row2; };
struct GpuSceneInstance {
    vec4 worldBoundsSphere; vec4 worldBoundsMin; vec4 worldBoundsMax;
    uvec4 references; uvec4 state;
};
struct GpuScenePrimitive { uvec4 binding; uvec4 state; uvec4 revisions; };
struct GpuSceneGeometry {
    vec4 localBoundsSphere; vec4 localBoundsMin; vec4 localBoundsMax;
    uvec4 draw; uvec4 storage; uvec4 state;
};
layout(std430, set = 4, binding = 0) readonly buffer Transforms {
    GpuSceneTransform values[];
} transforms;
layout(std430, set = 4, binding = 1) readonly buffer Instances {
    GpuSceneInstance values[];
} instances;
layout(std430, set = 4, binding = 2) readonly buffer Primitives {
    GpuScenePrimitive values[];
} primitives;
layout(std430, set = 4, binding = 3) readonly buffer Geometries {
    GpuSceneGeometry values[];
} geometries;

mat4 affineMatrix(uint transformIndex) {
    GpuSceneTransform value = transforms.values[transformIndex];
    return mat4(
        vec4(value.row0.x, value.row1.x, value.row2.x, 0.0),
        vec4(value.row0.y, value.row1.y, value.row2.y, 0.0),
        vec4(value.row0.z, value.row1.z, value.row2.z, 0.0),
        vec4(value.row0.w, value.row1.w, value.row2.w, 1.0));
}

#endif
