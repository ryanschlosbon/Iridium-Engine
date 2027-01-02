#pragma once

// M7R R3c.11: one frame's render inputs, submitted once with
// IRenderBackend::submitFrame between beginFrame and endFrame.
//
// Every span and pointer is non-owning and only has to stay valid until
// submitFrame returns; callers build the frame from storage they reuse, so a
// steady frame allocates nothing. The backend records the frame in a fixed
// stage order (shadows, probe captures, main-view G-buffer, lighting,
// forward and transparency, output transform, UI) and reports the end of the
// stages a caller may observe through IRenderFrameStageObserver, inside
// submitFrame, so caller-side bookkeeping and profile counters keep their
// place relative to the backend's own work.
//
// The GPU-scene tables are not part of the frame: publishGpuScene runs right
// after beginFrame because shadow-caster revisions, queried while the frame
// is extracted, read the slot's published mirror.

#include "renderer/rhi/DisplayCalibrationPattern.h"
#include "renderer/rhi/PostProcessOverrides.h"
#include "DrawPacket.h"
#include "GpuScene.h"
#include "GpuSceneVisibility.h"
#include "LightingTypes.h"
#include "Mesh.h"
#include "ReflectionProbeCapture.h"
#include "ReflectionProbeTypes.h"
#include "RenderDebugView.h"
#include "ShadowTypes.h"
#include "ViewportGridOverlay.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

namespace Iridium {

    // Shadow consumers address persistent scene geometry through the same
    // frame-local dense primitive indices used by GPU-scene indirect work.
    // Packets remain only as an explicit compatibility path for producers
    // that could not enter the persistent publication.
    struct ShadowCasterSubmission {
        std::span<const uint32_t> gpuScenePrimitiveIndices;
        std::span<const DrawPacket> directPackets;
        uint64_t membershipRevision = 0;

        [[nodiscard]] constexpr size_t size() const noexcept {
            return gpuScenePrimitiveIndices.size() + directPackets.size();
        }
        [[nodiscard]] constexpr bool empty() const noexcept {
            return size() == 0u;
        }
    };

    // Reflection captures are an independent visibility consumer. Dense
    // references come from GpuSceneConsumerProbe rather than either main-view
    // queue; packets remain only for publication fallback.
    struct ReflectionProbeCasterSubmission {
        std::span<const uint32_t> gpuScenePrimitiveIndices;
        std::span<const DrawPacket> directPackets;
        uint64_t membershipRevision = 0;

        [[nodiscard]] constexpr size_t size() const noexcept {
            return gpuScenePrimitiveIndices.size() + directPackets.size();
        }
        [[nodiscard]] constexpr bool empty() const noexcept {
            return size() == 0u;
        }
    };

    // M7R R5c.4b: the main view's G-buffer work. It replaces the M7.2 parity
    // packets (one DrawPacket rebuilt per published primitive every frame):
    // GPU-scene work is the published main-opaque list, addressed by dense
    // primitive index; direct packets remain for producers outside the
    // publication.
    inline constexpr uint32_t OpaqueSubmissionDirectBit = 1u << 31u;

    struct OpaqueSubmission {
        // Draw order. One std::sort with the opaque comparator
        // (opaqueSortKey, geometry, firstIndex) over the direct packets in
        // append order followed by the main-opaque primitives in ascending
        // order, as the parity queue was sorted. An entry is a dense
        // GPU-scene primitive index, or OpaqueSubmissionDirectBit | the index
        // of a direct packet.
        std::span<const uint32_t> order;
        // In draw order (their entries in `order` count up from 0).
        std::span<const DrawPacket> directPackets;
        // M9 G4: last frame's world transform of each direct packet (parallel
        // to directPackets). GPU-scene entries read theirs from the tables.
        std::span<const glm::mat4> directPreviousTransforms;
        uint32_t gpuScenePrimitiveCount = 0;
        uint64_t membershipRevision = 0;
        // Per dense primitive: a CPU frustum classification of this view.
        // M8.5c: production frames leave it empty (the GPU culls main-opaque
        // work; nothing on the CPU tests it). Tests may supply one.
        std::span<const uint8_t> cpuVisibility;

        [[nodiscard]] static constexpr bool isDirect(uint32_t entry) noexcept {
            return (entry & OpaqueSubmissionDirectBit) != 0u;
        }
        [[nodiscard]] static constexpr uint32_t indexOf(uint32_t entry) noexcept {
            return entry & ~OpaqueSubmissionDirectBit;
        }
        // Without a classification everything is treated as visible.
        [[nodiscard]] bool cpuVisible(uint32_t primitiveIndex) const noexcept {
            return cpuVisibility.empty() || (primitiveIndex < cpuVisibility.size() &&
                cpuVisibility[primitiveIndex] != 0u);
        }
        [[nodiscard]] constexpr size_t size() const noexcept {
            return order.size();
        }
        [[nodiscard]] constexpr bool empty() const noexcept {
            return order.empty();
        }
    };

