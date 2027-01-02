#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace Iridium {

    enum class RenderDebugView : uint32_t {
        Final = 0,
        BaseColor = 1,
        Normal = 2,
        Roughness = 3,
        Metallic = 4,
        Emissive = 5,
        Depth = 6,
        AmbientOcclusion = 7,
        F0 = 8,
        F90 = 9,
        MaterialId = 10,
        MaterialFlags = 11,
        ClosureClass = 12,
        ClusterOccupancy = 13,
        ClusterOverflow = 14,
        DirectLighting = 15,
        ShadowCascade = 16,
        ShadowVisibility = 17,
        TransparencyClass = 18,
        TransparencyFallback = 19,
        TransparencyInterval = 20,
        TransparencyPyramidMip = 21,
        TransparencyLayers = 22,
        TransparencyOverflow = 23,
        MotionVectors = 24,   // M9.1
        ShadowPenumbra = 25,
        ShadowTexelDensity = 26,
        AlbedoPlausibility = 27,   // M9d D3
        ShadowVirtual = 28,        // M7.8.3
        ShadowVirtualPages = 29,   // M7.8.3
    };

    [[nodiscard]] constexpr std::string_view renderDebugViewName(RenderDebugView view) noexcept {
        switch (view) {
        case RenderDebugView::Final: return "final";
        case RenderDebugView::BaseColor: return "base-color";
        case RenderDebugView::Normal: return "normal";
        case RenderDebugView::Roughness: return "roughness";
        case RenderDebugView::Metallic: return "metallic";
        case RenderDebugView::Emissive: return "emissive";
        case RenderDebugView::Depth: return "depth";
        case RenderDebugView::AmbientOcclusion: return "ao";
        case RenderDebugView::F0: return "f0";
        case RenderDebugView::F90: return "f90";
        case RenderDebugView::MaterialId: return "material-id";
        case RenderDebugView::MaterialFlags: return "material-flags";
        case RenderDebugView::ClosureClass: return "closure-class";
        case RenderDebugView::ClusterOccupancy: return "cluster-occupancy";
        case RenderDebugView::ClusterOverflow: return "cluster-overflow";
        case RenderDebugView::DirectLighting: return "direct-lighting";
        case RenderDebugView::ShadowCascade: return "shadow-cascade";
        case RenderDebugView::ShadowVisibility: return "shadow-visibility";
        case RenderDebugView::TransparencyClass: return "transparency-class";
        case RenderDebugView::TransparencyFallback: return "transparency-fallback";
        case RenderDebugView::TransparencyInterval: return "transparency-interval";
        case RenderDebugView::TransparencyPyramidMip: return "transparency-pyramid-mip";
        case RenderDebugView::TransparencyLayers: return "transparency-layers";
        case RenderDebugView::TransparencyOverflow: return "transparency-overflow";
        case RenderDebugView::MotionVectors: return "motion-vectors";
        case RenderDebugView::ShadowPenumbra: return "shadow-penumbra";
        case RenderDebugView::ShadowTexelDensity: return "shadow-texel-density";
        case RenderDebugView::AlbedoPlausibility: return "albedo-check";
        case RenderDebugView::ShadowVirtual: return "shadow-virtual";
        case RenderDebugView::ShadowVirtualPages: return "shadow-virtual-pages";
        }
        return "unknown";
    }

    [[nodiscard]] constexpr std::optional<RenderDebugView> parseRenderDebugView(
        std::string_view name) noexcept {
        if (name == "final") return RenderDebugView::Final;
        if (name == "base-color" || name == "basecolor" || name == "albedo") {
            return RenderDebugView::BaseColor;
        }
        if (name == "normal" || name == "normals") return RenderDebugView::Normal;
        if (name == "roughness") return RenderDebugView::Roughness;
        if (name == "metallic") return RenderDebugView::Metallic;
        if (name == "emissive") return RenderDebugView::Emissive;
        if (name == "depth") return RenderDebugView::Depth;
        if (name == "ao" || name == "ambient-occlusion") return RenderDebugView::AmbientOcclusion;
        if (name == "f0") return RenderDebugView::F0;
        if (name == "f90") return RenderDebugView::F90;
        if (name == "material-id") return RenderDebugView::MaterialId;
        if (name == "material-flags") return RenderDebugView::MaterialFlags;
        if (name == "closure" || name == "closure-class") return RenderDebugView::ClosureClass;
        if (name == "cluster" || name == "cluster-occupancy")
            return RenderDebugView::ClusterOccupancy;
        if (name == "cluster-overflow") return RenderDebugView::ClusterOverflow;
        if (name == "direct" || name == "direct-lighting")
            return RenderDebugView::DirectLighting;
        if (name == "shadow-cascade" || name == "cascades")
            return RenderDebugView::ShadowCascade;
        if (name == "shadow-visibility" || name == "shadows")
            return RenderDebugView::ShadowVisibility;
        if (name == "transparency" || name == "transparency-class")
            return RenderDebugView::TransparencyClass;
        if (name == "transparency-fallback" || name == "transparency-fallbacks")
            return RenderDebugView::TransparencyFallback;
        if (name == "transparency-interval" || name == "transparency-intervals")
            return RenderDebugView::TransparencyInterval;
        if (name == "transparency-pyramid-mip" || name == "transparency-mip")
            return RenderDebugView::TransparencyPyramidMip;
        if (name == "transparency-layers" || name == "transparency-layer-count")
            return RenderDebugView::TransparencyLayers;
        if (name == "transparency-overflow")
            return RenderDebugView::TransparencyOverflow;
        if (name == "motion-vectors" || name == "velocity")
            return RenderDebugView::MotionVectors;
        if (name == "shadow-penumbra" || name == "penumbra")
            return RenderDebugView::ShadowPenumbra;
        if (name == "shadow-texel-density" || name == "shadow-texels")
            return RenderDebugView::ShadowTexelDensity;
        if (name == "albedo-check" || name == "albedo-plausibility" || name == "pbr-validate")
            return RenderDebugView::AlbedoPlausibility;
        if (name == "shadow-virtual" || name == "vsm") return RenderDebugView::ShadowVirtual;
        if (name == "shadow-virtual-pages" || name == "vsm-pages")
            return RenderDebugView::ShadowVirtualPages;
        return std::nullopt;
    }

    [[nodiscard]] constexpr std::string_view renderDebugViewDescription(
        RenderDebugView view) noexcept {
        switch (view) {
        case RenderDebugView::Final:
            return "scene-linear composition mapped once by the final output pass";
        case RenderDebugView::BaseColor:
            return "canonical diffuse albedo for deferred materials; source base color for complex forward materials";
        case RenderDebugView::Normal:
            return "decoded opaque world normal remapped from [-1,1] to [0,1]";
        case RenderDebugView::Roughness:
            return "opaque G-buffer perceptual roughness as linear grayscale";
        case RenderDebugView::Metallic:
            return "source metallic for complex forward materials; deferred canonical closures store RGB F0 instead";
        case RenderDebugView::Emissive:
            return "opaque scene-linear ACEScg/AP1 emissive routed through final output";
        case RenderDebugView::Depth:
            return "raw non-linear Vulkan device depth in [0,1]";
        case RenderDebugView::AmbientOcclusion:
            return "canonical opaque ambient-occlusion multiplier";
        case RenderDebugView::F0:
            return "canonical opaque RGB normal-incidence reflectance";
        case RenderDebugView::F90:
            return "canonical opaque scalar grazing reflectance";
        case RenderDebugView::MaterialId:
            return "stable frame-local packed material index, hash-colored";
        case RenderDebugView::MaterialFlags:
            return "canonical material feature flags, hash-colored";
        case RenderDebugView::ClosureClass:
            return "compiled closure class, hash-colored";
        case RenderDebugView::ClusterOccupancy:
            return "shared local-light cluster occupancy, blue through red at the 256-light limit";
        case RenderDebugView::ClusterOverflow:
            return "magenta when the shared cluster product uses deterministic top-64 fallback";
        case RenderDebugView::DirectLighting:
            return "scene-linear direct-light contribution from authored directional, point, and spot lights only";
        case RenderDebugView::ShadowCascade:
            return "directional shadow cascade selection; red, green, blue, then yellow, with black for an unpublished cascade";
        case RenderDebugView::ShadowVisibility:
            return "minimum filtered visibility across contributing directional, spot, and point shadows; black blocked through white visible";
        case RenderDebugView::TransparencyClass:
            return "resolved transparency execution class: gray opaque, green alpha clip, cyan sorted surface, blue thin glass, orange layered glass, and purple weighted OIT";
        case RenderDebugView::TransparencyFallback:
            return "compiled transparency policy state: magenta compatibility fallback, amber sanitized policy, and dark green accepted policy";
        case RenderDebugView::TransparencyInterval:
            return "measured or authored optical interval: black means unavailable, blue is thin, cyan-to-yellow is thicker, and red approaches the authored cap";
        case RenderDebugView::TransparencyPyramidMip:
            return "actual rough-refraction pyramid selection: blue-to-yellow is low-to-high mip, red is off-screen, amber is foreground rejection, and cyan is residual mip zero";
        case RenderDebugView::TransparencyLayers:
            return "retained transparency capacity: gray single surface, cyan Ordinary2, orange Hero4, pink Cinematic8, and purple weighted OIT";
        case RenderDebugView::TransparencyOverflow:
            return "pixel-local bounded-layer state: dark green accepted, amber saturated retained prefix, and magenta residual-tail composition";
        case RenderDebugView::MotionVectors:
            return "per-pixel motion of opaque surfaces (current minus previous unjittered position): hue is direction, brightness is log2 pixels moved (white at 64 px), black is no motion, magenta is no previous position";
        case RenderDebugView::ShadowPenumbra:
            return "contact-hardening penumbra radius of the shadowed light giving the most direct light at each pixel (directional, spot or point; deferred surfaces, forward surfaces show dark gray), in the texels its filter works in (directional primary cascade, spot atlas, point cube face): blue <=1, cyan <=2 (up to 2 the smooth B-spline filter, blending into the stochastic disk from 1.5), green <=4, yellow <=8, orange <=16, red <=32, magenta above, white where the maximum radius clamps; near-black means the blocker search found nothing, gray means contact hardening is off";
        case RenderDebugView::ShadowTexelDensity:
            return "checkerboard of the shadow texels of the shadowed light giving the most direct light at each pixel (directional primary cascade, spot atlas, point cube face; deferred and forward surfaces), tinted by the screen pixels one texel spans along its most stretched axis: blue <=1, cyan <=2, green <=4, yellow <=8, orange <=16, red <=32, magenta above; black where no shadowed light reaches the surface";
        case RenderDebugView::AlbedoPlausibility:
            return "surface colours no real material has: grey is in range; blue a non-metal darker than 30 sRGB, dim cyan darker than the strict 50 sRGB only, red brighter than 240 sRGB; orange a metal reflecting less than 180 sRGB (check: raw metal reflects more, dirty metal may not)";
        case RenderDebugView::ShadowVirtual:
            return "virtual shadow map visibility of the shadowed directional light, one unfiltered tap through the page table (deferred surfaces; needs the virtual shadow representation): white lit, black shadowed, magenta where no resident page covers the surface, dark blue where the representation is off";
        case RenderDebugView::ShadowVirtualPages:
            return "virtual shadow pages under each pixel (deferred surfaces; needs the virtual shadow representation): hue is the clip level sampled, a dark grid marks page borders, brighter where the level sampled is coarser than the one asked for, magenta where no resident page covers the surface";
        }
        return "unknown debug-view semantics";
    }

} // namespace Iridium
