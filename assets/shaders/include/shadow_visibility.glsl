#ifndef IRIDIUM_SHADOW_VISIBILITY_GLSL
#define IRIDIUM_SHADOW_VISIBILITY_GLSL

// M7.8.3 / ADR-0022 section 7: the one entry point for a light's shadow visibility.
// Deferred lighting, forward and complex-forward materials, transparency and probe
// capture all call iridiumShadowVisibility; none of them picks a shadow technique
// itself. Include after directional_shadow.glsl, spot_shadow.glsl and
// point_shadow.glsl (IRIDIUM_LIGHTING_SET names the shared scene set).
//
// The virtual shadow bindings (32 to 35 of that set) are declared here for every
// consumer, so a consumer that samples pages needs nothing else.

#define VSM_SAMPLE_SET IRIDIUM_LIGHTING_SET
#define VSM_SAMPLE_BINDING_POOL 32
#define VSM_SAMPLE_BINDING_FRAME 33
#define VSM_SAMPLE_BINDING_SLOTS 34
#define VSM_SAMPLE_BINDING_TABLE 35
#include "include/vsm_sample.glsl"

// Visibility of light `lightSlot` at the receiver: 1 lit, 0 shadowed.
// `surfaceToLight` is the unit direction to the light, `viewDepth` the receiver's
// distance along the view (cascade selection).
float iridiumShadowVisibility(uint lightSlot, PackedGpuLight lightRecord,
    IridiumShadowReceiver receiver, vec3 surfaceToLight, float viewDepth) {
    float visibility = iridiumDirectionalShadowVisibility(lightSlot, receiver,
        surfaceToLight, viewDepth);
    uint lightType = floatBitsToUint(lightRecord.shapeMetadata.z) & 3u;
    if (lightType == IRIDIUM_LIGHT_TYPE_SPOT)
        visibility *= iridiumSpotShadowVisibility(lightSlot, lightRecord, receiver,
            surfaceToLight);
    else if (lightType == IRIDIUM_LIGHT_TYPE_POINT)
        visibility *= iridiumPointShadowVisibility(lightSlot, lightRecord, receiver,
            surfaceToLight);
    return visibility;
}

#endif
