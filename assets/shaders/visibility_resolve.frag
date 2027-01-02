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
#include "include/vgeo_vertex.glsl"
#include "include/vgeo_debug.glsl"
#include "include/vgeo_tess.glsl"

layout(std430, set = 1, binding = 0) readonly buffer MaterialTable {
    PackedMaterial materials[];
};
layout(set = 1, binding = 1) uniform texture2D materialTextureViews[];
layout(set = 2, binding = 0) uniform sampler materialSamplers[];
layout(set = 3, binding = 0) uniform usampler2D visibilityPayload;

// The interpolated texture coordinates and their screen derivatives (one
// pixel step), set before the surface evaluation samples.
vec2 resolveUv0;
vec2 resolveUv1;
vec2 resolveUv0Dx;
vec2 resolveUv0Dy;
vec2 resolveUv1Dx;
vec2 resolveUv1Dy;

// packedMaterialUv with the gradients carried through the same transform
// (its linear part: scale, then rotation).
vec4 sampleMaterialTexture(PackedMaterial material, uint semantic) {
    vec2 uv = packedMaterialUv(material, semantic, resolveUv0, resolveUv1);
    uvec4 use = material.textureUses[semantic];
    bool second = ((use.w >> 16u) & 0xffu) == 1u;
    vec2 scale = unpackHalf2x16(use.y);
    float rotation = unpackHalf2x16(use.z).x;
    mat2 rotate = mat2(cos(rotation), sin(rotation), -sin(rotation), cos(rotation));
    vec2 uvDx = rotate * ((second ? resolveUv1Dx : resolveUv0Dx) * scale);
    vec2 uvDy = rotate * ((second ? resolveUv1Dy : resolveUv0Dy) * scale);
    uint viewIndex = material.textureIndices[semantic];
    uint samplerIndex = packedMaterialSamplerIndex(material, semantic);
    return textureGrad(sampler2D(
        materialTextureViews[nonuniformEXT(viewIndex)],
        materialSamplers[nonuniformEXT(samplerIndex)]), uv, uvDx, uvDy);
}

#include "include/canonical_surface.glsl"
#include "include/canonical_gbuffer_outputs.glsl"

// Perspective-correct barycentrics of the pixel and their derivatives per
// pixel step, from the three clip-space vertices (Vulkan NDC: y down, as the
// framebuffer). The vertex weights are linear in NDC once divided by w; the
// derivatives are the differences to the neighbouring pixel centres, which is
// what the rasterizer's quad derivatives approximate.
struct ResolveBarycentrics {
    vec3 lambda;
    vec3 ddx;
    vec3 ddy;
};

ResolveBarycentrics resolveBarycentrics(vec4 clip0, vec4 clip1, vec4 clip2,
    vec2 pixelNdc, vec2 extent) {
    vec3 invW = 1.0 / vec3(clip0.w, clip1.w, clip2.w);
    vec2 ndc0 = clip0.xy * invW.x;
    vec2 ndc1 = clip1.xy * invW.y;
    vec2 ndc2 = clip2.xy * invW.z;
    float invDet = 1.0 / determinant(mat2(ndc2 - ndc1, ndc0 - ndc1));
    vec3 ddx = vec3(ndc1.y - ndc2.y, ndc2.y - ndc0.y, ndc0.y - ndc1.y) * invDet * invW;
    vec3 ddy = vec3(ndc2.x - ndc1.x, ndc0.x - ndc2.x, ndc1.x - ndc0.x) * invDet * invW;
    float ddxSum = dot(ddx, vec3(1.0));
    float ddySum = dot(ddy, vec3(1.0));
    vec2 delta = pixelNdc - ndc0;
    float interpInvW = invW.x + delta.x * ddxSum + delta.y * ddySum;
    float interpW = 1.0 / interpInvW;
    ResolveBarycentrics result;
    result.lambda = interpW * (vec3(invW.x, 0.0, 0.0) + delta.x * ddx + delta.y * ddy);
    vec2 pixelStep = 2.0 / extent;
    ddx *= pixelStep.x;
    ddy *= pixelStep.y;
    ddxSum *= pixelStep.x;
    ddySum *= pixelStep.y;
    float interpWdx = 1.0 / (interpInvW + ddxSum);
    float interpWdy = 1.0 / (interpInvW + ddySum);
    result.ddx = interpWdx * (result.lambda * interpInvW + ddx) - result.lambda;
    result.ddy = interpWdy * (result.lambda * interpInvW + ddy) - result.lambda;
    return result;
}

vec2 interpolate2(ResolveBarycentrics b, vec2 a0, vec2 a1, vec2 a2) {
    return b.lambda.x * a0 + b.lambda.y * a1 + b.lambda.z * a2;
}
vec2 interpolate2Dx(ResolveBarycentrics b, vec2 a0, vec2 a1, vec2 a2) {
    return b.ddx.x * a0 + b.ddx.y * a1 + b.ddx.z * a2;
}
vec2 interpolate2Dy(ResolveBarycentrics b, vec2 a0, vec2 a1, vec2 a2) {
    return b.ddy.x * a0 + b.ddy.y * a1 + b.ddy.z * a2;
}

