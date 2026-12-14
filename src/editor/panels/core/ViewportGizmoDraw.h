#pragma once

// Viewport overlay drawing: world-space lines, rings and boxes projected onto the
// scene image with ImGui draw lists (editor-only; no renderer cost). Shared by the
// selection overlays and the M9c camera and volume gizmos.

#include "imgui.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace Iridium::EditorGizmo {

    struct ViewportProjection {
        glm::mat4 viewProjection{ 1.0f };
        ImVec2 minimum{};
        ImVec2 size{};

        [[nodiscard]] bool project(glm::vec3 world, ImVec2& screen) const {
            const glm::vec4 clip = viewProjection * glm::vec4(world, 1.0f);
            if (!std::isfinite(clip.w) || clip.w <= 0.0001f) return false;
            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            if (!std::isfinite(ndc.x) || !std::isfinite(ndc.y) ||
                !std::isfinite(ndc.z) || std::abs(ndc.x) > 32.0f ||
                std::abs(ndc.y) > 32.0f) {
                return false;
            }
            // Iridium's Vulkan projection already contains the framebuffer Y
            // orientation. Do not apply the OpenGL/ImGuizmo correction here.
            screen = {
                minimum.x + (ndc.x * 0.5f + 0.5f) * size.x,
                minimum.y + (ndc.y * 0.5f + 0.5f) * size.y,
            };
            return true;
        }

        [[nodiscard]] bool projectSegment(glm::vec3 worldA,
            glm::vec3 worldB, ImVec2& screenA, ImVec2& screenB) const {
            const glm::vec4 clipA = viewProjection * glm::vec4(worldA, 1.0f);
            const glm::vec4 clipB = viewProjection * glm::vec4(worldB, 1.0f);
            float minimumT = 0.0f;
            float maximumT = 1.0f;
            constexpr std::array<glm::vec4, 6> ClipPlanes{{
                { 1.0f, 0.0f, 0.0f, 1.0f },
                { -1.0f, 0.0f, 0.0f, 1.0f },
                { 0.0f, 1.0f, 0.0f, 1.0f },
                { 0.0f, -1.0f, 0.0f, 1.0f },
                { 0.0f, 0.0f, 1.0f, 0.0f },
                { 0.0f, 0.0f, -1.0f, 1.0f },
            }};
            for (const glm::vec4& plane : ClipPlanes) {
                const float first = glm::dot(clipA, plane);
                const float second = glm::dot(clipB, plane);
                if (first < 0.0f && second < 0.0f) return false;
                if ((first < 0.0f) != (second < 0.0f)) {
                    const float crossing = first / (first - second);
                    if (first < 0.0f) minimumT = (std::max)(minimumT, crossing);
                    else maximumT = (std::min)(maximumT, crossing);
                    if (minimumT > maximumT) return false;
                }
            }
            const glm::vec4 clippedA = glm::mix(clipA, clipB, minimumT);
            const glm::vec4 clippedB = glm::mix(clipA, clipB, maximumT);
            if (clippedA.w <= 1.0e-5f || clippedB.w <= 1.0e-5f) return false;
            const glm::vec2 ndcA = glm::vec2(clippedA) / clippedA.w;
            const glm::vec2 ndcB = glm::vec2(clippedB) / clippedB.w;
            screenA = {
                minimum.x + (ndcA.x * 0.5f + 0.5f) * size.x,
                minimum.y + (ndcA.y * 0.5f + 0.5f) * size.y,
            };
            screenB = {
                minimum.x + (ndcB.x * 0.5f + 0.5f) * size.x,
                minimum.y + (ndcB.y * 0.5f + 0.5f) * size.y,
            };
            return true;
        }
    };

    inline void drawWorldLine(ImDrawList& drawList,
        const ViewportProjection& projection, glm::vec3 first,
        glm::vec3 second, ImU32 color, float thickness = 1.5f) {
        ImVec2 a{}, b{};
        if (projection.projectSegment(first, second, a, b)) {
            drawList.AddLine(a, b, color, thickness);
        }
    }

    inline void drawWorldRing(ImDrawList& drawList,
        const ViewportProjection& projection, glm::vec3 center,
        glm::vec3 axisA, glm::vec3 axisB, ImU32 color,
        float thickness = 1.5f) {
        constexpr uint32_t Segments = 48;
        glm::vec3 previous = center + axisA;
        for (uint32_t segment = 1; segment <= Segments; ++segment) {
            const float angle = 2.0f * std::numbers::pi_v<float> *
                static_cast<float>(segment) / static_cast<float>(Segments);
            const glm::vec3 current = center + axisA * std::cos(angle) +
                axisB * std::sin(angle);
            drawWorldLine(drawList, projection, previous, current, color,
                thickness);
            previous = current;
        }
    }

    inline void drawWorldBox(ImDrawList& drawList,
        const ViewportProjection& projection, glm::vec3 center,
        glm::vec3 axisX, glm::vec3 axisY, glm::vec3 axisZ,
        glm::vec3 extents, ImU32 color, float thickness = 1.5f) {
        std::array<glm::vec3, 8> corners{};
        for (uint32_t corner = 0; corner < corners.size(); ++corner) {
            corners[corner] = center +
                axisX * extents.x * ((corner & 1u) ? 1.0f : -1.0f) +
                axisY * extents.y * ((corner & 2u) ? 1.0f : -1.0f) +
                axisZ * extents.z * ((corner & 4u) ? 1.0f : -1.0f);
        }
        constexpr std::array<std::array<uint32_t, 2>, 12> Edges{{
            {{0, 1}}, {{2, 3}}, {{4, 5}}, {{6, 7}},
            {{0, 2}}, {{1, 3}}, {{4, 6}}, {{5, 7}},
            {{0, 4}}, {{1, 5}}, {{2, 6}}, {{3, 7}},
        }};
        for (const auto edge : Edges) {
            drawWorldLine(drawList, projection, corners[edge[0]],
                corners[edge[1]], color, thickness);
        }
    }

} // namespace Iridium::EditorGizmo
