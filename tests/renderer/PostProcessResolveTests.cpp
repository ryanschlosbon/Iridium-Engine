// M9c C1c: post-process volume resolution (weights, blending order, determinism,
// camera-attached effects, identity with no volume).
#include "extraction/PostProcessResolve.h"

#include "ecs/Registry.h"
#include "scene/SceneWorld.h"
#include "scene/components/PostProcessComponents.h"
#include "scene/components/TransformComponent.h"
#include "scene/runtime/PostProcessComponentFields.h"
#include "renderer/color/ColorLooks.h"
#include "renderer/rhi/LensEffects.h"

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string_view>

namespace {

#define CHECK(value) do { if (!(value)) { std::cerr << "check failed at " \
    << __LINE__ << ": " #value "\n"; return false; } } while (false)

    [[nodiscard]] bool near(float lhs, float rhs, float tolerance = 1.0e-6f) {
        return std::abs(lhs - rhs) <= tolerance;
    }

    Iridium::SceneEntityUuid uuid(uint8_t last) {
        Iridium::SceneEntityUuid::Bytes bytes{ 0x01, 0x9f, 0xb7, 0xd3, 0x09, 0xc1,
            0x70, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, last };
        return Iridium::SceneEntityUuid(bytes);
    }

    Entity addVolume(Iridium::SceneWorld& world, uint8_t id,
        Iridium::PostProcessVolumeComponent volume, glm::mat4 transform = glm::mat4(1.0f)) {
        const Entity entity = world.createEntity(uuid(id));
        auto& registry = world.registry();
        registry.addComponent<TransformComponent>(entity).worldMatrix = transform;
        registry.addComponent<Iridium::PostProcessVolumeComponent>(entity, volume);
        return entity;
    }

    Iridium::PostBloomComponent bloomIntensity(float value) {
        Iridium::PostBloomComponent bloom{};
        bloom.overrideIntensity = true;
        bloom.intensity = value;
        return bloom;
    }

    bool identityWithoutVolumes() {
        Iridium::SceneWorld world;
        Iridium::PostProcessResolver resolver;
        const auto& overrides = resolver.resolve(world, glm::vec3(1.0f, 2.0f, 3.0f));
        CHECK(overrides.contributors == 0);
        CHECK(overrides.exposureEv.identity() && overrides.bloomIntensity.identity());
        // Applying identity overrides is bit-exact (the frozen route's guarantee).
        Iridium::BloomSettings bloom{};
        bloom.intensity = 0.0891f;
        bloom.radius = 0.6123f;
        const Iridium::BloomSettings applied = overrides.apply(bloom);
        CHECK(std::memcmp(&applied.intensity, &bloom.intensity, sizeof(float)) == 0);
        CHECK(std::memcmp(&applied.radius, &bloom.radius, sizeof(float)) == 0);
        CHECK(overrides.apply(Iridium::AutoExposureSettings{}) ==
            Iridium::AutoExposureSettings{});
        const float ev = 1.024f;
        const float exposure = overrides.exposureEv.apply(ev);
        CHECK(std::memcmp(&exposure, &ev, sizeof(float)) == 0);
        return true;
    }