// Resolves one covered pixel. main() calls it only for a non-empty payload, in
// a branch: a discarded invocation can continue as a helper, so no load may
// depend on an empty payload's values.
void resolvePixel(uvec4 payload) {
    GpuScenePrimitive primitive =
        primitives.values[iridiumVisibilityPrimitive(payload)];
    uint materialIndex = primitive.binding.z & 0x000fffffu;
    PackedMaterial material = materials[materialIndex];
    if (material.schemaVersion != MATERIAL_SCHEMA_VERSION) {
        discard;
        return;
    }

    // The payload names the vertices in the primitive's vertex stream, which
    // every LOD of it shares: the base geometry's address serves them all.
    GpuSceneGeometryAddresses addresses =
        geometryAddresses.values[primitive.binding.y];
    uvec3 vertices = iridiumVisibilityVertices(payload);
    IridiumVertex v0;
    IridiumVertex v1;
    IridiumVertex v2;
    if (iridiumVisibilityClusterVertices(payload)) {
        // M8b.3: a cluster draw names its own vertices in the primitive's
        // cluster data.
        VgeoWords words = VgeoWords(addresses.clusters);
        v0 = vgeoFetchVertex(words, vertices.x);
        v1 = vgeoFetchVertex(words, vertices.y);
        v2 = vgeoFetchVertex(words, vertices.z);
    } else {
        v0 = iridiumFetchVertex(addresses, vertices.x);
        v1 = iridiumFetchVertex(addresses, vertices.y);
        v2 = iridiumFetchVertex(addresses, vertices.z);
    }

    // M8b.7 PROTOTYPE: a diced cluster triangle. Rebuild the micro-triangle the
    // raster drew from the base triangle and its index.
    bool diced = iridiumVisibilityClusterVertices(payload) && (payload.x & VgeoTessBit) != 0u;
    float tessAmount = vgeoTessAmount(ubo.renderInfo.w);
    IridiumVertex base0 = v0;
    IridiumVertex base1 = v1;
    IridiumVertex base2 = v2;
    if (diced) {
        ivec2 lattice[3];
        vgeoTessCorners((payload.x >> VgeoTessIndexShift) & 15u, lattice[0], lattice[1], lattice[2]);
        v0 = vgeoTessVertex(base0, base1, base2, lattice[0], tessAmount);
        v1 = vgeoTessVertex(base0, base1, base2, lattice[1], tessAmount);
        v2 = vgeoTessVertex(base0, base1, base2, lattice[2], tessAmount);
    }

    // The vertex stage's transforms (gpu_scene_material.vert).
    uvec4 references = instances.values[primitive.binding.x].references;
    mat4 renderMatrix = affineMatrix(references.x);
    mat4 previousMatrix = affineMatrix(references.y);
    vec4 world0 = renderMatrix * vec4(v0.position, 1.0);
    vec4 world1 = renderMatrix * vec4(v1.position, 1.0);
    vec4 world2 = renderMatrix * vec4(v2.position, 1.0);
    vec4 clip0 = ubo.jitteredProjection * ubo.view * world0;
    vec4 clip1 = ubo.jitteredProjection * ubo.view * world1;
    vec4 clip2 = ubo.jitteredProjection * ubo.view * world2;

    vec2 extent = vec2(textureSize(visibilityPayload, 0));
    vec2 pixelNdc = (gl_FragCoord.xy / extent) * 2.0 - 1.0;
    ResolveBarycentrics bary = resolveBarycentrics(clip0, clip1, clip2, pixelNdc, extent);

    resolveUv0 = interpolate2(bary, v0.uv0, v1.uv0, v2.uv0);
    resolveUv1 = interpolate2(bary, v0.uv1, v1.uv1, v2.uv1);
    resolveUv0Dx = interpolate2Dx(bary, v0.uv0, v1.uv0, v2.uv0);
    resolveUv0Dy = interpolate2Dy(bary, v0.uv0, v1.uv0, v2.uv0);
    resolveUv1Dx = interpolate2Dx(bary, v0.uv1, v1.uv1, v2.uv1);
    resolveUv1Dy = interpolate2Dy(bary, v0.uv1, v1.uv1, v2.uv1);

    vec4 color = bary.lambda.x * v0.color + bary.lambda.y * v1.color +
        bary.lambda.z * v2.color;
    mat3 normalMatrix = transpose(inverse(mat3(renderMatrix)));
    vec3 normal = bary.lambda.x * (normalMatrix * v0.normal) +
        bary.lambda.y * (normalMatrix * v1.normal) +
        bary.lambda.z * (normalMatrix * v2.normal);
    if (diced) {
        // The displaced surface's normal: P' = P + h N over the base triangle's
        // own parameterisation, h's slope by central differences.
        vec3 e1 = mat3(renderMatrix) * (base1.position - base0.position);
        vec3 e2 = mat3(renderMatrix) * (base2.position - base0.position);
        vec2 d1 = base1.uv0 - base0.uv0;
        vec2 d2 = base2.uv0 - base0.uv0;
        float det = d1.x * d2.y - d1.y * d2.x;
        if (abs(det) > 1e-12) {
            vec3 pu = (e1 * d2.y - e2 * d1.y) / det;
            vec3 pv = (e2 * d1.x - e1 * d2.x) / det;
            const float step = 0.001;
            float hu = (vgeoTessHeight(resolveUv0 + vec2(step, 0.0)) -
                vgeoTessHeight(resolveUv0 - vec2(step, 0.0))) * tessAmount / (2.0 * step);
            float hv = (vgeoTessHeight(resolveUv0 + vec2(0.0, step)) -
                vgeoTessHeight(resolveUv0 - vec2(0.0, step))) * tessAmount / (2.0 * step);
            vec3 n = normalize(normal);
            vec3 flat_ = cross(pu, pv);
            vec3 bent = flat_ + hv * cross(pu, n) + hu * cross(n, pv);
            normal = normalize(dot(flat_, n) < 0.0 ? -bent : bent);
        }
    }
    mat3 tangentMatrix = mat3(renderMatrix);
    vec4 tangent = bary.lambda.x * vec4(tangentMatrix * v0.tangent.xyz, v0.tangent.w) +
        bary.lambda.y * vec4(tangentMatrix * v1.tangent.xyz, v1.tangent.w) +
        bary.lambda.z * vec4(tangentMatrix * v2.tangent.xyz, v2.tangent.w);

    CanonicalSurface surface = canonicalEvaluateSurface(material, color, normal,
        tangent, iridiumVisibilityFrontFacing(payload));
    // M8 --geometry-debug triangles: each triangle gets a colour from its
    // three vertex indices, lit as a plain diffuse surface, so triangle size
    // (and with it the level of detail) is visible on either geometry path.
    // M8b.4 clusters, levels, pages: cluster draws by their cluster, DAG level
    // or page (root pages grey), found from the first vertex's place in the
    // primitive's pages; indexed draws stay neutral.
    uint geometryDebug = (ubo.renderInfo.w >> 1u) & 7u;
    if (geometryDebug != 0u) {
        if (geometryDebug == 1u) {
            uint hash = vertices.x * 0x9e3779b1u ^ vertices.y * 0x85ebca77u ^
                vertices.z * 0xc2b2ae3du;
            hash ^= hash >> 15u;
            hash *= 0x2c1b3c6du;
            hash ^= hash >> 12u;
            surface.diffuse = 0.15 + 0.75 * vec3(float(hash & 0xffu),
                float((hash >> 8u) & 0xffu), float((hash >> 16u) & 0xffu)) / 255.0;
        } else {
            surface.diffuse = vec3(0.35);
            if (iridiumVisibilityClusterVertices(payload)) {
                VgeoDebugCluster found = vgeoDebugFindCluster(
                    VgeoWords(addresses.clusters), vertices.x);
                if (!found.found)
                    surface.diffuse = vec3(0.9, 0.0, 0.9);
                else if (geometryDebug == 2u)
                    surface.diffuse = vgeoDebugHashColour(found.cluster + 1u);
                else if (geometryDebug == 3u)
                    surface.diffuse = vgeoDebugLevelColour(found.level);
                else
                    surface.diffuse = found.root ? vec3(0.6)
                        : vgeoDebugHashColour(found.page * 0x85ebca77u + 7u);
            }
        }
        surface.f0 = vec3(0.04);
        surface.roughness = 1.0;
        surface.emissive = vec3(0.0);
    }

    // Motion from the same instance's current and previous transforms.
    mat4 currentViewProjection = ubo.proj * ubo.view;
    vec4 currentClip = bary.lambda.x * (currentViewProjection * world0) +
        bary.lambda.y * (currentViewProjection * world1) +
        bary.lambda.z * (currentViewProjection * world2);
    vec4 previousClip =
        bary.lambda.x * (ubo.previousViewProjection * (previousMatrix * vec4(v0.position, 1.0))) +
        bary.lambda.y * (ubo.previousViewProjection * (previousMatrix * vec4(v1.position, 1.0))) +
        bary.lambda.z * (ubo.previousViewProjection * (previousMatrix * vec4(v2.position, 1.0)));

    canonicalWriteGBuffer(surface, material, materialIndex,
        iridiumMotionVectorFromClips(currentClip, previousClip));
}

void main() {
    uvec4 payload = texelFetch(visibilityPayload, ivec2(gl_FragCoord.xy), 0);
    if (iridiumVisibilityEmpty(payload))
        discard;
    else
        resolvePixel(payload);
}
