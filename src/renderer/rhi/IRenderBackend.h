#pragma once
#include "DrawPacket.h"
#include "PipelineTypes.h"
#include "core/types/TextureTypes.h"
#include "RhiResourceTypes.h"
#include "RenderBackendConfig.h"
#include "RenderDebugView.h"
#include "LightingTypes.h"
#include "Mesh.h"
#include "ReflectionProbeTypes.h"
#include "ReflectionProbeSettings.h"
#include "renderer/rhi/ReflectionProbeCapture.h"
#include "ShadowTypes.h"
#include "RenderBackendRuntimeInfo.h"
#include "RenderFrame.h"
#include "ViewportGridOverlay.h"
#include "GpuScene.h"
#include "GeometryArena.h"
#include "GeometryClusters.h"
#include "DepthPyramid.h"
#include "OutputScreenshot.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include <glm/glm.hpp>

// Forward declare GLFWwindow so we don't need to include the heavy GLFW header
// inside our clean abstraction layer.
struct GLFWwindow;

namespace Iridium {

    // M9c C3: the output LUT's shape. The shaper bottom is 2^-10 for every
    // table (the output pass assumes it); logRange = log2(2^max + 2^-10) + 10.
    struct OutputLutShape {
        uint32_t size = 128;
        float logRange = 26.0f;   // the pinned Academy tables' [2^-10, 2^16]
    };

    struct EnvironmentLightingHandles {
        TextureHandle radiance;
        TextureHandle irradiance;
        TextureHandle prefilteredSpecular;
        TextureHandle brdfLut;

        [[nodiscard]] constexpr bool isValid() const noexcept {
            return radiance.isValid() && irradiance.isValid() &&
                prefilteredSpecular.isValid() && brdfLut.isValid();
        }

        friend constexpr bool operator==(const EnvironmentLightingHandles&,
            const EnvironmentLightingHandles&) = default;
    };

    struct EnvironmentLightingSettings {
        float lightingIntensity = 1.0f;
        float backgroundIntensity = 1.0f;
        float rotationRadians = 0.0f;
        bool visibleToCamera = true;
        bool affectsLighting = true;
    };

    // Describes optional, content-dependent graph products that may be made
    // resident before the first frame. The contract is backend neutral: a
    // backend may satisfy a request by changing topology, reserving resources,
    // or doing nothing when those products are already available.
    struct FrameTopologyRequirements {
        bool refractionPyramids = false;
        bool ordinary2LayeredInterfaces = false;
        bool hero4LayeredInterfaces = false;
        bool cinematic8LayeredInterfaces = false;
        bool weightedOit = false;
    };

    struct FrameTopologyPreparation {
        bool requested = false;
        bool changed = false;
        uint64_t durationNanoseconds = 0;
    };

    class IRenderBackend {
    public:
        // A virtual destructor is MANDATORY for C++ interfaces to ensure child classes 
        // (like VulkanVertexBackend) correctly fire their own destructors.
        virtual ~IRenderBackend() = default;