    bool shapeWeights() {
        Iridium::PostProcessVolumeComponent box{};
        box.shape = Iridium::PostProcessVolumeShape::Box;
        box.boxHalfExtentsMeters = glm::vec3(2.0f, 1.0f, 1.0f);
        box.blendDistanceMeters = 2.0f;
        const glm::mat4 at = glm::translate(glm::mat4(1.0f), glm::vec3(10.0f, 0.0f, 0.0f));
        CHECK(near(Iridium::postProcessVolumeWeight(box, at, { 10.0f, 0.0f, 0.0f }), 1.0f));
        CHECK(near(Iridium::postProcessVolumeWeight(box, at, { 12.0f, 1.0f, 0.0f }), 1.0f));
        CHECK(near(Iridium::postProcessVolumeWeight(box, at, { 13.0f, 0.0f, 0.0f }), 0.5f));
        CHECK(near(Iridium::postProcessVolumeWeight(box, at, { 15.0f, 0.0f, 0.0f }), 0.0f));
        // Transform scale is ignored (rigid frame); rotation is not.
        const glm::mat4 scaled = glm::scale(at, glm::vec3(10.0f));
        CHECK(near(Iridium::postProcessVolumeWeight(box, scaled, { 13.0f, 0.0f, 0.0f }), 0.5f));
        const glm::mat4 turned = glm::rotate(at, glm::radians(90.0f), glm::vec3(0, 1, 0));
        CHECK(near(Iridium::postProcessVolumeWeight(box, turned, { 10.0f, 0.0f, 2.0f }), 1.0f));
        // Turned 90 degrees, world x runs along the box's short (1 m) local axis.
        CHECK(near(Iridium::postProcessVolumeWeight(box, turned, { 12.0f, 0.0f, 0.0f }), 0.5f));
        CHECK(near(Iridium::postProcessVolumeWeight(box, turned, { 13.0f, 0.0f, 0.0f }), 0.0f));
        // Sphere, a zero blend distance (hard edge) and the blend weight.
        Iridium::PostProcessVolumeComponent sphere{};
        sphere.shape = Iridium::PostProcessVolumeShape::Sphere;
        sphere.sphereRadiusMeters = 3.0f;
        sphere.blendDistanceMeters = 0.0f;
        sphere.blendWeight = 0.25f;
        CHECK(near(Iridium::postProcessVolumeWeight(sphere, glm::mat4(1.0f), { 0, 2.9f, 0 }), 0.25f));
        CHECK(near(Iridium::postProcessVolumeWeight(sphere, glm::mat4(1.0f), { 0, 3.1f, 0 }), 0.0f));
        // Global, disabled and invalid volumes.
        Iridium::PostProcessVolumeComponent global{};
        global.blendWeight = 0.75f;
        CHECK(near(Iridium::postProcessVolumeWeight(global, at, { 1e6f, 0, 0 }), 0.75f));
        global.enabled = false;
        CHECK(Iridium::postProcessVolumeWeight(global, at, {}) == 0.0f);
        Iridium::PostProcessVolumeComponent invalid{};
        invalid.blendWeight = 2.0f;
        CHECK(Iridium::postProcessVolumeWeight(invalid, at, {}) == 0.0f);
        return true;
    }

    bool priorityOrderAndPartialOverrides() {
        Iridium::SceneWorld world;
        Iridium::PostProcessVolumeComponent low{};
        low.priority = 0;
        low.blendWeight = 0.5f;
        Iridium::PostProcessVolumeComponent high{};
        high.priority = 5;
        high.blendWeight = 0.5f;
        // Created high first: order must follow priority, not creation.
        const Entity highEntity = addVolume(world, 2, high);
        const Entity lowEntity = addVolume(world, 1, low);
        auto& registry = world.registry();
        registry.addComponent<Iridium::PostBloomComponent>(highEntity, bloomIntensity(0.3f));
        auto lowBloom = bloomIntensity(0.1f);
        lowBloom.overrideRadius = true;
        lowBloom.radius = 0.9f;
        registry.addComponent<Iridium::PostBloomComponent>(lowEntity, lowBloom);
        Iridium::PostProcessResolver resolver;
        const auto& overrides = resolver.resolve(world, {});
        CHECK(overrides.contributors == 2);
        Iridium::BloomSettings base{};
        base.intensity = 0.04f;
        base.radius = 0.6f;
        const auto applied = overrides.apply(base);
        // lerp(lerp(0.04, 0.1, 0.5), 0.3, 0.5) = 0.185 (the reverse order gives 0.135).
        CHECK(near(applied.intensity, 0.185f));
        // Only the low volume overrides the radius: lerp(0.6, 0.9, 0.5).
        CHECK(near(applied.radius, 0.75f));
        // Fields nobody overrides stay identity.
        CHECK(overrides.bloomThreshold.identity() && overrides.exposureEv.identity());
        return true;
    }

    bool deterministicAcrossCreationOrder() {
        const auto build = [](bool reversed) {
            Iridium::SceneWorld world;
            std::array<uint8_t, 4> ids{ 4, 3, 2, 1 };
            if (reversed) ids = { 1, 2, 3, 4 };
            for (const uint8_t id : ids) {
                Iridium::PostProcessVolumeComponent volume{};
                volume.priority = 1;   // all tie: the UUID decides
                volume.blendWeight = 0.3f + 0.1f * static_cast<float>(id);
                const Entity entity = addVolume(world, id, volume);
                Iridium::PostExposureComponent exposure{};
                exposure.overrideCompensation = true;
                exposure.compensationEv = static_cast<float>(id);
                world.registry().addComponent<Iridium::PostExposureComponent>(entity, exposure);
            }
            Iridium::PostProcessResolver resolver;
            return resolver.resolve(world, {});
        };
        const auto first = build(false);
        const auto second = build(true);
        CHECK(std::memcmp(&first.exposureEv, &second.exposureEv,
            sizeof(Iridium::PostOverride)) == 0);
        CHECK(first.contributors == 4);
        return true;
    }

