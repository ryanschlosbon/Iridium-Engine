#version 460

// M8.8 candidate (ADR-0006 decision point 5): fused visibility-to-lighting.
// One full-screen pass in place of the deferred lighting pass. On a fused
// frame it reads the visibility payload, evaluates the covering triangle's
// surface exactly as the visibility resolve does (visibility_surface.glsl) and
// lights it with the deferred pass's own function (canonical_lighting_body
// .glsl), without the surface passing through the G-buffer attachments; it
// also writes the pixel's velocity, which the skipped resolve would have. On
// any other frame (a debug view, or surfaces drawn straight into the
// G-buffer) it is the deferred lighting pass: it decodes the G-buffer, and the
// pipeline masks the velocity attachment.

#extension GL_EXT_nonuniform_qualifier : require
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require

#include "include/view_uniforms.glsl"
#include "include/scene_color.glsl"
#include "include/packed_material.glsl"
#include "include/material_normal.glsl"
#include "include/motion_vectors.glsl"
#include "include/visibility_payload.glsl"
#include "include/gpu_scene_records.glsl"
#include "include/gpu_scene_geometry_access.glsl"
#include "include/visibility_surface.glsl"

#define IRIDIUM_LIGHTING_SET 5
#define IRIDIUM_LIGHTING_NO_MAIN 1
#include "include/canonical_lighting_body.glsl"

layout(location = 1) out vec2 outVelocity;

void main() {
    float rawDepth = texture(gDepth, fragTexCoord).r;
    outVelocity = vec2(0.0);
    // debugView.y: this frame is fused (the resolve did not run).
    if (push.debugView.y == 0) {
        vec4 normalF90 = texture(gNormalF90, fragTexCoord);
        vec4 diffuseAo = texture(gDiffuseAo, fragTexCoord);
        vec4 f0Roughness = texture(gF0Roughness, fragTexCoord);
        vec3 emissive = max(texture(gEmissive, fragTexCoord).rgb, vec3(0.0));
        uint materialFlags = texelFetch(gMaterialFlags, ivec2(gl_FragCoord.xy), 0).r;
        outColor = canonicalLightSurface(rawDepth, normalize(normalF90.xyz),
            diffuseAo.rgb, clamp(diffuseAo.a, 0.0, 1.0), f0Roughness.rgb,
            clamp(f0Roughness.a, 0.0, 1.0), vec3(clamp(normalF90.a, 0.0, 1.0)),
            emissive, materialFlags);
        return;
    }
    uvec4 payload = texelFetch(visibilityPayload, ivec2(gl_FragCoord.xy), 0);
    if (iridiumVisibilityEmpty(payload)) {
        // No surface: the sky (a fused frame has no other opaque writer
        // before this pass, so the depth here is the far plane).
        outColor = canonicalLightSurface(1.0, vec3(0.0, 0.0, 1.0), vec3(0.0), 1.0,
            vec3(0.0), 1.0, vec3(1.0), vec3(0.0), 0u);
        return;
    }
    CanonicalSurface surface;
    PackedMaterial material;
    uint materialIndex;
    vec2 velocity;
    if (!visibilityEvaluateSurface(payload, surface, material, materialIndex, velocity)) {
        // As a pixel the resolve discards: the cleared (black) surface.
        outColor = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    outVelocity = velocity;
    // The values the G-buffer would carry (canonical_gbuffer_outputs.glsl),
    // at full precision.
    uint materialFlags = (materialIndex & 0x000fffffu) |
        ((material.featureFlags & 0x000003ffu) << 20u) |
        ((material.closureClass & 0x3u) << 30u);
    outColor = canonicalLightSurface(rawDepth, normalize(surface.normal),
        surface.diffuse, clamp(surface.ao, 0.0, 1.0), surface.f0,
        clamp(surface.roughness, 0.0, 1.0), vec3(clamp(surface.f90, 0.0, 1.0)),
        max(surface.emissive, vec3(0.0)), materialFlags);
}