        // ==============================================================================
        // 1. SYSTEM LIFECYCLE
        // ==============================================================================
        virtual void init(GLFWwindow* window, const RenderBackendConfig& config) = 0;
        virtual void cleanup() = 0;
        virtual void recreateSwapchain(GLFWwindow* window) = 0;
        // Changes presentation transport at a frame boundary while preserving
        // scene, material, geometry, and texture residency.
        virtual void setOutputTransport(GLFWwindow* window,
            Color::OutputTransport requestedTransport) = 0;
        [[nodiscard]] virtual RenderExtent getRenderExtent() const = 0;
        // Changes only scene/offscreen targets. Presentation remains owned by
        // the swapchain. On failure the previous extent must remain active.
        [[nodiscard]] virtual bool resizeSceneRenderExtent(
            RenderExtent extent, std::string& diagnostic) = 0;
        // Between frames: switches the anti-aliasing mode (a graph topology
        // change; temporal history starts over). On failure the previous mode
        // remains active.
        [[nodiscard]] virtual bool setAntiAliasing(
            AntiAliasingMode mode, std::string& diagnostic) = 0;
        // Between frames (M9.4): applies bloom settings. Intensity and
        // threshold take effect next frame; enabling, disabling or a new
        // level count changes the graph topology. On failure the previous
        // settings remain active.
        [[nodiscard]] virtual bool setBloom(
            const BloomSettings& settings, std::string& diagnostic) = 0;
        // Between frames (M9c C7): motion blur. Strength, shutter angle and samples
        // take effect next frame; enabling, disabling or a new maximum radius changes
        // the graph topology. On failure the previous settings remain active.
        [[nodiscard]] virtual bool setMotionBlur(
            const MotionBlurSettings& settings, std::string& diagnostic) = 0;
        // Between frames (M9c C8): depth of field. Strength and rings take effect next
        // frame; enabling, disabling or a new maximum radius changes the graph
        // topology. On failure the previous settings remain active.
        [[nodiscard]] virtual bool setDepthOfField(
            const DepthOfFieldSettings& settings, std::string& diagnostic) = 0;
        // Between frames (M9c C9): lens effects. Vignette, chromatic aberration and grain
        // take effect next frame. On failure the previous settings remain active.
        [[nodiscard]] virtual bool setLensEffects(
            const LensEffectsSettings& settings, std::string& diagnostic) = 0;
        // Between frames (M7-AF): the anisotropic filtering level of material
        // textures (1, 2, 4, 8 or 16; clamped to the device limit, see
        // RenderBackendRuntimeInfo::textureAnisotropy). Applies from the next
        // frame without a graph change or texture re-upload. On failure the
        // previous level remains active.
        [[nodiscard]] virtual bool setTextureAnisotropy(
            uint32_t level, std::string& diagnostic) = 0;
        // Between frames: applies the exposure mode and auto-exposure
        // settings. Settings take effect next frame; a mode change declares
        // or removes the exposure passes (graph topology). On failure the
        // previous mode and settings remain active.
        // Between frames: TAA tuning (history weights, clip, reconstruction);
        // applies from the next frame without a graph change.
        virtual void setTemporalAntiAliasingTuning(const TemporalAntiAliasingTuning& tuning) = 0;
        [[nodiscard]] virtual bool setExposure(ExposureMode mode,
            const AutoExposureSettings& settings, std::string& diagnostic) = 0;
        [[nodiscard]] virtual RenderBackendCapabilities getCapabilities() const = 0;
        [[nodiscard]] virtual RenderBackendRuntimeInfo getRuntimeInfo() const = 0;
        // May only be called between frames. Startup callers use this to move
        // predictable content-driven topology work out of the first interactive
        // frame without forcing optional products into every empty scene.
        [[nodiscard]] virtual FrameTopologyPreparation prepareFrameTopology(
            const FrameTopologyRequirements& requirements) = 0;

        // ==============================================================================
        // 2. THE FRAME PIPELINE
        // ==============================================================================

        // Performs fence-safe capacity growth before beginFrame acquires a slot.
        virtual void prepareLighting(uint32_t requiredCapacity) = 0;
        // Grows fence-owned persistent scene tables before a frame slot is
        // acquired. Publication then updates only revision-mismatched ranges
        // in the acquired context.
        virtual void prepareGpuScene(
            const GpuSceneCapacityRequirements& requirements) = 0;
        // After beginFrame, before the frame is extracted and submitted.
        virtual void publishGpuScene(const GpuScenePackedTables& scene) = 0;
        [[nodiscard]] virtual GpuSceneFrameSerials
            getGpuSceneFrameSerials() const noexcept = 0;
        // Grows fence-owned probe records/cluster products and publishes the
        // abstract local-environment table before beginFrame acquires a slot.
        virtual void prepareReflectionProbes(uint32_t requiredCapacity,
            std::span<const EnvironmentLightingHandles> environments) = 0;
        // Completes fence-safe runtime capture publication before a frame opens.
        // The completions are valid until the next call (backend storage).
        [[nodiscard]] virtual std::span<const ReflectionProbeCaptureCompletion>
            finalizeReflectionProbeCaptures() = 0;
        [[nodiscard]] virtual std::optional<uint32_t>
            capturedReflectionProbeEnvironmentSlot(
                SceneEntityUuid owner) const noexcept = 0;
        virtual void synchronizeReflectionProbeCaptureOwners(
            std::span<const SceneEntityUuid> owners) = 0;
        virtual void configureReflectionProbeCaptures(
            const ProjectReflectionProbeSettings& settings) = 0;