    bool cameraEffectsApplyLast() {
        Iridium::SceneWorld world;
        Iridium::PostProcessVolumeComponent volume{};
        volume.priority = 100;
        const Entity volumeEntity = addVolume(world, 1, volume);
        world.registry().addComponent<Iridium::PostBloomComponent>(volumeEntity,
            bloomIntensity(0.5f));
        const Entity camera = world.createEntity(uuid(9));
        world.registry().addComponent<Iridium::PostBloomComponent>(camera,
            bloomIntensity(0.02f));
        Iridium::PostProcessResolver resolver;
        const auto& overrides = resolver.resolve(world, {}, camera);
        CHECK(overrides.contributors == 2);
        CHECK(near(overrides.apply(Iridium::BloomSettings{}).intensity, 0.02f));
        // Reusing the resolver gives the same result (state is reset per resolve).
        const auto again = resolver.resolve(world, {}, camera);
        CHECK(std::memcmp(&again.bloomIntensity, &overrides.bloomIntensity,
            sizeof(Iridium::PostOverride)) == 0);
        return true;
    }

    // M9c C5b: grading blends per group from the identity grade; white balance in
    // mireds; the camera's grade applies last; no grading volume = the identity.
    bool gradingBlends() {
        Iridium::SceneWorld world;
        Iridium::PostProcessVolumeComponent volume{};
        volume.blendWeight = 0.5f;
        const Entity entity = addVolume(world, 1, volume);
        Iridium::PostGradingComponent grading{};
        grading.overrideContrast = true;
        grading.contrast = 2.0f;
        grading.overrideWhiteBalance = true;
        grading.temperatureKelvin = 3200.0f;
        grading.saturation = 3.0f;   // not overridden: ignored
        world.registry().addComponent<Iridium::PostGradingComponent>(entity, grading);
        Iridium::PostProcessResolver resolver;
        Iridium::PostProcessOverrides overrides = resolver.resolve(world, {});
        Iridium::Color::ColorGrade g = overrides.volumeGrade();
        CHECK(near(g.contrast, 1.5f, 1e-5f));
        CHECK(g.saturation == 1.0f && g.slope == glm::vec3(1.0f));
        const float mired = 0.5f * (1.0e6f / 6504.0f) + 0.5f * (1.0e6f / 3200.0f);
        CHECK(near(g.temperatureKelvin, 1.0e6f / mired, 0.5f));
        // The camera's own grade overrides at full weight.
        const Entity camera = world.createEntity(uuid(9));
        Iridium::PostGradingComponent cameraGrade{};
        cameraGrade.overrideContrast = true;
        cameraGrade.contrast = 0.8f;
        world.registry().addComponent<Iridium::PostGradingComponent>(camera, cameraGrade);
        overrides = resolver.resolve(world, {}, camera);
        CHECK(near(overrides.volumeGrade().contrast, 0.8f, 1e-6f));
        // No volume: exactly the identity (the table stays off).
        Iridium::SceneWorld empty;
        CHECK(resolver.resolve(empty, {}).volumeGrade().isIdentity());
        return true;
    }

