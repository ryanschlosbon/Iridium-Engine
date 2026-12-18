#ifndef IRIDIUM_CANONICAL_GBUFFER_OUTPUTS_GLSL
#define IRIDIUM_CANONICAL_GBUFFER_OUTPUTS_GLSL

// M7.11b: the six G-buffer attachments and their encoding, shared by the
// G-buffer fragment shader and the visibility resolve (factored out of
// canonical_gbuffer_body.glsl unchanged). Requires canonical_surface.glsl.

#if defined(IRIDIUM_PACKED_GBUFFER)
layout(location = 0) out vec2 outNormalF90;
#else
layout(location = 0) out vec4 outNormalF90;
#endif
layout(location = 1) out vec4 outDiffuseAo;
layout(location = 2) out vec4 outEmissive;
layout(location = 3) out vec4 outF0Roughness;
layout(location = 4) out uint outMaterialFlags;
layout(location = 5) out vec2 outVelocity;   // M9.1

void canonicalWriteGBuffer(CanonicalSurface surface, PackedMaterial material,
    uint materialIndex, vec2 velocity) {
#if defined(IRIDIUM_PACKED_GBUFFER)
    vec3 octNormal = surface.normal / (abs(surface.normal.x) + abs(surface.normal.y) +
        abs(surface.normal.z));
    if (octNormal.z < 0.0) {
        octNormal.xy = (1.0 - abs(octNormal.yx)) * sign(octNormal.xy);
    }
    outNormalF90 = octNormal.xy;
#else
    outNormalF90 = vec4(surface.normal, surface.f90);
#endif
    outDiffuseAo = vec4(surface.diffuse, surface.ao);
    outEmissive = vec4(surface.emissive, 0.0);   // already ACEScg (M9d D3)
    outF0Roughness = vec4(surface.f0, clamp(surface.roughness, 0.0, 1.0));
    uint packedFlags = (materialIndex & 0x000fffffu) |
        ((material.featureFlags & 0x000003ffu) << 20u) |
        ((material.closureClass & 0x3u) << 30u);
#if defined(IRIDIUM_PACKED_GBUFFER)
    // Q/C intentionally exercise the frozen 16-bit metadata proposal. The
    // reference comparison rejects any source that cannot survive this truncation.
    outMaterialFlags = packedFlags & 0xffffu;
#else
    outMaterialFlags = packedFlags;
#endif
    outVelocity = velocity;
}

#endif