        // Prepares swapchains, acquires the next image, and resets command buffers
        virtual FrameStatus beginFrame() = 0;

        // Records the whole frame (M7R R3c.11): view and output state, the
        // three shadow kinds, probe captures, the G-buffer, deferred lighting,
        // forward and transparency, the output transform and the UI pass, in
        // that order, reporting stage boundaries to frame.stageObserver.
        // Requires an open frame; the frame's spans need only outlive the call.
        // Frame captures and capture-validation readbacks are not part of this
        // interface: the qualification harness attaches a backend extension
        // for them (M7R R2.9); the editor UI is an IEditorRenderBridge
        // extension (M7R R3c.10).
        virtual void submitFrame(const RenderFrame& frame) = 0;
        // Upload, probe-capture and clustered-lighting telemetry of the frame
        // being recorded (see RenderFrameTelemetry for when each is current).
        [[nodiscard]] virtual RenderFrameTelemetry frameTelemetry() const noexcept = 0;

        // Opaque cache key over caster geometry, transforms, pipeline state,
        // and backend-owned material revisions. It carries no Vulkan identity.
        // Valid once the frame's GPU scene is published. M7R R5c.1: a
        // monotonic revision that advances exactly when that content changes
        // (content returning to an earlier state gets a new value), evaluated
        // from change triggers rather than per-frame hashing.
        [[nodiscard]] virtual uint64_t getShadowCasterRevision(
            const ShadowCasterSubmission& shadowCasters) = 0;
        // Cache identities for the independent conservative caster membership
        // of each directional cascade. Backend material revisions are included.
        // Call once per directional light per frame, in shadow-index order.
        [[nodiscard]] virtual std::array<uint64_t,
            kDirectionalShadowCascadeCount>
            getDirectionalShadowCasterRevisions(
                const ShadowCasterSubmission& shadowCasters,
                const DirectionalShadowCascadePlan& plan) = 0;

        // Submits the command buffers to the GPU and presents to the monitor
        virtual FrameStatus endFrame() = 0;

        // M9c C3 (product screenshots, OutputScreenshot.h). Reads back the
        // display output (before the UI) of the next submitFrame: the open
        // frame when called between beginFrame and submitFrame. One
        // screenshot at a time: false (with a diagnostic) while another is
        // requested, in flight or not yet released, or when unsupported.
        [[nodiscard]] virtual bool requestOutputScreenshot(uint64_t requestId,
            std::string& diagnostic) {
            (void)requestId;
            diagnostic = "Screenshots are not supported by this backend.";
            return false;
        }
        // The requested screenshot once its frame's GPU work has completed
        // (seen at a later beginFrame; never waits). Returned once; its pixels
        // stay valid until releaseOutputScreenshot.
        [[nodiscard]] virtual std::optional<OutputScreenshotImage>
            takeOutputScreenshot() { return std::nullopt; }
        // Frees a taken screenshot's pixels (or cancels a request whose
        // frame was never submitted). Main thread.
        virtual void releaseOutputScreenshot(uint64_t requestId) { (void)requestId; }

        // ==============================================================================
        // 3. RESOURCE MANAGEMENT (The Vault Doors)
        // ==============================================================================
        // Notice how none of these use VkBuffer, VkImage, or VkDescriptorSet.
        // We pass pure data in, and we get a lightweight Handle back.