    // M9c C5d: perceptual groups blend from identity; zone tints blend as OKLab
    // (a, b) vectors, so two opposite hues cancel instead of sweeping between them;
    // a look applied to a component reads back as the look.
    bool perceptualGradingBlends() {
        Iridium::SceneWorld world;
        Iridium::PostProcessVolumeComponent half{};
        half.blendWeight = 0.5f;
        const Entity entity = addVolume(world, 1, half);
        Iridium::PostGradingComponent grading{};
        grading.overridePerceptual = true;
        grading.vibrance = 0.6f;
        grading.overrideHueBands = true;
        grading.greenSaturation = 0.0f;
        grading.overrideZoneTints = true;
        grading.shadowTintHue = 30.0f;
        grading.shadowTintStrength = 0.4f;
        world.registry().addComponent<Iridium::PostGradingComponent>(entity, grading);
        Iridium::PostProcessResolver resolver;
        Iridium::Color::ColorGrade g = resolver.resolve(world, {}).volumeGrade();
        CHECK(near(g.vibrance, 0.3f, 1e-6f));
        CHECK(near(g.hueBands[2].saturation, 0.5f, 1e-6f));
        CHECK(near(g.hueBands[0].saturation, 1.0f, 1e-6f));
        CHECK(near(g.shadowTint.hueDegrees, 30.0f, 1e-3f));
        CHECK(near(g.shadowTint.strength, 0.2f, 1e-5f));
        // An opposite tint at equal weight cancels.
        Iridium::PostProcessOverrides overrides;
        Iridium::PostGradingComponent warm{}, cool{};
        warm.overrideZoneTints = cool.overrideZoneTints = true;
        warm.highlightTintHue = 60.0f;
        warm.highlightTintStrength = 0.3f;
        cool.highlightTintHue = 240.0f;
        cool.highlightTintStrength = 0.3f;
        Iridium::blendPostEffects(overrides, nullptr, nullptr, 1.0f, &warm);
        Iridium::blendPostEffects(overrides, nullptr, nullptr, 0.5f, &cool);
        CHECK(near(overrides.volumeGrade().highlightTint.strength, 0.0f, 1e-6f));
        // M9c C5c: a look LUT fades in with its volume's weight; a later contributor
        // with a different LUT replaces it.
        {
            const Iridium::AssetGuid lutA = *Iridium::AssetGuid::parse("01890f4c-0000-7000-8000-00000000c5ca");
            const Iridium::AssetGuid lutB = *Iridium::AssetGuid::parse("01890f4c-0000-7000-8000-00000000c5cb");
            Iridium::PostProcessOverrides lut;
            Iridium::PostGradingComponent first{}, second{};
            first.overrideLut = second.overrideLut = true;
            first.lut = lutA;
            first.lutStrength = 0.8f;
            Iridium::blendPostEffects(lut, nullptr, nullptr, 0.5f, &first);
            Iridium::Color::ColorGrade fade = lut.volumeGrade();
            CHECK(fade.lut == lutA && near(fade.lutStrength, 0.4f, 1e-6f));
            second.lut = lutB;
            Iridium::blendPostEffects(lut, nullptr, nullptr, 1.0f, &second);
            fade = lut.volumeGrade();
            CHECK(fade.lut == lutB && near(fade.lutStrength, 1.0f, 1e-6f));
            Iridium::PostProcessOverrides none;
            CHECK(none.volumeGrade().isIdentity());
        }
        // Look round trip through the component.
        for (const Iridium::Color::ColorLook& look : Iridium::Color::builtInLooks()) {
            Iridium::PostGradingComponent c{};
            Iridium::setPostGradingFromGrade(c, look.grade);
            CHECK(Iridium::postGradingValid(c));
            const Iridium::Color::ColorGrade back = Iridium::gradeFromPostGrading(c);
            CHECK(near(back.contrast, look.grade.contrast, 1e-5f));
            CHECK(near(back.perceptualSaturation, look.grade.perceptualSaturation, 1e-5f));
            CHECK(near(back.shadowTint.strength, look.grade.shadowTint.strength, 1e-5f));
            CHECK(near(back.temperatureKelvin, look.grade.temperatureKelvin, 0.5f));
        }
        return true;
    }

    // M9c C9: lens overrides start from the project's effective values (an effect
    // switched off has strength 0), so a volume can switch an effect on locally;
    // no volume leaves the effects exactly as authored.
    bool lensEffectsBlend() {
        Iridium::LensEffectsSettings project{};
        project.filmGrain = true;
        project.grainIntensity = 0.4f;
        Iridium::SceneWorld world;
        Iridium::PostProcessResolver resolver;
        Iridium::LensEffectsSettings resolved =
            resolver.resolve(world, {}).apply(project);
        CHECK(resolved.filmGrain && resolved.grainIntensity == 0.4f &&
            resolved.grainSize == project.grainSize && !resolved.vignette &&
            !resolved.chromaticAberration);
        Iridium::PostProcessVolumeComponent volume{};
        volume.blendWeight = 0.5f;
        const Entity entity = addVolume(world, 1, volume);
        Iridium::PostLensComponent lens{};
        lens.overrideChromaticAberration = true;
        lens.chromaticAberrationStrength = 1.0f;
        lens.overrideGrain = true;
        lens.grainIntensity = 0.0f;
        lens.grainSize = 3.0f;
        lens.vignetteIntensity = 2.0f;   // not overridden: ignored
        world.registry().addComponent<Iridium::PostLensComponent>(entity, lens);
        resolved = resolver.resolve(world, {}).apply(project);
        CHECK(resolved.chromaticAberration);
        CHECK(near(resolved.chromaticAberrationStrength, 0.5f));
        CHECK(resolved.filmGrain && near(resolved.grainIntensity, 0.2f));
        CHECK(near(resolved.grainSize, 2.0f));
        CHECK(!resolved.vignette && resolved.vignetteIntensity == 0.0f);
        // The camera's own lens component applies last at full weight: grain off.
        const Entity camera = world.createEntity(uuid(9));
        world.registry().addComponent<Iridium::PostLensComponent>(camera, lens);
        resolved = resolver.resolve(world, {}, camera).apply(project);
        CHECK(!resolved.filmGrain && near(resolved.chromaticAberrationStrength, 1.0f));
        return true;
    }

