#version 460

// M7.11b: the visibility resolve. One full-screen pass reads the visibility
// payload (M7.11d: primitive and vertex indices), reconstructs the covering
// triangle's attributes with perspective-
// correct barycentrics and their analytic screen derivatives, evaluates the
// standard surface (canonical_surface.glsl, textureGrad) and writes the six
// G-buffer attachments exactly as the G-buffer pass encodes them. Empty pixels
// are discarded and keep the attachments' clear values. Depth is the
// visibility raster's; this pass does not write it.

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
#include "include/canonical_gbuffer_outputs.glsl"

void resolvePixel(uvec4 payload) {
    CanonicalSurface surface;
    PackedMaterial material;
    uint materialIndex;
    vec2 velocity;
    if (!visibilityEvaluateSurface(payload, surface, material, materialIndex, velocity)) {
        discard;
        return;
    }
    canonicalWriteGBuffer(surface, material, materialIndex, velocity);
}

void main() {
    uvec4 payload = texelFetch(visibilityPayload, ivec2(gl_FragCoord.xy), 0);
    if (iridiumVisibilityEmpty(payload))
        discard;
    else
        resolvePixel(payload);
}
