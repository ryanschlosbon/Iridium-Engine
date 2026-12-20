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
            bool enabled = false;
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
            // Hierarchy nodes waiting per traversal step.
            uint32_t queueCapacity = 1u << 20u;
            // M8.7: clustered primitives cast directional shadows as clusters
            // selected per cascade, instead of at full detail through the
            // indexed caster path.
            bool shadowCasters = true;
            // The cascades' level-of-detail cut, in shadow texels of error.
            float shadowErrorTexels = 1.0f;
            // Visible clusters per (shadow view, pipeline class) and frame.
            uint32_t shadowListCapacity = 1u << 16u;
        };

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
            uint32_t items = 0;
            uint64_t candidateClusters = 0;
        };

        // M8.7: a shadow view updated this frame (a directional cascade).
        struct ShadowView {
            float worldToClip[16]{};
            float worldUnitsPerTexel = 0.0f;
            // The owner's name for the view (the cascade's layer).
            uint32_t key = 0;
        };
        static constexpr uint32_t ShadowViewCapacity = 8;
        struct ShadowStatistics {
            uint32_t items = 0;
            uint32_t views = 0;
            uint32_t testedClusters = 0;
            uint32_t selectedClusters = 0;
            uint32_t overflowClusters = 0;
        };
        [[nodiscard]] const ShadowStatistics& shadowStatistics() const noexcept {
            return shadowStatistics_;
        }
        [[nodiscard]] bool shadowCastersEnabled() const noexcept {
            return settings_.enabled && settings_.shadowCasters && shadowLayout_ != VK_NULL_HANDLE;
        }
        // True when the primitive is drawn as clusters (its model has them).
        [[nodiscard]] bool clustered(const VulkanIndirectScene& scene,
            uint32_t primitiveIndex) const;
        // Splits a shadow caster list: clustered primitives become this
        // frame's cluster casters and leave the list. Returns the list the
        // indexed caster path draws. `views` are the shadow views updated
        // this frame (at most ShadowViewCapacity; more disables the split).
        [[nodiscard]] std::span<const uint32_t> planShadowCasters(uint32_t frame,
            std::span<const uint32_t> primitives, const VulkanIndirectScene& scene,
            std::span<const ShadowView> views);
        [[nodiscard]] bool shadowWork(uint32_t frame) const noexcept {
            return shadowPlannedFrame_ == frame && shadowItemCount_ != 0 && shadowViewCount_ != 0;
        }
        // Outside rendering, before the shadow raster: selects every view's
        // clusters.
        void recordShadowSelect(VkCommandBuffer commandBuffer, uint32_t frame);
        // Inside the rendering scope of the view named `key`, with the
        // owner's viewport, scissor and depth bias set: its cluster draws.
        void recordShadowView(VkCommandBuffer commandBuffer, uint32_t frame, uint32_t key);

        void configure(const Settings& settings) noexcept { settings_ = settings; }
        [[nodiscard]] bool enabled() const noexcept { return settings_.enabled; }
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
        // True when this frame's plan has cluster work (the payload needs
        // resolving even if the indexed path drew nothing).
        [[nodiscard]] bool drawsThisFrame(uint32_t frame) const noexcept {
            return plannedFrame_ == frame && itemCount_ != 0;
        }

    private:
        struct Item {
            uint32_t primitiveIndex = 0;
            uint32_t firstChunk = 0;
            uint64_t clusterData = 0;
            uint32_t clusterCount = 0;
            uint32_t classIndex = 0;
            uint32_t baseVertex = 0;
            uint32_t geometryIndex = 0;
        };
        static_assert(sizeof(Item) == 32);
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
            uint32_t reserved2[3];
        };
        static_assert(sizeof(Counters) == 240);
        // More steps than any hierarchy is deep (eight children per node:
        // sixteen levels cover 2^48 groups); an empty step dispatches nothing.
        static constexpr uint32_t TraversalSteps = 16;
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
        };
        struct PyramidParameters {
            int32_t sourceSize[2];
            int32_t destinationSize[2];
            int32_t sourceLevel;
        };
        static constexpr uint32_t ShadowListCount = ShadowViewCapacity * 4;
        struct ShadowCounters {
            uint32_t visible[ShadowListCount];
            uint32_t overflow[ShadowListCount];
            uint32_t drawArguments[ShadowListCount * 3];
            uint32_t tested;
            uint32_t selected;
            uint32_t reserved[2];
        };
        static_assert(sizeof(ShadowCounters) == 656);
        struct ShadowParameters {
            float worldToClip[16];
            float errorTexels;
            float worldUnitsPerTexel;
            uint32_t itemCount;
            uint32_t totalChunks;
            uint32_t capacity;
            uint32_t listBase;
            uint32_t classIndex;
            uint32_t reserved;
        };
        static_assert(sizeof(ShadowParameters) == 96);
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
        void bindCompute(VkCommandBuffer commandBuffer, uint32_t frame, VkDescriptorSet set);
        void ensurePyramids(VkExtent2D extent);
        void destroyPyramid(Pyramid& pyramid, bool deferred) noexcept;
        void writeSets(uint32_t frame);
        [[nodiscard]] VkShaderModule loadShader(const char* path) const;
        [[nodiscard]] VkPipeline createComputePipeline(const char* path,
            VkPipelineLayout layout) const;
        [[nodiscard]] VkPipeline createMeshPipeline(VkShaderModule mesh,
            VkShaderModule fragment, bool twoSided) const;
        [[nodiscard]] VkPipeline createShadowPipeline(VkShaderModule mesh,
            VkShaderModule fragment, bool twoSided) const;
        void createShadowResources();
        [[nodiscard]] ShadowParameters shadowParameters(uint32_t view,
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
        std::array<VkPipeline, ClassCount> rasterPipelines_{};
        std::array<VulkanBufferResource, FrameCount> items_{};
        std::array<VulkanBufferResource, FrameCount> counters_{};
        std::array<VulkanBufferResource, FrameCount> visible_{};
        std::array<VkDescriptorSet, FrameCount> sets_{};
        void (*drawMeshTasksIndirect_)(VkCommandBuffer, VkBuffer, VkDeviceSize,
            uint32_t, uint32_t) = nullptr;

        RenderGraph::PassId selectPass_{};
        RenderGraph::PassId reselectPass_{};
        RenderGraph::PassId lateRasterPass_{};
        RenderGraph::GraphResourceId drawArguments_{};
        RenderGraph::GraphResourceId depth_{};

        // M8.7 cluster casters.
        ShadowStatistics shadowStatistics_{};
        VkPipelineLayout shadowLayout_ = VK_NULL_HANDLE;
        VkPipeline shadowSelectPipeline_ = VK_NULL_HANDLE;
        VkPipeline shadowFinalizePipeline_ = VK_NULL_HANDLE;
        std::array<VkPipeline, ClassCount> shadowPipelines_{};
        std::array<VulkanBufferResource, FrameCount> shadowItems_{};
        std::array<VulkanBufferResource, FrameCount> shadowCounters_{};
        std::array<VulkanBufferResource, FrameCount> shadowVisible_{};
        std::array<VkDescriptorSet, FrameCount> shadowSets_{};
        std::vector<uint32_t> shadowIndexed_;
        std::array<ShadowView, ShadowViewCapacity> shadowViews_{};
        uint32_t shadowViewCount_ = 0;
        uint32_t shadowItemCount_ = 0;
        uint32_t shadowChunks_ = 0;
        uint32_t shadowClassMask_ = 0;
        uint32_t shadowPlannedFrame_ = UINT32_MAX;

        // This frame's plan.
        std::vector<uint32_t> indexedOrder_;
        uint32_t itemCount_ = 0;
        uint32_t totalChunks_ = 0;
        uint32_t classMask_ = 0;
        uint32_t plannedFrame_ = UINT32_MAX;
        VkDescriptorSet globalSet_ = VK_NULL_HANDLE;
        VkExtent2D extent_{};
        uint64_t serial_ = 0;
        uint32_t turnsSinceCut_ = 0;
        uint32_t currentPyramid_ = 0;
        bool occlusionThisFrame_ = false;
        bool historyValid_ = false;
    };

} // namespace Iridium
