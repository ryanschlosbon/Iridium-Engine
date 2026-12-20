#pragma once

// M8.3: virtualized geometry. Primitives whose model was cooked with a
// cluster DAG are taken out of the indexed main-opaque submission and drawn
// as GPU-selected clusters through a mesh shader into the visibility raster
// (same payload, same fragment stage, same resolve).
//
// Per frame: plan() splits the submission and writes one work item per
// clustered primitive; the "vgeo.select" compute pass tests every cluster of
// those primitives (frustum and level-of-detail cut) and fills one visible
// list per pipeline class with no readback; recordRaster() issues one
// indirect mesh draw per class inside the visibility raster.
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
        };

        // The feature's counters as the GPU left them the last time a frame
        // slot was reused (two frames old), for reports and tests.
        struct Statistics {
            std::array<uint32_t, 4> visibleClusters{};
            std::array<uint32_t, 4> overflowClusters{};
            uint32_t selectedClusters = 0;
            uint32_t items = 0;
            uint64_t candidateClusters = 0;
        };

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
        struct Counters {
            uint32_t visible[4];
            uint32_t overflow[4];
            uint32_t drawArguments[12];
            uint32_t selected;
            uint32_t reserved[3];
        };
        static_assert(sizeof(Counters) == 96);
        struct Parameters {
            float errorPixels;
            float viewportHeight;
            uint32_t itemCount;
            uint32_t totalChunks;
            uint32_t capacity;
            uint32_t classIndex;
            uint32_t debugMode;
            uint32_t reserved;
        };
        static constexpr uint32_t FrameCount = VulkanFrameScheduler::FramesInFlight;
        static constexpr uint32_t ClassCount = 4;

        static bool selectActive(void* owner, const VulkanFrameRecordContext& frame);
        static void executeSelect(void* owner, VulkanPassContext& context);
        void recordSelect(VkCommandBuffer commandBuffer, uint32_t frame);
        [[nodiscard]] VkShaderModule loadShader(const char* path) const;
        [[nodiscard]] VkPipeline createComputePipeline(const char* path) const;
        [[nodiscard]] VkPipeline createMeshPipeline(VkShaderModule mesh,
            VkShaderModule fragment, bool twoSided) const;
        [[nodiscard]] Parameters parameters(uint32_t classIndex) const noexcept;

        Settings settings_{};
        Statistics statistics_{};
        const VulkanFeatureContext* context_ = nullptr;
        VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
        VkDescriptorSetLayout emptySetLayout_ = VK_NULL_HANDLE;
        VkPipelineLayout layout_ = VK_NULL_HANDLE;
        VkPipeline selectPipeline_ = VK_NULL_HANDLE;
        VkPipeline finalizePipeline_ = VK_NULL_HANDLE;
        std::array<VkPipeline, ClassCount> rasterPipelines_{};
        std::array<VulkanBufferResource, FrameCount> items_{};
        std::array<VulkanBufferResource, FrameCount> counters_{};
        std::array<VulkanBufferResource, FrameCount> visible_{};
        std::array<VkDescriptorSet, FrameCount> sets_{};
        void (*drawMeshTasksIndirect_)(VkCommandBuffer, VkBuffer, VkDeviceSize,
            uint32_t, uint32_t) = nullptr;

        RenderGraph::PassId selectPass_{};
        RenderGraph::GraphResourceId drawArguments_{};

        // This frame's plan.
        std::vector<uint32_t> indexedOrder_;
        uint32_t itemCount_ = 0;
        uint32_t totalChunks_ = 0;
        uint32_t classMask_ = 0;
        uint32_t plannedFrame_ = UINT32_MAX;
        VkDescriptorSet globalSet_ = VK_NULL_HANDLE;
        VkExtent2D extent_{};
    };

} // namespace Iridium
