#pragma once

// M8.3: virtualized geometry. Primitives whose model was cooked with a
// cluster DAG are taken out of the indexed main-opaque submission and drawn
// as GPU-selected clusters through a mesh shader into the visibility raster
// (same payload, same fragment stage, same resolve).
//
// Per frame: plan() splits the submission and writes one work item per
// clustered primitive; the "vgeo.select" compute pass tests every cluster of
// those primitives (level-of-detail cut, frustum, last frame's occlusion
// pyramid) and fills one visible list per pipeline class with no readback;
// recordRaster() issues one indirect mesh draw per class inside the
// visibility raster.
//
// M8.4, two-pass occlusion: clusters hidden behind last frame's depth are not
// drawn in the first pass. "vgeo.reselect" then builds this frame's pyramid
// from the first pass's depth (indexed geometry included), retests those
// clusters against it, and "vgeo.raster.late" draws the ones that became
// visible. The pyramid of one frame is the history of the next; a frame
// without valid history (first frame, resize, camera cut) draws everything
// in the first pass.
//
// Off (the default) the feature creates nothing and the graph does not
// declare its pass.

#include "renderer/rhi/GpuScene.h"
#include "renderer/rhi/RenderFrame.h"
#include "renderer/vulkan/VulkanFeatureContext.h"
#include "renderer/vulkan/VulkanFrameScheduler.h"
#include "renderer/vulkan/VulkanIndirectCullerShared.h"
#include "renderer/vulkan/VulkanResourceAllocator.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace Iridium {

    struct VulkanPassContext;
    struct VulkanFrameRecordContext;

    class VulkanClusterGeometryFeature final : public IVulkanFeature {
    public:
        struct Settings {
            // The feature exists (its passes, the depth pyramid).
            bool enabled = false;
            // Clustered primitives are drawn as clusters. False with
            // --geometry-path indexed, where the feature exists only for the
            // indexed culler's two-pass occlusion (M8.5b).
            bool clusters = true;
            // --geometry-path virtualized: start-up fails where the path is
            // unsupported. False (auto): the feature turns itself off there.
            bool required = false;
            // M8.5b: the indexed culler uses this feature's depth pyramid and
            // late raster pass, so both run even without cluster work.
            bool indexedOcclusion = false;
            // The level-of-detail cut: a cluster is replaced by coarser
            // geometry once that changes the image by at most this many pixels.
            float errorPixels = 1.0f;
            // Visible clusters per pipeline class and frame.
            uint32_t visibleCapacity = 1u << 19u;
            // Clustered primitives drawn per frame.
            uint32_t itemCapacity = 1u << 16u;
            // Two-pass occlusion culling of clusters.
            bool occlusion = true;
            // Select through each model's cluster hierarchy (the default)
            // instead of testing every cluster. Both select the same clusters.
            bool traversal = true;
            // Hierarchy nodes waiting per traversal step (the main view's
            // selection and every caster set's share the queues).
            uint32_t queueCapacity = 1u << 20u;
            // M8.7: clustered primitives cast shadows and are captured by
            // reflection probes as clusters selected per view, instead of
            // through the indexed caster paths.
            bool shadowCasters = true;
            // The cascades' level-of-detail cut, in shadow texels of error.
            float shadowErrorTexels = 1.0f;
            // M8b.1: a one-sided material's cluster casters cull their back
            // faces, as its indexed casters do. Off: every cluster caster is
            // drawn two-sided (the M8 behaviour).
            bool shadowOneSided = true;
            // Visible clusters per (shadow view, pipeline class) and frame, for
            // the directional cascades. M8b.6: 2^19, as the main view's lists
            // (2^16 dropped casters in the generated scenes: the dressed field
            // selects a million caster clusters over four cascades). 84 MiB of
            // lists per frame slot, allocated with the first cluster caster.
            uint32_t shadowListCapacity = 1u << 19u;
            // M8.6 (ADR-0019): opaque clusters of small triangles are
            // rasterized in compute into a per-pixel depth-and-name buffer and
            // merged into the visibility payload.
            bool softwareRaster = false;
            // The routing threshold: the cluster's projected diameter divided
            // by the square root of its triangle count, in pixels.
            float softwareTrianglePixels = 4.0f;
            // Software clusters per pass and frame (the name has 20 bits).
            uint32_t softwareCapacity = 1u << 20u;
            // M8.7 candidate: opaque cluster casters of small triangles are
            // rasterized in compute into a per-view texel buffer and merged
            // into the shadow map (directional cascades only). The routing
            // threshold is softwareTrianglePixels, in shadow texels.
            bool shadowSoftwareRaster = false;
        };

        // The detail level, changeable between frames (project setting).
        void setDetail(float errorPixels, float shadowErrorTexels) noexcept {
            if (errorPixels >= 0.25f && errorPixels <= 16.0f)
                settings_.errorPixels = errorPixels;
            if (shadowErrorTexels >= 0.1f && shadowErrorTexels <= 16.0f)
                settings_.shadowErrorTexels = shadowErrorTexels;
        }

        // The feature's counters as the GPU left them the last time a frame
        // slot was reused (two frames old), for reports and tests.
        struct Statistics {
            // Lists 0-3: first pass per class; 4-7: late pass per class.
            std::array<uint32_t, 8> visibleClusters{};
            std::array<uint32_t, 8> overflowClusters{};
            // Passed the level-of-detail cut and the frustum.
            uint32_t selectedClusters = 0;
            // Hidden by last frame's depth, so retested; and still hidden.
            uint32_t retestedClusters = 0;
            uint32_t occludedClusters = 0;
            // Clusters whose test ran, and hierarchy nodes visited (zero when
            // every cluster is tested).
            uint32_t testedClusters = 0;
            uint32_t visitedNodes = 0;
            uint32_t queueOverflow = 0;
            // Dropped because every triangle faces away from the camera.
            uint32_t backfaceClusters = 0;
            // M8b.1: hierarchy nodes (whole subtrees) outside the view.
            uint32_t culledNodes = 0;
            uint32_t items = 0;
            uint64_t candidateClusters = 0;
            // M8.6: clusters sent to the compute rasterizer by the first and
            // the late pass, and those that did not fit its list (drawn
            // through the mesh path instead).
            std::array<uint32_t, 2> softwareClusters{};
            std::array<uint32_t, 2> softwareOverflow{};
        };

        // M8.7: a shadow view updated this frame: a directional cascade
        // (orthographic: worldUnitsPerTexel set), a spot light or one face of
        // a point light (perspective: viewPosition and texelsAtUnitDistance).
        struct ShadowView {
            float worldToClip[16]{};
            float worldUnitsPerTexel = 0.0f;
            float viewPosition[3]{};
            // Half the view's resolution times its focal scale.
            float texelsAtUnitDistance = 0.0f;
            // The owner's name for the view (cascade layer, spot slot, face).
            uint32_t key = 0;
            // A GPU-scene instance the view does not draw (a reflection
            // probe's own object), or UINT32_MAX.
            uint32_t excludedInstance = UINT32_MAX;
            // The view's square resolution in texels when the owner can take
            // software-rasterized casters (recordShadowSoftware before the
            // view's rendering scope), else zero.
            uint32_t softwareResolution = 0;
            // M8b.1: the part of the view's clip space that is drawn, as NDC
            // min x, min y, max x, max y. Casters outside it are not selected
            // (a virtual shadow map passes the rectangle of its dirty pages).
            float clipRect[4]{ -1.0f, -1.0f, 1.0f, 1.0f };
            // The level-of-detail cut in this view's texels; zero takes the
            // set's (the shadow or, for probe faces, the main view's setting).
            float errorTexels = 0.0f;
            // Front faces are counter-clockwise in this view's framebuffer
            // (point-light faces, whose projection mirrors); always so for
            // the Point set.
            bool counterClockwiseFront = false;
            // M7.8.2d: the virtual shadow map slot of the clip level this view
            // is (Virtual set only), or UINT32_MAX.
            uint32_t pageSlot = UINT32_MAX;
        };
        // A perspective shadow view from its world-to-clip matrix (column
        // major, 16 floats) and resolution in texels.
        [[nodiscard]] static ShadowView perspectiveShadowView(const float* worldToClip,
            float resolution, uint32_t key) noexcept;
        // One caster set per shadow owner; each has its own lists, so the
        // three owners can plan and draw in the same frame.
        // `Probe` is the reflection-probe capture's set: its views are
        // capture faces, shaded by the capture's own fragment stage, and cut
        // at the main view's error in capture texels.
        // `Virtual` (M7.8.2d, ADR-0022 section 5) is the virtual shadow maps'
        // set: its views are the clip levels with pages drawn this frame, its
        // selection also tests the map of those pages, and a selected cluster is
        // written once per page it touches into four class lists all levels share
        // (not five lists per view).
        enum class ShadowSetKind : uint32_t { Directional, Spot, Point, Probe, Virtual };
        static constexpr uint32_t ShadowSetCount = 5;
        [[nodiscard]] static constexpr uint32_t shadowViewCapacity(ShadowSetKind kind) noexcept {
            return kind == ShadowSetKind::Directional ? 8u
                : kind == ShadowSetKind::Spot ? 64u
                : kind == ShadowSetKind::Point ? 192u
                : kind == ShadowSetKind::Probe ? 24u : 16u;
        }
        struct ShadowStatistics {
            uint32_t items = 0;
            uint32_t views = 0;
            uint32_t testedClusters = 0;
            uint32_t selectedClusters = 0;
            uint32_t overflowClusters = 0;
            // Of the selected: sent to the compute rasterizer.
            uint32_t softwareClusters = 0;
            // M8b.1: hierarchy nodes visited, (view, caster) pairs with
            // something in view, one-sided clusters dropped as facing away,
            // and node-queue entries that did not fit.
            uint32_t visitedNodes = 0;
            uint32_t seededPairs = 0;
            uint32_t backfaceClusters = 0;
            uint32_t queueOverflow = 0;
            // The largest values of a frame so far (static scenes stop
            // updating their shadow views, so the last frame reads zero).
            uint32_t peakSelectedClusters = 0;
            uint32_t peakSoftwareClusters = 0;
        };
        [[nodiscard]] const ShadowStatistics& shadowStatistics(ShadowSetKind kind) const noexcept {
            return shadowSets_[static_cast<uint32_t>(kind)].statistics;
        }
        [[nodiscard]] bool shadowCastersEnabled() const noexcept {
            return settings_.enabled && settings_.clusters && settings_.shadowCasters &&
                shadowLayout_ != VK_NULL_HANDLE;
        }
        // True when the primitive is drawn as clusters (its model has them).
        [[nodiscard]] bool clustered(const VulkanIndirectScene& scene,
            uint32_t primitiveIndex) const;
        // Splits a shadow caster list: clustered primitives become this
        // frame's cluster casters of the set and leave the list. Returns the
        // list the indexed caster path draws. `views` are the set's shadow
        // views updated this frame (more than its capacity disables the split).
        [[nodiscard]] std::span<const uint32_t> planShadowCasters(ShadowSetKind kind,
            uint32_t frame, std::span<const uint32_t> primitives,
            const VulkanIndirectScene& scene, std::span<const ShadowView> views);
        [[nodiscard]] bool shadowWork(ShadowSetKind kind, uint32_t frame) const noexcept {
            const ShadowSet& set = shadowSets_[static_cast<uint32_t>(kind)];
            return set.plannedFrame == frame && set.itemCount != 0 && !set.views.empty();
        }
        // Outside rendering, before the set's shadow raster: selects every
        // view's clusters.
        void recordShadowSelect(ShadowSetKind kind, VkCommandBuffer commandBuffer,
            uint32_t frame);
        // Inside the rendering scope of the view named `key`, with the
        // owner's viewport, scissor and depth bias set: its cluster draws.
        void recordShadowView(ShadowSetKind kind, VkCommandBuffer commandBuffer,
            uint32_t frame, uint32_t key);
        // M8.7 candidate. Outside rendering, before the rendering scope of the
        // view named `key`: rasterizes the view's software list into the set's
        // texel buffer with the owner's depth bias factors. recordShadowView
        // then merges it. Nothing when the set has no software work.
        void recordShadowSoftware(ShadowSetKind kind, VkCommandBuffer commandBuffer,
            uint32_t frame, uint32_t key, float depthBiasConstant, float depthBiasSlope);

        // M8.7: reflection-probe capture faces draw clustered primitives as
        // clusters. The capture pass names its first four set layouts
        // (capture face, materials, samplers, lighting) once, after create();
        // without mesh shaders or cluster casters this creates nothing.
        void createProbeCasters(std::span<const VkDescriptorSetLayout, 4> captureSetLayouts);

        // M7.8.2d: virtual shadow pages draw clustered primitives as clusters.
        // The virtual shadow feature names its state set layout once, after
        // create() (set 3 of the Virtual set's layout; include/vsm_common.glsl);
        // without mesh shaders, cluster casters or the hierarchy traversal this
        // creates nothing and the Virtual set is never planned.
        void createVirtualShadowCasters(VkDescriptorSetLayout virtualShadowSetLayout);
        [[nodiscard]] bool virtualShadowCastersEnabled() const noexcept {
            return shadowCastersEnabled() && virtualLayout_ != VK_NULL_HANDLE;
        }
        // Outside rendering, after the map of drawn pages was written:
        // selects the Virtual set's clusters. `virtualShadowSet` is the virtual
        // shadow state set of this frame slot.
        void recordVirtualShadowSelect(VkCommandBuffer commandBuffer, uint32_t frame,
            VkDescriptorSet virtualShadowSet);
        // Inside the pool's rendering scope, with its viewport, scissor and
        // depth bias set: the Virtual set's cluster draws, each cluster placed
        // in the pool tile of its page.
        void recordVirtualShadowDraw(VkCommandBuffer commandBuffer, uint32_t frame,
            VkDescriptorSet virtualShadowSet);
        [[nodiscard]] bool probeCastersEnabled() const noexcept {
            return shadowCastersEnabled() && probeLayout_ != VK_NULL_HANDLE;
        }
        // The layout the capture binds its sets 0 to 3 through before
        // recordProbeView (its own layouts have another push block).
        [[nodiscard]] VkPipelineLayout probeCasterLayout() const noexcept {
            return probeLayout_;
        }
        // Inside the capture face's rendering scope, viewport and scissor
        // set, sets 0 to 3 bound through probeCasterLayout(): the cluster
        // draws of the face named `key`.
        void recordProbeView(VkCommandBuffer commandBuffer, uint32_t frame, uint32_t key);

        void configure(const Settings& settings) noexcept { settings_ = settings; }
        [[nodiscard]] bool enabled() const noexcept { return settings_.enabled; }
        [[nodiscard]] bool clusters() const noexcept {
            return settings_.enabled && settings_.clusters;
        }
        // A frame that does not plan (wireframe): none of this feature's
        // passes run for it.
        void skipFrame() noexcept { plannedFrame_ = UINT32_MAX; }
        [[nodiscard]] bool required() const noexcept { return settings_.required; }
        // Before create(): the feature is not wanted after all.
        void disable() noexcept { settings_.enabled = false; }
        // M8.6: true when the hybrid rasterizer is requested and the device
        // has 64-bit buffer atomics (valid after create).
        [[nodiscard]] bool softwareRasterActive() const noexcept { return softwareActive_; }
        [[nodiscard]] const Statistics& statistics() const noexcept { return statistics_; }

        void create(const VulkanFeatureContext& context) override;
        void onGraphRebuilt(const VulkanProductionGraphIds& ids) override;
        void registerPasses(VulkanRenderGraphExecutor& graph) override;
        void destroy() noexcept override;

        // Splits this frame's main-opaque order: clustered primitives become
        // work items and leave the order. Returns the order the indexed path
        // draws (the input when nothing is clustered). Call once per frame,
        // before the indexed culler plans.
        [[nodiscard]] std::span<const uint32_t> plan(uint32_t frame,
            const OpaqueSubmission& submission, const VulkanIndirectScene& scene,
            VkDescriptorSet globalSet, VkExtent2D extent);
        // Inside the visibility raster's rendering scope, viewport and scissor
        // set: the cluster draws of this frame's plan.
        void recordRaster(VkCommandBuffer commandBuffer, uint32_t frame);
        // The scene's temporal state this frame (ViewTransportRecord::
        // temporalInfo.y, turns since the last cut): zero invalidates the
        // occlusion history.
        void setTurnsSinceCut(uint32_t turns) noexcept { turnsSinceCut_ = turns; }
        // M8b.8 (debug aid): the view the selection culls with, and whether it
        // is frozen. While frozen the occlusion pyramids are kept as they were,
        // so the frozen view's culling is replayed while the camera moves on.
        // The indexed culler is not frozen.
        void setCullingView(VkDescriptorSet cullingSet, bool frozen) noexcept {
            cullingSet_ = cullingSet;
            cullingFrozen_ = frozen;
        }
        // True when this frame's plan has cluster work (the payload needs
        // resolving even if the indexed path drew nothing).
        [[nodiscard]] bool drawsThisFrame(uint32_t frame) const noexcept {
            return plannedFrame_ == frame && itemCount_ != 0;
        }

        // M8.5b: what the indexed culler needs for its two-pass occlusion,
        // valid after this frame's plan(). `active`: this frame builds a
        // pyramid and runs the late pass; `historyValid`: last frame's
        // pyramid may be tested (same view sequence, no cut).
        struct IndexedOcclusion {
            VkImageView previous = VK_NULL_HANDLE;
            VkImageView current = VK_NULL_HANDLE;
            VkSampler sampler = VK_NULL_HANDLE;
            bool active = false;
            bool historyValid = false;
        };
        [[nodiscard]] IndexedOcclusion indexedOcclusion(uint32_t frame) const noexcept;
        // The indexed culler's late work: `compact` runs at the end of
        // "vgeo.reselect" (this frame's pyramid is built), `draw` inside the
        // late raster's rendering scope after the cluster draws.
        struct IndexedLateHooks {
            void* owner = nullptr;
            void (*compact)(void* owner, VkCommandBuffer commandBuffer,
                uint32_t frame) = nullptr;
            void (*draw)(void* owner, VkCommandBuffer commandBuffer,
                uint32_t frame) = nullptr;
        };
        void setIndexedLateHooks(const IndexedLateHooks& hooks) noexcept {
            indexedLateHooks_ = hooks;
        }

    private:
        struct Item {
            uint32_t primitiveIndex = 0;
            uint32_t firstChunk = 0;
            uint64_t clusterData = 0;
            uint32_t clusterCount = 0;
            uint32_t classIndex = 0;
            // M8b.4: VgeoItem's pageBase and pageTable (vgeo_common.glsl).
            uint64_t pageBase = 0;
            uint64_t pageTable = 0;
            uint32_t flags = 0;     // bit 0: streamed
            uint32_t reserved = 0;
        };
        static_assert(sizeof(Item) == 48);
        static constexpr uint32_t ListCount = 8;
        struct Counters {
            uint32_t visible[ListCount];
            uint32_t overflow[ListCount];
            uint32_t drawArguments[ListCount * 3];
            uint32_t selected;
            uint32_t retest;
            uint32_t lateDispatch[3];
            uint32_t occluded;
            uint32_t reserved[2];
            uint32_t queueCount[2];
            uint32_t traverseDispatch[3];
            uint32_t tested;
            uint32_t queueOverflow;
            uint32_t visitedNodes;
            uint32_t backface;
            // M8b.1: hierarchy nodes whose culling sphere is outside the view.
            uint32_t culledNodes;
            uint32_t reserved2[2];
            uint32_t softwareCount[2];
            uint32_t softwareOverflow[2];
            uint32_t softwareDispatch[6];
            // A VkDrawIndirectCommand per pass for the merge draw: no
            // vertices when the pass's software list is empty.
            uint32_t mergeDraw[8];
        };
        static_assert(sizeof(Counters) == 312);
        // More steps than any hierarchy is deep (eight children per node:
        // sixteen levels cover 2^48 groups); an empty step dispatches nothing.
        // The most traversal steps a selection issues. A selection issues as
        // many as its deepest hierarchy has nodes on a root-to-leaf path
        // (traversalSteps), or all of them when a depth is unknown.
        static constexpr uint32_t TraversalSteps = 16;
        [[nodiscard]] static constexpr uint32_t traversalSteps(uint32_t current,
                uint32_t hierarchyDepth) noexcept {
            const uint32_t wanted = hierarchyDepth == 0u || hierarchyDepth > TraversalSteps
                ? TraversalSteps : hierarchyDepth;
            return current > wanted ? current : wanted;
        }
        // The occlusion depth pyramid: farthest depth, level 0 at half
        // resolution, kept in GENERAL layout.
        struct Pyramid {
            VulkanImageResource image;
            std::vector<VkImageView> levelViews;
            VkExtent2D extent{};
            uint64_t builtSerial = 0;
            bool general = false;
        };
        struct Parameters {
            float errorPixels;
            float viewportHeight;
            uint32_t itemCount;
            uint32_t totalChunks;
            uint32_t capacity;
            uint32_t classIndex;
            uint32_t mode;
            uint32_t occlusion;
            uint32_t softwareCapacity;
            float softwarePixels;
            uint32_t viewportWidth;
            uint32_t markChunks;
        };
        struct PyramidParameters {
            int32_t sourceSize[2];
            int32_t destinationSize[2];
            int32_t sourceLevel;
        };
        struct ShadowParameters {
            float worldToClip[16];
            float errorTexels;
            float worldUnitsPerTexel;
            uint32_t itemCount;
            uint32_t totalChunks;
            uint32_t capacity;
            uint32_t listBase;
            uint32_t classIndex;
            uint32_t listCount;
            float viewPositionScale[4];
            uint32_t excludedInstance;
            uint32_t softwareResolution;
            float softwareTexels;
            uint32_t viewCount;
        };
        static_assert(sizeof(ShadowParameters) == 128);
        // M8b.1: one view of a caster set, as the selection reads it
        // (VgeoShadowView in include/vgeo_common.glsl).
        struct ShadowViewRecord {
            float worldToClip[16];
            float viewPositionScale[4];
            float clipRect[4];
            float worldUnitsPerTexel;
            float errorTexels;
            uint32_t excludedInstance;
            uint32_t softwareResolution;
            float softwareTexels;
            uint32_t flags;
            uint32_t reserved[2];
        };
        static_assert(sizeof(ShadowViewRecord) == 128);
        // Counter words before the per-list arrays (VgeoShadow*Word in
        // include/vgeo_common.glsl).
        static constexpr uint32_t ShadowHeaderWords = 16;
        static constexpr uint32_t ShadowTestedWord = 0;
        static constexpr uint32_t ShadowSelectedWord = 1;
        static constexpr uint32_t ShadowQueueOverflowWord = 2;
        static constexpr uint32_t ShadowVisitedNodesWord = 3;
        static constexpr uint32_t ShadowBackfaceWord = 6;
        static constexpr uint32_t ShadowSeededWord = 7;
        static constexpr uint32_t ShadowTraverseDispatchWord = 8;
        // A view's lists: the four pipeline classes, then its software list.
        static constexpr uint32_t ShadowViewLists = 5;
        static constexpr uint32_t ShadowSoftwareList = 4;
        static constexpr uint32_t FrameCount = VulkanFrameScheduler::FramesInFlight;
        static constexpr uint32_t ClassCount = 4;

        static bool selectActive(void* owner, const VulkanFrameRecordContext& frame);
        static bool lateActive(void* owner, const VulkanFrameRecordContext& frame);
        static void executeSelect(void* owner, VulkanPassContext& context);
        static void executeReselect(void* owner, VulkanPassContext& context);
        static void executeLateRaster(void* owner, VulkanPassContext& context);
        void recordSelect(VkCommandBuffer commandBuffer, uint32_t frame);
        void recordReselect(VkCommandBuffer commandBuffer, uint32_t frame);
        void recordLists(VkCommandBuffer commandBuffer, uint32_t frame, uint32_t firstList);
        // M8.6: rasterizes the pass's software list into the pixel buffer
        // (outside rendering; pass 0 after the first selection, 1 after the late).
        void recordSoftwareRaster(VkCommandBuffer commandBuffer, uint32_t frame, uint32_t pass);
        void ensurePixels(VkExtent2D extent);
        // M8b.2: the lists, queues and marks exist from the first frame with a
        // clustered primitive (or cluster caster); nothing before.
        void ensureClusterBuffers();
        // The marks buffer holds at least `chunks` chunks (it only grows).
        void ensureMarks(uint32_t chunks);
        // Writes the pass's lists from the selection's marks (count, the
        // finalize pass, scatter); `finalizeMode` is the finalize pass's.
        void recordCompact(VkCommandBuffer commandBuffer, uint32_t frame, uint32_t pass);
        void bindCompute(VkCommandBuffer commandBuffer, uint32_t frame, VkDescriptorSet set);
        void ensurePyramids(VkExtent2D extent);
        void destroyPyramid(Pyramid& pyramid, bool deferred) noexcept;
        void writeSets(uint32_t frame);
        [[nodiscard]] VkShaderModule loadShader(const char* path) const;
        [[nodiscard]] VkPipeline createComputePipeline(const char* path,
            VkPipelineLayout layout) const;
        // `firstStage` is the mesh stage, or the vertex stage of the
        // full-screen merge draw.
        [[nodiscard]] VkPipeline createMeshPipeline(VkShaderModule first,
            VkShaderModule fragment, bool twoSided,
            VkShaderStageFlagBits firstStage = VK_SHADER_STAGE_MESH_BIT_EXT) const;
        // `first` is the mesh stage, or with `merge` the vertex stage of the
        // software merge's full-screen draw (no depth bias). `twoSided` culls
        // no face; otherwise back faces are culled with the given front face.
        [[nodiscard]] VkPipeline createShadowPipeline(VkShaderModule first,
            VkShaderModule fragment, bool twoSided, bool counterClockwiseFront,
            bool merge = false, VkPipelineLayout layout = VK_NULL_HANDLE) const;
        struct ShadowSet;
        void createShadowResources();
        void ensureShadowSet(ShadowSet& set, ShadowSetKind kind, uint32_t softwareResolution);
        [[nodiscard]] ShadowParameters shadowParameters(const ShadowSet& set, uint32_t view,
            uint32_t classIndex) const noexcept;
        [[nodiscard]] Parameters parameters(uint32_t classIndex) const noexcept;

        Settings settings_{};
        Statistics statistics_{};
        const VulkanFeatureContext* context_ = nullptr;
        VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
        VkDescriptorSetLayout emptySetLayout_ = VK_NULL_HANDLE;
        VkPipelineLayout layout_ = VK_NULL_HANDLE;
        VkPipeline selectPipeline_ = VK_NULL_HANDLE;
        VkPipeline finalizePipeline_ = VK_NULL_HANDLE;
        VkPipeline reselectPipeline_ = VK_NULL_HANDLE;
        VkPipeline seedPipeline_ = VK_NULL_HANDLE;
        std::array<VkPipeline, 2> traversePipelines_{};
        std::array<std::array<VulkanBufferResource, 2>, FrameCount> queues_{};
        VkDescriptorSetLayout pyramidSetLayout_ = VK_NULL_HANDLE;
        VkPipelineLayout pyramidLayout_ = VK_NULL_HANDLE;
        VkPipeline pyramidPipeline_ = VK_NULL_HANDLE;
        VkSampler sampler_ = VK_NULL_HANDLE;
        std::array<Pyramid, 2> pyramids_{};
        std::array<VulkanBufferResource, FrameCount> retest_{};
        // Per slot: the late pass's set (this frame's pyramid) and the
        // pyramid build's sets, one per level.
        std::array<VkDescriptorSet, FrameCount> lateSets_{};
        std::array<std::vector<VkDescriptorSet>, FrameCount> pyramidSets_{};
        // writeSets scratch, kept so a steady frame allocates nothing.
        std::vector<VkWriteDescriptorSet> setWrites_;
        std::vector<VkDescriptorImageInfo> setLevelImages_;
        std::array<VkPipeline, ClassCount> rasterPipelines_{};
        std::array<VulkanBufferResource, FrameCount> items_{};
        std::array<VulkanBufferResource, FrameCount> counters_{};
        std::array<VulkanBufferResource, FrameCount> visible_{};
        std::array<VkDescriptorSet, FrameCount> sets_{};
        // M8.6 (ADR-0019): the software lists (two passes per slot), the
        // per-pixel buffer (one for the renderer: frames execute in order on
        // the GPU), the compute rasterizer and the merge draw.
        std::array<VulkanBufferResource, FrameCount> software_{};
        VulkanBufferResource pixels_{};
        VkExtent2D pixelsExtent_{};
        // The merge draw empties every pixel it reads, so the buffer is filled
        // only when new or when a pass rasterized into it and never merged
        // (bit per pass).
        bool pixelsFresh_ = true;
        uint32_t pixelsUnmerged_ = 0;
        VkPipeline softwarePipeline_ = VK_NULL_HANDLE;
        VkPipeline mergePipeline_ = VK_NULL_HANDLE;
        // M8b.2: the selection's marks (one for the renderer, as pixels_) and
        // the pass that writes the lists from them in a fixed order.
        VkPipeline compactPipeline_ = VK_NULL_HANDLE;
        VulkanBufferResource marks_{};
        uint32_t markChunks_ = 0;
        bool clusterBuffers_ = false;
        bool softwareActive_ = false;
        uint32_t softwareCapacity_ = 1;
        void (*drawMeshTasksIndirect_)(VkCommandBuffer, VkBuffer, VkDeviceSize,
            uint32_t, uint32_t) = nullptr;

        RenderGraph::PassId selectPass_{};
        RenderGraph::PassId reselectPass_{};
        RenderGraph::PassId lateRasterPass_{};
        RenderGraph::GraphResourceId drawArguments_{};
        RenderGraph::GraphResourceId depth_{};

        // M8.7 cluster casters.
        VkPipelineLayout shadowLayout_ = VK_NULL_HANDLE;
        VkPipeline shadowSelectPipeline_ = VK_NULL_HANDLE;
        VkPipeline shadowFinalizePipeline_ = VK_NULL_HANDLE;
        VkPipeline shadowSeedPipeline_ = VK_NULL_HANDLE;
        std::array<VkPipeline, 2> shadowTraversePipelines_{};
        // [front face: clockwise, counter-clockwise][pipeline class].
        std::array<std::array<VkPipeline, ClassCount>, 2> shadowPipelines_{};
        VkPipeline shadowSoftwarePipeline_ = VK_NULL_HANDLE;
        VkPipeline shadowMergePipeline_ = VK_NULL_HANDLE;
        VkPipelineLayout probeLayout_ = VK_NULL_HANDLE;
        std::array<VkPipeline, ClassCount> probePipelines_{};
        // M7.8.2d: the Virtual set's layout (set 3: the virtual shadow state)
        // and its selection and mesh pipelines.
        VkPipelineLayout virtualLayout_ = VK_NULL_HANDLE;
        VkPipeline virtualSeedPipeline_ = VK_NULL_HANDLE;
        VkPipeline virtualFinalizePipeline_ = VK_NULL_HANDLE;
        std::array<VkPipeline, 2> virtualTraversePipelines_{};
        std::array<VkPipeline, ClassCount> virtualPipelines_{};
        struct ShadowSet {
            uint32_t viewCapacity = 0;
            uint32_t listCapacity = 0;
            uint32_t listCount = 0;   // viewCapacity x ShadowViewLists
            bool created = false;
            std::array<VulkanBufferResource, FrameCount> items{};
            // The frame's view records (ShadowViewRecord per view).
            std::array<VulkanBufferResource, FrameCount> viewRecords{};
            std::array<VulkanBufferResource, FrameCount> counters{};
            std::array<VulkanBufferResource, FrameCount> visible{};
            std::array<VkDescriptorSet, FrameCount> sets{};
            std::vector<uint32_t> indexed;
            std::vector<ShadowView> views;
            uint32_t itemCount = 0;
            uint32_t chunks = 0;
            uint32_t traversalSteps = 0;
            uint32_t classMask = 0;
            uint32_t plannedFrame = UINT32_MAX;
            ShadowStatistics statistics{};
            // M8.7 candidate: one depth word per texel of a view, reused view
            // after view (the views of a frame execute in order), created with
            // the set for the first resolution asked for; `software` when this
            // frame's views route clusters to it.
            VulkanBufferResource texels{};
            uint32_t texelResolution = 0;
            bool software = false;
            // As pixelsFresh_ / pixelsUnmerged_: the merge empties the texels.
            bool texelsStale = true;
        };
        std::array<ShadowSet, ShadowSetCount> shadowSets_{};

        // This frame's plan.
        std::vector<uint32_t> indexedOrder_;
        uint32_t itemCount_ = 0;
        uint32_t totalChunks_ = 0;
        uint32_t traversalSteps_ = 0;
        uint32_t classMask_ = 0;
        uint32_t plannedFrame_ = UINT32_MAX;
        VkDescriptorSet globalSet_ = VK_NULL_HANDLE;
        VkDescriptorSet cullingSet_ = VK_NULL_HANDLE;
        bool cullingFrozen_ = false;
        VkExtent2D extent_{};
        uint64_t serial_ = 0;
        uint32_t turnsSinceCut_ = 0;
        uint32_t currentPyramid_ = 0;
        bool occlusionThisFrame_ = false;
        bool historyValid_ = false;
        // M8.5b: this frame builds the pyramid and runs the late passes (for
        // clusters, the indexed culler, or both); the pyramid history holds.
        bool pyramidThisFrame_ = false;
        bool pyramidHistoryValid_ = false;
        IndexedLateHooks indexedLateHooks_{};
        void ensurePyramidLayouts(VkCommandBuffer commandBuffer);
    };

} // namespace Iridium