        // --- GEOMETRY ---
        virtual GeometryHandle allocateGeometry(const GeometryDesc& desc,
            std::span<const std::byte> vertexBytes,
            std::span<const std::byte> indexBytes) = 0;
        virtual void freeGeometry(GeometryHandle handle) = 0;
        // Allocates one shared vertex stream and split index streams. Each
        // primitive handle carries its base-vertex binding internally so the
        // established DrawPacket ABI remains unchanged.
        virtual GeometryArenaAllocation allocateGeometryArena(
            uint32_t vertexStride,
            std::span<const std::byte> vertexBytes,
            const GeometryArenaData& arena) = 0;
        virtual void freeGeometryArena(
            std::span<const GeometryHandle> primitiveGeometry) = 0;
        // M7.9.3e: an arena uploaded in parts. reserveGeometryArena creates
        // the buffers and handles of allocateGeometryArena without uploading
        // (arena gives the layout; its indices are only validated).
        // uploadGeometryArenaBytes writes bytes [byteOffset, byteOffset +
        // size) of one stream (upload layout as allocateGeometryArena takes
        // it). Each byte is written once, and no handle is drawn before every
        // byte has been uploaded; then the arena is the same as one from
        // allocateGeometryArena.
        virtual GeometryArenaAllocation reserveGeometryArena(
            uint32_t vertexStride, const GeometryArenaData& arena) = 0;
        virtual void uploadGeometryArenaBytes(
            std::span<const GeometryHandle> primitiveGeometry,
            GeometryArenaStream stream, uint64_t byteOffset,
            std::span<const std::byte> bytes) = 0;

        // M8b.4 (ADR-0021) cluster page streaming. The backend holds one page
        // pool and a page table per streamed primitive; the caller (the asset
        // layer's streamer) decides what lives where.
        //   createClusterPagePool   once, before any streamed model is
        //       loaded; false when the backend cannot stream (models then
        //       load with every page resident).
        //   registerClusterPageTable  a table of one entry per page (each
        //       page's first cluster), none resident.
        //   setGeometryClusterPageTable  makes a clustered primitive of a
        //       reserved arena draw from the pool through a table; before the
        //       geometry is first published. GeometryClusterNoPageTable leaves
        //       the primitive without clusters (the indexed path).
        //   uploadClusterPoolBytes  writes pool bytes [byteOffset, +size);
        //       may be deferred (beginDeferredUploads). The range must be one
        //       no frame can still read: never used, or withdrawn at a
        //       frameSerial that completedSerial has since reached.
        //   setClusterPage  publishes a page's place in the pool, in units of
        //       GeometryClusterPageAlignment bytes (0 withdraws it), for
        //       frames begun afterwards. A page is published only when its
        //       upload is visible, and never without the pages that hold the
        //       coarser clusters above it.
        //   clusterPageRequests  what the most recently retired frame used
        //       or wanted, highest priority first.
        virtual bool createClusterPagePool(uint64_t bytes, uint32_t maxPages) {
            (void)bytes;
            (void)maxPages;
            return false;
        }
        [[nodiscard]] virtual GeometryClusterPagePoolState clusterPagePoolState() const {
            return {};
        }
        virtual uint32_t registerClusterPageTable(std::span<const uint32_t> firstClusters) {
            (void)firstClusters;
            return GeometryClusterNoPageTable;
        }
        virtual void releaseClusterPageTable(uint32_t table) { (void)table; }
        virtual void setGeometryClusterPageTable(GeometryHandle geometry, uint32_t table) {
            (void)geometry;
            (void)table;
        }
        virtual void uploadClusterPoolBytes(uint64_t byteOffset,
            std::span<const std::byte> bytes) {
            (void)byteOffset;
            (void)bytes;
        }
        virtual void setClusterPage(uint32_t table, uint32_t page, uint32_t offsetUnits) {
            (void)table;
            (void)page;
            (void)offsetUnits;
        }
        [[nodiscard]] virtual std::span<const GeometryClusterPageRequest>
            clusterPageRequests() const {
            return {};
        }

