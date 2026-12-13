#version 450

// M7.11b: the visibility raster's GPU-scene vertex stage. The position is
// computed exactly as gpu_scene_material.vert computes it; the fragment stage
// needs the dense primitive index and (M7.11d) each vertex's index as the draw
// delivered it, read per vertex in the fragment stage (and, for alpha-clipped
// materials, the texture coordinates and vertex colour).

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec4 inColor;
layout(location = 2) in vec3 inNormal;
layout(location = 3) in vec2 inTexCoord0;
layout(location = 4) in vec4 inTangent;
layout(location = 5) in vec2 inTexCoord1;

layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec2 fragTexCoord0;
layout(location = 2) flat out uint fragPrimitive;
layout(location = 3) out vec2 fragTexCoord1;
layout(location = 4) out uint fragVertexIndex;

#include "include/view_uniforms.glsl"
#include "include/gpu_scene_records.glsl"

void main() {
    uint instanceIndex = primitives.values[gl_InstanceIndex].binding.x;
    uvec4 references = instances.values[instanceIndex].references;
    mat4 renderMatrix = affineMatrix(references.x);
    vec4 worldPos = renderMatrix * vec4(inPosition, 1.0);
    gl_Position = ubo.jitteredProjection * ubo.view * worldPos;
    fragColor = inColor;
    fragTexCoord0 = inTexCoord0;
    fragTexCoord1 = inTexCoord1;
    fragPrimitive = uint(gl_InstanceIndex);
    fragVertexIndex = uint(gl_VertexIndex);
}