    // M9c C9: the lens terms (output.frag's IRIDIUM_LENS twin).
    bool lensTerms() {
        namespace L = Iridium::Lens;
        // Chromatic aberration: every channel has weight at 3 and 16 samples, so the
        // per-channel normalisation keeps neutrals neutral.
        for (uint32_t count : { 3u, 5u, 16u }) {
            std::array<float, 3> sum{};
            for (uint32_t i = 0; i < count; ++i) {
                const auto w = L::spectralWeight((static_cast<float>(i) + 0.5f) /
                    static_cast<float>(count));
                for (int c = 0; c < 3; ++c) sum[c] += w[c];
            }
            CHECK(sum[0] > 0.5f && sum[1] > 0.5f && sum[2] > 0.5f);
        }
        // The red end weighs red; the blue end blue.
        CHECK(L::spectralWeight(0.95f)[0] > L::spectralWeight(0.95f)[2]);
        CHECK(L::spectralWeight(0.05f)[2] > L::spectralWeight(0.05f)[0]);
        // Natural vignette: 1 on axis, cos^4 alone once stopped down, more falloff wide
        // open, monotone with the field angle.
        CHECK(L::naturalVignette(0.0f, 1.4f) == 1.0f);
        const float t = 0.845f;   // the 16:9 corner at a 45 degree vertical field of view
        const float cos4 = std::pow(1.0f / (1.0f + t * t), 2.0f);
        CHECK(near(L::naturalVignette(t, 5.6f), cos4, 1e-6f));
        CHECK(L::naturalVignette(t, 1.4f) < 0.8f * cos4 && L::naturalVignette(t, 1.4f) > 0.5f * cos4);
        float previous = 1.0f;
        for (float tan = 0.05f; tan < 1.5f; tan += 0.05f) {
            const float v = L::naturalVignette(tan, 2.0f);
            CHECK(v <= previous);
            previous = v;
        }
        CHECK(near(L::circleOverlap(1.0f, 0.0f), 1.0f) && L::circleOverlap(0.5f, 2.0f) == 0.0f);
        // Stylistic vignette: exactly 1 at the centre, the stops at the corner.
        CHECK(L::stylisticVignette(0.0f, 0.0f, 16.0f / 9.0f, 1.0f, 2.5f, 1.0f) == 1.0f);
        CHECK(near(L::stylisticVignette(1.0f, 1.0f, 16.0f / 9.0f, 1.5f, 2.5f, 1.0f), std::exp2(-1.5f), 1e-5f));
        CHECK(near(L::stylisticVignette(-1.0f, 1.0f, 16.0f / 9.0f, 1.5f, 2.5f, 0.0f), std::exp2(-1.5f), 1e-5f));
        // Every effect off: inactive (the default output shader runs).
        const Iridium::LensEffectsSettings off{};
        CHECK(!L::shaderParameters(off, {}, 0.7f, 0.4f, 3840, 2160, 7).active);
        Iridium::PhysicalLensInputs physical{};
        physical.vignette = true;
        CHECK(L::shaderParameters(off, physical, 0.7f, 0.4f, 3840, 2160, 7).active);
        Iridium::LensEffectsSettings grain{};
        grain.filmGrain = true;
        const auto p = L::shaderParameters(grain, {}, 0.7f, 0.4f, 3840, 2160, 7);
        CHECK(p.active && near(p.c[1], 2.0f) && near(p.c[0], 0.15f));
        return true;
    }

} // namespace

int main() {
    const std::array tests{
        std::pair{ "identity without volumes", identityWithoutVolumes },
        std::pair{ "shape weights", shapeWeights },
        std::pair{ "priority order and partial overrides", priorityOrderAndPartialOverrides },
        std::pair{ "deterministic across creation order", deterministicAcrossCreationOrder },
        std::pair{ "camera effects apply last", cameraEffectsApplyLast },
        std::pair{ "grading blends", gradingBlends },
        std::pair{ "perceptual grading blends", perceptualGradingBlends },
        std::pair{ "lens effects blend", lensEffectsBlend },   // M9c C9
        std::pair{ "lens terms", lensTerms },
    };
    for (const auto& [name, run] : tests) {
        if (!run()) { std::cerr << "[FAIL] " << name << '\n'; return 1; }
        std::cout << "[PASS] " << name << '\n';
    }
    return 0;
}
