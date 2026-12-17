#include "extraction/PostProcessResolve.h"

#include "ecs/Registry.h"
#include "scene/SceneWorld.h"
#include "scene/components/PostProcessComponents.h"
#include "scene/components/TransformComponent.h"
#include "scene/runtime/PostProcessComponentFields.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Iridium {
    namespace {

        [[nodiscard]] bool finite(glm::vec3 value) noexcept {
            return std::isfinite(value.x) && std::isfinite(value.y) &&
                std::isfinite(value.z);
        }

        // The view position in the volume's rigid frame (scale removed, as for
        // reflection probes), or false for a degenerate transform.
        [[nodiscard]] bool rigidLocalPoint(const glm::mat4& worldMatrix,
            glm::vec3 worldPosition, glm::vec3& local) noexcept {
            glm::vec3 axes[3]{ glm::vec3(worldMatrix[0]), glm::vec3(worldMatrix[1]),
                glm::vec3(worldMatrix[2]) };
            for (glm::vec3& axis : axes) {
                const float length = glm::length(axis);
                if (!std::isfinite(length) || length <= 1.0e-12f) return false;
                axis /= length;
            }
            const glm::vec3 delta = worldPosition - glm::vec3(worldMatrix[3]);
            local = { glm::dot(delta, axes[0]), glm::dot(delta, axes[1]),
                glm::dot(delta, axes[2]) };
            return finite(local);
        }

        template <typename T>
        [[nodiscard]] const T* find(const Registry& registry, Entity entity) {
            const auto* pool = registry.findPool<T>();
            return pool && pool->has(entity) ? &pool->get(entity) : nullptr;
        }

    } // namespace

    Color::ColorGrade gradeFromPostGrading(const PostGradingComponent& c) noexcept {
        PostProcessOverrides overrides;
        blendPostEffects(overrides, nullptr, nullptr, 1.0f, &c);
        return overrides.volumeGrade();
    }

    float postProcessVolumeWeight(const PostProcessVolumeComponent& volume,
        const glm::mat4& worldMatrix, glm::vec3 worldPosition) noexcept {
        if (!volume.enabled || !postProcessVolumeValid(volume) || !finite(worldPosition))
            return 0.0f;
        if (volume.shape == PostProcessVolumeShape::Global) return volume.blendWeight;
        glm::vec3 local{};
        if (!rigidLocalPoint(worldMatrix, worldPosition, local)) return 0.0f;
        float outside = 0.0f;  // distance outside the shape (0 inside)
        if (volume.shape == PostProcessVolumeShape::Sphere) {
            outside = (std::max)(0.0f, glm::length(local) - volume.sphereRadiusMeters);
        }
        else {
            const glm::vec3 excess = glm::max(
                glm::abs(local) - volume.boxHalfExtentsMeters, glm::vec3(0.0f));
            outside = glm::length(excess);
        }
        float influence = 0.0f;
        if (outside <= 0.0f) influence = 1.0f;
        else if (volume.blendDistanceMeters > 0.0f)
            influence = std::clamp(1.0f - outside / volume.blendDistanceMeters,
                0.0f, 1.0f);
        return influence * volume.blendWeight;
    }

    void blendPostEffects(PostProcessOverrides& overrides,
        const PostExposureComponent* exposure, const PostBloomComponent* bloom,
        float weight, const PostGradingComponent* grading,
        const PostLensComponent* lens) noexcept {
        if (!(weight > 0.0f)) return;
        weight = (std::min)(weight, 1.0f);
        if (exposure && postExposureValid(*exposure)) {
            if (exposure->overrideCompensation)
                overrides.exposureEv.blend(exposure->compensationEv, weight);
            if (exposure->overrideLimits) {
                overrides.minimumEv100.blend(exposure->minimumEv100, weight);
                overrides.maximumEv100.blend(exposure->maximumEv100, weight);
            }
            if (exposure->overrideSpeeds) {
                overrides.speedUpEvPerSecond.blend(exposure->speedUpEvPerSecond, weight);
                overrides.speedDownEvPerSecond.blend(
                    exposure->speedDownEvPerSecond, weight);
            }
            if (exposure->overridePercentiles) {
                overrides.lowPercentile.blend(exposure->lowPercentile, weight);
                overrides.highPercentile.blend(exposure->highPercentile, weight);
            }
            if (exposure->overrideCentreWeight)
                overrides.centreWeight.blend(exposure->centreWeight, weight);
        }
        if (bloom && postBloomValid(*bloom)) {
            if (bloom->overrideIntensity)
                overrides.bloomIntensity.blend(bloom->intensity, weight);
            if (bloom->overrideRadius) overrides.bloomRadius.blend(bloom->radius, weight);
            if (bloom->overrideThreshold) {
                overrides.bloomThreshold.blend(bloom->threshold, weight);
                overrides.bloomKnee.blend(bloom->knee, weight);
            }
            if (bloom->overrideTint)
                for (int channel = 0; channel < 3; ++channel)
                    overrides.bloomTint[channel].blend(bloom->tint[channel], weight);
        }
        if (grading && postGradingValid(*grading)) {   // M9c C5b
            const PostGradingComponent& g = *grading;
            if (g.overrideWhiteBalance) {
                overrides.gradeMired.blend(1.0e6f / g.temperatureKelvin, weight);
                overrides.gradeTint.blend(g.tint, weight);
            }
            if (g.overrideContrast) overrides.gradeContrast.blend(g.contrast, weight);
            if (g.overrideSaturation) overrides.gradeSaturation.blend(g.saturation, weight);
            for (int c = 0; c < 3; ++c) {
                if (g.overrideCdl) {
                    overrides.gradeSlope[c].blend(g.slope[c], weight);
                    overrides.gradeOffset[c].blend(g.offset[c], weight);
                    overrides.gradePower[c].blend(g.power[c], weight);
                }
                if (g.overrideLiftGammaGain) {
                    overrides.gradeLift[c].blend(g.lift[c], weight);
                    overrides.gradeGamma[c].blend(g.gamma[c], weight);
                    overrides.gradeGain[c].blend(g.gain[c], weight);
                }
            }
            // M9c C5d.
            if (g.overridePerceptual) {
                overrides.gradePerceptualSaturation.blend(g.perceptualSaturation, weight);
                overrides.gradeVibrance.blend(g.vibrance, weight);
            }
            if (g.overrideHueBands) {
                const float bands[Color::HueBandCount][3] = {
                    { g.redHueShift, g.redSaturation, g.redExposure },
                    { g.yellowHueShift, g.yellowSaturation, g.yellowExposure },
                    { g.greenHueShift, g.greenSaturation, g.greenExposure },
                    { g.cyanHueShift, g.cyanSaturation, g.cyanExposure },
                    { g.blueHueShift, g.blueSaturation, g.blueExposure },
                    { g.magentaHueShift, g.magentaSaturation, g.magentaExposure } };
                for (int b = 0; b < Color::HueBandCount; ++b)
                    for (int k = 0; k < 3; ++k)
                        overrides.gradeHueBands[b][k].blend(bands[b][k], weight);
            }
            if (g.overrideLut && !g.lut.isNil()) {   // M9c C5c
                if (overrides.gradeLut != g.lut) {
                    // A different LUT replaces the earlier one (one LUT per view).
                    overrides.gradeLut = g.lut;
                    overrides.gradeLutStrength = {};
                }
                overrides.gradeLutStrength.blend(g.lutStrength, weight);
            }
            if (g.overrideZoneTints) {
                const float tints[3][2] = { { g.shadowTintHue, g.shadowTintStrength },
                    { g.midtoneTintHue, g.midtoneTintStrength },
                    { g.highlightTintHue, g.highlightTintStrength } };
                for (int z = 0; z < 3; ++z) {
                    const float radians = tints[z][0] * (3.14159265f / 180.0f);
                    overrides.gradeZoneTints[z][0].blend(tints[z][1] * std::cos(radians), weight);
                    overrides.gradeZoneTints[z][1].blend(tints[z][1] * std::sin(radians), weight);
                }
            }
        }
        if (lens && postLensValid(*lens)) {   // M9c C9
            if (lens->overrideVignette) {
                overrides.lensVignetteIntensity.blend(lens->vignetteIntensity, weight);
                overrides.lensVignetteFalloff.blend(lens->vignetteFalloff, weight);
            }
            if (lens->overrideChromaticAberration)
                overrides.lensChromaticAberration.blend(lens->chromaticAberrationStrength, weight);
            if (lens->overrideGrain) {
                overrides.lensGrainIntensity.blend(lens->grainIntensity, weight);
                overrides.lensGrainSize.blend(lens->grainSize, weight);
            }
            if (lens->overrideFlare) overrides.lensFlareIntensity.blend(lens->flareIntensity, weight);
        }
    }

    const PostProcessOverrides& PostProcessResolver::resolve(const SceneWorld& world,
        glm::vec3 viewPosition, Entity activeCamera) {
        result_ = PostProcessOverrides{};
        candidates_.clear();
        const Registry& registry = world.registry();
        const auto* volumes = registry.findPool<PostProcessVolumeComponent>();
        const auto* transforms = registry.findPool<TransformComponent>();
        if (volumes) {
            for (size_t index = 0; index < volumes->components.size(); ++index) {
                const Entity entity = volumes->entities[index];
                const glm::mat4 volumeToWorld = transforms && transforms->has(entity)
                    ? transforms->get(entity).worldMatrix : glm::mat4(1.0f);
                const float weight = postProcessVolumeWeight(
                    volumes->components[index], volumeToWorld, viewPosition);
                if (!(weight > 0.0f)) continue;
                Candidate candidate{ .priority = volumes->components[index].priority,
                    .entity = entity, .weight = weight };
                if (const auto uuid = world.identities().persistentId(entity)) {
                    std::memcpy(&candidate.uuidHigh, uuid->bytes().data(), 8);
                    std::memcpy(&candidate.uuidLow, uuid->bytes().data() + 8, 8);
                }
                candidates_.push_back(candidate);
            }
        }
        // Ascending priority; ties by UUID, then by entity index (unsaved
        // entities have no UUID yet), so the order never depends on ECS storage.
        std::sort(candidates_.begin(), candidates_.end(),
            [](const Candidate& a, const Candidate& b) {
                if (a.priority != b.priority) return a.priority < b.priority;
                if (a.uuidHigh != b.uuidHigh) return a.uuidHigh < b.uuidHigh;
                if (a.uuidLow != b.uuidLow) return a.uuidLow < b.uuidLow;
                return a.entity.index() < b.entity.index();
            });
        for (const Candidate& candidate : candidates_) {
            blendPostEffects(result_,
                find<PostExposureComponent>(registry, candidate.entity),
                find<PostBloomComponent>(registry, candidate.entity),
                candidate.weight, find<PostGradingComponent>(registry, candidate.entity),
                find<PostLensComponent>(registry, candidate.entity));
            ++result_.contributors;
        }
        if (!activeCamera.isNull()) {
            const auto* exposure = find<PostExposureComponent>(registry, activeCamera);
            const auto* bloom = find<PostBloomComponent>(registry, activeCamera);
            const auto* grading = find<PostGradingComponent>(registry, activeCamera);
            const auto* lens = find<PostLensComponent>(registry, activeCamera);
            if (exposure || bloom || grading || lens) {
                blendPostEffects(result_, exposure, bloom, 1.0f, grading, lens);
                ++result_.contributors;
            }
        }
        return result_;
    }

} // namespace Iridium