    // M7.10.1: the transparency resources one transparent work item keeps
    // resident when present in a queue: the refraction pyramids (any
    // compatibility-queue work), a layered-glass atlas tier, or WeightedOIT.
    // Extraction culls off-screen transparent work; the bits of the culled
    // work travel with the frame so residency hysteresis follows the
    // requested work, not only the visible work.
    enum TransparentResidencyDemand : uint32_t {
        TransparentDemandCompatibilityQueue = 1u << 0u,
        TransparentDemandOrdinary2 = 1u << 1u,
        TransparentDemandHero4 = 1u << 2u,
        TransparentDemandCinematic8 = 1u << 3u,
        TransparentDemandWeightedOit = 1u << 4u,
    };

    // The demand of one work item with this effective policy (the routing of
    // RenderExtractor: classified SortedSurface and WeightedOIT work goes to
    // the sorted-surface queue, everything else to the compatibility queue).
    [[nodiscard]] constexpr uint32_t transparentResidencyDemand(
        TransparencyExecutionMode mode,
        const CompiledTransparencyPolicy& policy) noexcept {
        const bool classified = mode == TransparencyExecutionMode::Classified;
        if (classified && policy.resolvedClass == TransparencyClass::WeightedOit)
            return TransparentDemandWeightedOit;
        if (classified &&
            policy.resolvedClass == TransparencyClass::SortedSurface)
            return 0u;
        uint32_t demand = TransparentDemandCompatibilityQueue;
        if (classified && policy.resolvedClass == TransparencyClass::LayeredGlass) {
            switch (policy.quality) {
            case TransparencyQuality::Ordinary2:
                demand |= TransparentDemandOrdinary2; break;
            case TransparencyQuality::Hero4:
                demand |= TransparentDemandHero4; break;
            case TransparencyQuality::Cinematic8:
                demand |= TransparentDemandCinematic8; break;
            }
        }
        return demand;
    }

    // One shadow kind's casters and its (possibly empty) frame packets.
    // Cached storage is updated before any opaque/forward consumer reads it;
    // an empty packet list disables sampling of that kind.
    template <typename Packet>
    struct RenderFrameShadows {
        ShadowCasterSubmission casters{};
        std::span<const Packet> shadows{};
    };

    // Live display-output settings. The backend applies them when they differ
    // from the active ones (and validates them then).
    struct RenderFrameOutputSettings {
        float manualExposureEv = 0.0f;
        float paperWhiteNits = 203.0f;
        float peakNits = 1000.0f;
        // M9c C4: the display's black level (HDR10 mastering minimum; 0 unknown).
        float blackNits = 0.0f;
        // M9c C6: final-output dither amplitude in code steps (0: off) and the frame
        // its pattern is keyed by.
        float ditherStrength = 0.0f;
        uint32_t ditherFrame = 0;
        // M9d D2c: a calibration pattern drawn in place of the output transform
        // (inactive by default; per frame).
        DisplayCalibrationPattern calibrationPattern{};
    };

    // Stage boundaries reported during submitFrame, in this order.
    enum class RenderFrameStage : uint8_t {
        DirectionalShadows,
        SpotShadows,
        PointShadows,
        // Only when the frame submits probe captures.
        ReflectionProbeCaptures,
        // Deferred lighting recorded; lighting/cluster telemetry is current.
        Lighting,
        // Scene-linear color is complete (after transparency).
        SceneLinearComplete,
        // The display output is complete, before the UI pass.
        OutputComplete,
    };

    class IRenderFrameStageObserver {
    public:
        virtual void onRenderFrameStage(RenderFrameStage stage) = 0;

    protected:
        ~IRenderFrameStageObserver() = default;
    };

    // M7.10.7: per-view math derived once, in RenderExtractor::finalizeView,
    // from the view record. Both are unjittered (jitter stays raster-only);
    // the record already carries the inverses (inverseView, inverseProjection
    // and the jittered pair), so consumers read those instead of inverting.
    struct ViewDerived {
        // projection * view: clip from world.
        glm::mat4 viewProjection{ 1.0f };
        // The frustum of viewProjection (culling and CPU classification).
        GpuSceneFrustum frustum{};
    };

