#pragma once

// M8.8 candidate (ADR-0020, proposed): a compact copy of the canonical vertex
// (Mesh.h `Vertex`, 72 bytes) for shaders that fetch vertices by address (the
// visibility resolve and the cluster rasterizers). 36 bytes, nine words:
//
//   0-2  position, fp32 (unchanged: positions keep full precision)
//   3    normal, octahedral, two snorm16
//   4    tangent, octahedral: x snorm16 (bits 0-15), y snorm15 (bits 16-30),
//        bit 31 set when the handedness (w) is negative
//   5-6  uv0, fp32 (unchanged: texture coordinates may tile far beyond [0,1])
//   7    colour, four unorm8 (clamped to [0,1])
//   8    uv1, two fp16
//
// Mirrored by iridiumFetchVertex in assets/shaders/include/
// gpu_scene_geometry_access.glsl. What it loses is stated in the ADR.

#include "renderer/rhi/Mesh.h"

#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace Iridium {

    inline constexpr uint32_t CompactVertexWords = 9;
    inline constexpr uint32_t CompactVertexBytes = CompactVertexWords * sizeof(uint32_t);

    // Unit vector to the octahedron's [-1,1] square. A zero or non-finite
    // vector encodes +Z.
    [[nodiscard]] inline glm::vec2 compactVertexOctahedral(glm::vec3 direction) noexcept {
        const float length = glm::length(direction);
        if (!(length > 1.0e-12f) || !std::isfinite(length)) direction = { 0.0f, 0.0f, 1.0f };
        else direction /= length;
        const float sum = std::abs(direction.x) + std::abs(direction.y) + std::abs(direction.z);
        glm::vec2 result = glm::vec2(direction.x, direction.y) / sum;
        if (direction.z < 0.0f) {
            const glm::vec2 folded = (1.0f - glm::abs(glm::vec2(result.y, result.x)));
            result = { result.x >= 0.0f ? folded.x : -folded.x,
                result.y >= 0.0f ? folded.y : -folded.y };
        }
        return result;
    }

    [[nodiscard]] inline glm::vec3 compactVertexDirection(glm::vec2 octahedral) noexcept {
        glm::vec3 direction{ octahedral.x, octahedral.y,
            1.0f - std::abs(octahedral.x) - std::abs(octahedral.y) };
        const float fold = (std::max)(-direction.z, 0.0f);
        direction.x += direction.x >= 0.0f ? -fold : fold;
        direction.y += direction.y >= 0.0f ? -fold : fold;
        return glm::normalize(direction);
    }

    [[nodiscard]] inline std::array<uint32_t, CompactVertexWords> encodeCompactVertex(
        const Vertex& vertex) noexcept {
        std::array<uint32_t, CompactVertexWords> words{};
        std::memcpy(&words[0], &vertex.pos, 3 * sizeof(float));
        words[3] = glm::packSnorm2x16(compactVertexOctahedral(vertex.normal));
        const glm::vec2 tangent = compactVertexOctahedral(glm::vec3(vertex.tangent));
        const uint32_t tangentX = glm::packSnorm2x16(glm::vec2(tangent.x, 0.0f)) & 0xffffu;
        const int32_t tangentY = static_cast<int32_t>(
            std::lround(glm::clamp(tangent.y, -1.0f, 1.0f) * 16383.0f));
        words[4] = tangentX | ((static_cast<uint32_t>(tangentY) & 0x7fffu) << 16u) |
            (vertex.tangent.w < 0.0f ? 0x80000000u : 0u);
        std::memcpy(&words[5], &vertex.uv0, 2 * sizeof(float));
        words[7] = glm::packUnorm4x8(vertex.color);
        words[8] = glm::packHalf2x16(vertex.uv1);
        return words;
    }

    // The shader's decode, for tests.
    [[nodiscard]] inline Vertex decodeCompactVertex(
        const std::array<uint32_t, CompactVertexWords>& words) noexcept {
        Vertex vertex{};
        std::memcpy(&vertex.pos, &words[0], 3 * sizeof(float));
        vertex.normal = compactVertexDirection(glm::unpackSnorm2x16(words[3]));
        const float tangentX = glm::unpackSnorm2x16(words[4] & 0xffffu).x;
        int32_t tangentY = static_cast<int32_t>((words[4] >> 16u) & 0x7fffu);
        if (tangentY >= 0x4000) tangentY -= 0x8000;
        vertex.tangent = glm::vec4(compactVertexDirection(glm::vec2(tangentX,
            glm::clamp(static_cast<float>(tangentY) / 16383.0f, -1.0f, 1.0f))),
            (words[4] & 0x80000000u) != 0u ? -1.0f : 1.0f);
        std::memcpy(&vertex.uv0, &words[5], 2 * sizeof(float));
        vertex.color = glm::unpackUnorm4x8(words[7]);
        vertex.uv1 = glm::unpackHalf2x16(words[8]);
        return vertex;
    }

} // namespace Iridium
