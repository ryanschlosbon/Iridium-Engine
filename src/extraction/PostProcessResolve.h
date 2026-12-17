#pragma once

#include "ecs/Entity.h"
#include "renderer/rhi/PostProcessOverrides.h"

#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

namespace Iridium {

    class SceneWorld;
    struct PostProcessVolumeComponent;
    struct PostExposureComponent;
    struct PostBloomComponent;
    struct PostGradingComponent;
    struct PostLensComponent;

    // M9c C1c: weight of a volume at a world position (the volume's rigid world
    // frame: transform scale is ignored; the shape fields size it). 1 inside the
    // shape, falling linearly to 0 at blendDistanceMeters outside it, times
    // blendWeight. Global volumes weigh blendWeight everywhere; disabled or
    // malformed volumes weigh 0.
    [[nodiscard]] float postProcessVolumeWeight(const PostProcessVolumeComponent& volume,
        const glm::mat4& worldMatrix, glm::vec3 worldPosition) noexcept;

    // Blends one contributor's overridden fields into `overrides` at `weight`.
    void blendPostEffects(PostProcessOverrides& overrides,
        const PostExposureComponent* exposure, const PostBloomComponent* bloom,
        float weight, const PostGradingComponent* grading = nullptr,
        const PostLensComponent* lens = nullptr) noexcept;

    // M9c C5d: the grade a grading component's overridden groups describe (identity
    // elsewhere). Its inverse is setPostGradingFromGrade (PostProcessComponentFields.h).
    [[nodiscard]] Color::ColorGrade gradeFromPostGrading(
        const PostGradingComponent& component) noexcept;

    // Resolves the scene's post-process volumes once per view. Volumes blend in
    // ascending priority, ties broken by ascending entity UUID (deterministic and
    // independent of ECS order); the active camera's own effect components apply last
    // at full weight. Steady frames allocate nothing (the candidate buffer is kept).
    class PostProcessResolver {
    public:
        [[nodiscard]] const PostProcessOverrides& resolve(const SceneWorld& world,
            glm::vec3 viewPosition, Entity activeCamera = Entity{});

    private:
        struct Candidate {
            int32_t priority = 0;
            uint64_t uuidHigh = 0;
            uint64_t uuidLow = 0;
            Entity entity{};
            float weight = 0.0f;
        };
        std::vector<Candidate> candidates_;
        PostProcessOverrides result_{};
    };

} // namespace Iridium
