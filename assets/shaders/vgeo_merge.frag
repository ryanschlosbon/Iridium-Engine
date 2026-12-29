#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

// M8.6 (ADR-0019): merges the software rasterizer's per-pixel buffer into the
// visibility raster. For each pixel the compute path won, the triangle name
// is expanded to the standard payload (the primitive index and the three
// vertex-stream indices, read from the cluster data as vgeo_raster.mesh reads
// them) and its depth is written under the pass's depth test, so hardware-
// and software-rasterized surfaces meet in one depth buffer. vgeo.classIndex
// is the pass: the late merge takes only names the late pass wrote (the first
// merge has already written the others).

#include "include/visibility_payload.glsl"
#include "include/vgeo_common.glsl"

layout(std430, set = 5, binding = 7) readonly buffer VgeoSoftwareList {
    uvec2 values[];
} vgeoSoftwareList;
layout(std430, set = 5, binding = 8) buffer VgeoPixels {
    uint64_t values[];
} vgeoPixels;
#include "include/vgeo_software.glsl"

layout(location = 0) out uvec4 outVisibility;

void main() {
    uvec2 pixel = uvec2(gl_FragCoord.xy);
    uint index = pixel.y * vgeo.viewportWidth + pixel.x;
    uint64_t value = vgeoPixels.values[index];
    uint name = uint(value & 0xFFFFFFFFul);
    uint depthBits = uint(value >> 32);
    if (depthBits == VgeoSoftwareEmpty) discard;
    // Consumed: the pixel is empty again for the next pass or frame, so the
    // buffer is never cleared as a whole.
    vgeoPixels.values[index] = 0xFFFFFFFFFFFFFFFFul;
    uint pass = (name & VgeoSoftwarePassBit) != 0u ? 1u : 0u;
    if (pass != (vgeo.classIndex & 1u)) discard;

    uvec2 entry = vgeoSoftwareList.values[pass * vgeo.softwareCapacity +
        (name & VgeoSoftwareEntryMask)];
    VgeoItem item = vgeoItems.values[entry.x];
    VgeoWords words = VgeoWords(item.clusterData);
    VgeoCluster record = vgeoReadCluster(words, entry.y);
    uint triangle = (name >> VgeoSoftwareEntryBits) & 0x7fu;
    uint localIndexBase = words.values[2] + record.localIndexStart;
    uint vertexRefBase = (words.values[1] >> 2u) + record.vertexRefStart;
    uvec3 vertices;
    for (uint corner = 0u; corner < 3u; ++corner) {
        uint byteIndex = localIndexBase + triangle * 3u + corner;
        uint local = (words.values[byteIndex >> 2u] >> ((byteIndex & 3u) * 8u)) & 0xffu;
        vertices[corner] = words.values[vertexRefBase + local] + item.baseVertex;
    }
    outVisibility = iridiumPackVisibility(item.primitiveIndex,
        (name & VgeoSoftwareFrontBit) != 0u, vertices);
    gl_FragDepth = uintBitsToFloat(depthBits);
}