        // --- TEXTURES ---
        virtual TextureHandle allocateTexture(const TextureDesc& desc,
            std::span<const std::byte> pixelBytes) = 0;
        virtual void freeTexture(TextureHandle handle) = 0;
        // M7.9.3 progressive textures (progressiveTextureTopology): allocates
        // the full image but uploads only levels [firstResidentLevel,
        // mipLevels) (upload ABI order); uploadTextureLevels adds finer ranges
        // [firstLevel, current first resident level). The texture samples only
        // resident levels: its slot follows the finest one from the first
        // frame that has acquired the upload. Once every level is resident the
        // texture is the same as one from allocateTexture.
        virtual TextureHandle allocateTextureLevels(const TextureDesc& desc,
            uint32_t firstResidentLevel, std::span<const std::byte> levelBytes) = 0;
        virtual void uploadTextureLevels(TextureHandle handle, uint32_t firstLevel,
            std::span<const std::byte> levelBytes) = 0;

        // M7.9.4c deferred visibility: uploads made between
        // beginDeferredUploads and endDeferredUploads (allocateTexture,
        // uploadGeometryArenaBytes) may become usable only by a later frame
        // than the next one, so no frame waits for them. Their resources are
        // not drawn or sampled before deferredUploadsVisible(ticket) holds for
        // the ticket endDeferredUploads returned (it covers every deferred
        // upload made so far). requireDeferredUploads(ticket) makes them
        // visible from the next frame. They may be freed at any time. A
        // backend without deferral makes every upload visible as usual.
        virtual void beginDeferredUploads() {}
        virtual uint64_t endDeferredUploads() { return 0; }
        [[nodiscard]] virtual bool deferredUploadsVisible(uint64_t ticket) const {
            (void)ticket;
            return true;
        }
        virtual void requireDeferredUploads(uint64_t ticket) { (void)ticket; }

        // --- MATERIALS ---
        // The backend consumes only compiled canonical material records.
        virtual MaterialBinding allocateCanonicalMaterial(
            const CanonicalMaterialAsset& desc) = 0;
        virtual void updateCanonicalMaterial(MaterialHandle handle,
            const PackedGpuMaterial& material) = 0;
        virtual void freeMaterial(MaterialHandle handle) = 0;
        // M9d D4, D5: project-wide material settings that are resolved into packed
        // records on the CPU (the standard observer, thin-film strength and model).
        // A packed material that depends on them (temperature emission, a thin
        // film) is kept at these settings: on allocation, on update, and for every
        // live material when they change (applyMaterialProjectSettings). Other
        // materials are untouched.
        virtual void setMaterialProjectSettings(const MaterialProjectSettings& settings) {
            (void)settings;
        }

        // M8: the virtualized geometry detail level, applied from the next
        // frame: the allowed error in pixels for the main view (0.25 to 16) and
        // in shadow texels for cluster shadow casters (0.1 to 16). No effect on
        // the indexed path or on a backend without virtualized geometry.
        virtual void setGeometryDetail(float errorPixels, float shadowErrorTexels) {
            (void)errorPixels;
            (void)shadowErrorTexels;
        }

        virtual void setEnvironmentLighting(
            const EnvironmentLightingHandles& environment) = 0;
        [[nodiscard]] virtual EnvironmentLightingHandles getEnvironmentLighting() const { return {}; }
        virtual void setEnvironmentLightingSettings(
            const EnvironmentLightingSettings&) {}
        // The output transform's LUT (M9c C3): the size^3 2D tile atlas of
        // Color::AcesOutputLut (RGBA32F or RGBA16F; a size x size tile per blue
        // node), over the log2 shaper [2^-10, 2^-10 + 2^max] whose span `shape` carries.
        virtual void setOutputTransformLut(TextureHandle lutHandle,
            const OutputLutShape& shape) = 0;
        // M9c C5b: the volume / camera grade the output pass evaluates per pixel before
        // the LUT: Color::GradeShaderParameters as a TexelCount x 1 RGBA32F Texture2D, or an
        // invalid handle for none. Published like the LUT: no frame drain; the caller
        // frees the previous one through the deletion queue.
        // M9c C5c: `lut` is the grade's look LUT as a Color::ColorLut atlas (RGBA32F,
        // size^2 x size: texel (r + size * b, g)), or invalid for none.
        virtual void setOutputVolumeGrade(TextureHandle parameters, TextureHandle lut) = 0;
    };

} // namespace Iridium