    [[nodiscard]] inline ViewDerived makeViewDerived(
        const ViewTransportRecord& view) noexcept {
        ViewDerived derived;
        derived.viewProjection = view.projection * view.view;
        derived.frustum = makeGpuSceneFrustum(derived.viewProjection);
        return derived;
    }

    struct RenderFrame {
        // The view: camera uniforms, history identity, and the camera
        // position, matrices and near/far planes the lighting, clusters and
        // probes use (the transport record's view, projection,
        // cameraPosition and depthRange).
        ViewTransportRecord view{};
        // M7.10.7: math derived once per view from `view` (see ViewDerived).
        ViewDerived viewDerived{};
        ViewHistoryContext history{};
        // M9.5: seconds since this retained view's previous turn (0 on its
        // first turn); auto-exposure adapts over it.
        float viewDeltaSeconds = 0.0f;
        RenderDebugView debugView = RenderDebugView::Final;
        // M8b.8 (debug aid): cluster culling keeps the view it had; the camera moves on.
        bool freezeGeometryCulling = false;
        RenderFrameOutputSettings output{};
        // M9c C1c: post-process volume overrides resolved for this view (identity
        // with no volume, and for the asset preview). The output's exposure EV
        // already includes them.
        PostProcessOverrides post{};
        // M9c C1d: the view camera's physical exposure (inactive by default and
        // for the asset preview).
        PhysicalExposureInputs physicalExposure{};
        // M9c C7: the view camera's physical shutter (inactive by default).
        PhysicalMotionBlurInputs physicalMotionBlur{};
        // M9c C8: the view camera's lens (inactive by default).
        PhysicalDepthOfFieldInputs physicalDepthOfField{};
        // M9c C9: the view camera's natural vignette (inactive by default).
        PhysicalLensInputs physicalLens{};
        // Not visible unless the editor supplies one.
        ViewportGridOverlay gridOverlay{};

        // Shadows (always submitted; empty kinds record nothing).
        RenderFrameShadows<DirectionalShadowFramePacket> directionalShadows{};
        RenderFrameShadows<SpotShadowFramePacket> spotShadows{};
        RenderFrameShadows<PointShadowFramePacket> pointShadows{};

        // Runtime reflection-probe captures (scene views only; an asset
        // preview submits none).
        bool submitReflectionProbeCaptures = false;
        ReflectionProbeCasterSubmission probeCasters{};
        std::span<const ReflectionProbeCaptureScheduleEntry> probeCaptureSchedule{};

        // Main-view work. Both depth-writing inputs freeze the depth-pyramid
        // history identity before main-view compaction.
        OpaqueSubmission opaque{};
        std::span<const DrawPacket> selectionQueue{};
        bool wireframe = false;
        std::span<const DrawPacket> forwardOpaqueQueue{};
        // M9 G4: last frame's world transform per forward-opaque packet
        // (parallel to forwardOpaqueQueue).
        std::span<const glm::mat4> forwardOpaquePreviousTransforms{};
        // M7.10.1: the transparent queues hold the work that survived the
        // main-view frustum and depth cull; culledTransparentDemand is the
        // TransparentResidencyDemand of the culled work (see above).
        std::span<const DrawPacket> sortedSurfaceQueue{};
        std::span<const DrawPacket> compatibilityTransparentQueue{};
        uint32_t culledTransparentDemand = 0;
        // M9.8e: the same for the sorted and compatibility queues. Blended
        // surfaces write no velocity; they compare this motion with the
        // opaque velocity under them (motion-aware reactive coverage).
        std::span<const glm::mat4> sortedSurfacePreviousTransforms{};
        std::span<const glm::mat4> compatibilityPreviousTransforms{};
        // Frame-local transforms referenced by DrawPacket instance ranges.
        std::span<const glm::mat4> instanceTransforms{};

        // Lights (lighting and probe captures) and the published reflection
        // probes. Required.
        const LightingFramePacket* lights = nullptr;
        const ReflectionProbeGpuFramePacket* reflectionProbes = nullptr;

        // Optional; called on the submitting thread inside submitFrame.
        IRenderFrameStageObserver* stageObserver = nullptr;
    };

    // Backend telemetry of the frame being recorded: GPU-scene uploads after
    // publishGpuScene, probe captures after the ReflectionProbeCaptures stage,
    // light uploads and clusters after the Lighting stage.
    struct RenderFrameTelemetry {
        GpuSceneUploadTelemetry gpuSceneUpload{};
        ReflectionProbeCaptureTelemetry probeCaptures{};
        LightingUploadTelemetry lightUploads{};
        ClusteredLightingTelemetry clusters{};
    };

} // namespace Iridium
