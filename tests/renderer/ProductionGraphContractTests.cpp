// Compiled production render-graph contracts (pure CPU). Replaces the
// VulkanProductionRenderGraph.cpp / backend source-text checks of
// Stage3ArchitectureTests groups 2 and 4 with assertions on the graph the
// executor actually receives: pass order, read/write wiring, load operations and
// the usage of qualification-only TransferSource reads. Also encodes the ADR
// invariants that are visible in the graph: one clustered-light product read by
// every lit consumer, and scene-linear AP1 until the single output transform.

#include "GraphQuery.h"
#include "TestHarness.h"

#include "renderer/lighting/ClusteredLighting.h"
#include "renderer/vulkan/VulkanBloomFeature.h"
#include "renderer/vulkan/VulkanProductionRenderGraph.h"

#include <algorithm>
#include <array>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

    using namespace Iridium;
    using RenderGraph::Access;
    using RenderGraph::LoadOp;
    using Iridium::Test::GraphQuery;

    constexpr VkExtent2D SceneExtent{ 1920, 1080 };
    constexpr VkExtent2D Ordinary2Atlas{ 960, 528 };
    constexpr VkExtent2D Hero4Atlas{ 1920, 528 };
    constexpr VkExtent2D Cinematic8Atlas{ 1920, 1072 };

    RenderGraph::CompiledGraph layeredGraph(VulkanLayeredGraphConfig layered,
        VulkanProductionGraphFeatures features = {}, bool hdr10 = false) {
        return buildVulkanProductionRenderGraph(SceneExtent,
            hdr10 ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_B8G8R8A8_SRGB,
            hdr10 ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_B8G8R8A8_SRGB, hdr10,
            GBufferLayout::CanonicalReference, {}, 4096, 8192, true, layered,
            features);
    }

    // Every optional pass enabled at once.
    RenderGraph::CompiledGraph fullGraph(bool hdr10) {
        return layeredGraph(VulkanLayeredGraphConfig{
                Ordinary2Atlas, Hero4Atlas, Cinematic8Atlas, true },
            VulkanProductionGraphFeatures{ .depthPyramid = true,
                .virtualShadowWorkingSetBytes = 1u << 20 }, hdr10);
    }

    bool testOrdinary2CompositionWiring() {
        const RenderGraph::CompiledGraph compiled =
            layeredGraph(VulkanLayeredGraphConfig{ Ordinary2Atlas });
        const GraphQuery graph(compiled);
        IRIDIUM_CHECK(graph.ordered({ "transparent.sorted.forward",
            "transparent.layered.entry.capture", "transparent.layered.exit.capture",
            "transparent.layered.local-compose",
            "transparent.layered.validation-readback-hook",
            "transparent.layered.compose-hook", "transparent.compatibility.forward",
            "bloom-hook", "output-transform" }));

        // Paired capture: exit reads the entry products it peels behind.
        IRIDIUM_CHECK(graph.writes("transparent.layered.entry.capture",
            "depth.layered.entry", Access::DepthAttachmentWrite, LoadOp::Clear));
        IRIDIUM_CHECK(graph.writes("transparent.layered.entry.capture",
            "identity.layered.entry", Access::ColorAttachment, LoadOp::Clear));
        IRIDIUM_CHECK(graph.reads("transparent.layered.entry.capture",
            "gbuffer.material-flags", Access::SampledRead));
        IRIDIUM_CHECK(graph.reads("transparent.layered.exit.capture",
            "depth.layered.entry", Access::SampledRead));
        IRIDIUM_CHECK(graph.reads("transparent.layered.exit.capture",
            "identity.layered.entry", Access::SampledRead));
        IRIDIUM_CHECK(graph.writes("transparent.layered.exit.capture",
            "identity.layered.exit", Access::ColorAttachment, LoadOp::Clear));

        // Local composition clears its atlas product and consumes both
        // interfaces plus the refraction pyramids.
        IRIDIUM_CHECK(graph.writes("transparent.layered.local-compose",
            "scene.layered.local-color", Access::ColorAttachment, LoadOp::Clear));
        for (const char* input : { "depth.layered.entry", "identity.layered.entry",
                "depth.layered.exit", "identity.layered.exit",
                "scene.refraction-color-pyramid", "depth.refraction-nearest-pyramid" })
            IRIDIUM_CHECK_MSG(graph.reads("transparent.layered.local-compose", input,
                Access::SampledRead), input);

        // Scene resolve: samples local colour and entry identity, tests opaque
        // depth read-only, and loads (never clears) the HDR scene colour.
        IRIDIUM_CHECK(graph.reads("transparent.layered.compose-hook",
            "scene.layered.local-color", Access::SampledRead));
        IRIDIUM_CHECK(graph.reads("transparent.layered.compose-hook",
            "identity.layered.entry", Access::SampledRead));
        IRIDIUM_CHECK(graph.reads("transparent.layered.compose-hook", "depth.opaque",
            Access::DepthAttachmentRead));
        IRIDIUM_CHECK(graph.writes("transparent.layered.compose-hook", "scene.color",
            Access::ColorAttachment, LoadOp::Load));
        IRIDIUM_CHECK(!graph.writes("transparent.layered.compose-hook", "depth.opaque",
            Access::DepthAttachmentWrite));
        return true;
    }

    bool testDeepTierWiring() {
        const RenderGraph::CompiledGraph compiled = layeredGraph(
            VulkanLayeredGraphConfig{ {}, Hero4Atlas, Cinematic8Atlas });
        const GraphQuery graph(compiled);
        for (const auto& [tier, count] : { std::pair{ std::string("hero4"), 4u },
                std::pair{ std::string("cinematic8"), 8u } }) {
            const std::string prefix = "transparent.layered." + tier;
            std::vector<std::string> captures;
            for (uint32_t index = 0; index < count; ++index) {
                const std::string suffix = tier + ".interface." + std::to_string(index);
                const std::string capture = prefix + ".interface." +
                    std::to_string(index) + ".capture";
                captures.push_back(capture);
                IRIDIUM_CHECK_MSG(graph.writes(capture, "depth.layered." + suffix,
                    Access::DepthAttachmentWrite, LoadOp::Clear), capture);
                IRIDIUM_CHECK_MSG(graph.writes(capture, "identity.layered." + suffix,
                    Access::ColorAttachment, LoadOp::Clear), capture);
                if (index > 0) {
                    const std::string previous = tier + ".interface." +
                        std::to_string(index - 1);
                    IRIDIUM_CHECK_MSG(graph.reads(capture, "depth.layered." + previous,
                        Access::SampledRead), capture);
                    IRIDIUM_CHECK_MSG(graph.reads(capture, "identity.layered." + previous,
                        Access::SampledRead), capture);
                    IRIDIUM_CHECK(graph.passOrder(captures[index - 1]) <
                        graph.passOrder(capture));
                }
                if (deepLayeredTerminationInterface(index, count)) {
                    const std::string terminate = prefix + ".interface." +
                        std::to_string(index) + ".terminate-tiles";
                    IRIDIUM_CHECK_MSG(graph.writes(terminate,
                        "termination.layered." + suffix, Access::StorageWrite), terminate);
                    IRIDIUM_CHECK(graph.passOrder(capture) < graph.passOrder(terminate));
                    IRIDIUM_CHECK(graph.pass(terminate)->queue ==
                        RenderGraph::QueueClass::Compute);
                }
                IRIDIUM_CHECK_MSG(graph.reads(prefix + ".local-compose",
                    "depth.layered." + suffix, Access::SampledRead), suffix);
                IRIDIUM_CHECK_MSG(graph.reads(prefix + ".local-compose",
                    "identity.layered." + suffix, Access::SampledRead), suffix);
            }
            IRIDIUM_CHECK(graph.writes(prefix + ".local-compose",
                "scene.layered." + tier + ".local-color", Access::ColorAttachment,
                LoadOp::Clear));
            IRIDIUM_CHECK(graph.passOrder(captures.back()) <
                graph.passOrder(prefix + ".local-compose"));
            IRIDIUM_CHECK(graph.passOrder(prefix + ".local-compose") <
                graph.passOrder(prefix + ".validation-readback-hook"));
            // The combined resolve reads each tier's first interface identity
            // and its local colour.
            IRIDIUM_CHECK(graph.reads("transparent.layered.deep.compose-hook",
                "identity.layered." + tier + ".interface.0", Access::SampledRead));
            IRIDIUM_CHECK(graph.reads("transparent.layered.deep.compose-hook",
                "scene.layered." + tier + ".local-color", Access::SampledRead));
            IRIDIUM_CHECK(graph.passOrder(prefix + ".local-compose") <
                graph.passOrder("transparent.layered.deep.compose-hook"));
        }
        IRIDIUM_CHECK(graph.writes("transparent.layered.deep.compose-hook", "scene.color",
            Access::ColorAttachment, LoadOp::Load));
        IRIDIUM_CHECK(graph.reads("transparent.layered.deep.compose-hook", "depth.opaque",
            Access::DepthAttachmentRead));
        IRIDIUM_CHECK(graph.ordered({ "transparent.layered.deep.compose-hook",
            "transparent.compatibility.forward" }));
        return true;
    }

    bool testWeightedOitWiring() {
        const RenderGraph::CompiledGraph compiled =
            layeredGraph(VulkanLayeredGraphConfig{ {}, {}, {}, true });
        const GraphQuery graph(compiled);
        IRIDIUM_CHECK(graph.ordered({ "transparent.compatibility.forward",
            "transparent.oit.accumulate", "transparent.oit.resolve", "bloom-hook" }));
        IRIDIUM_CHECK(graph.writes("transparent.oit.accumulate",
            "transparency.oit.accumulation", Access::ColorAttachment, LoadOp::Clear));
        IRIDIUM_CHECK(graph.writes("transparent.oit.accumulate",
            "transparency.oit.revealage", Access::ColorAttachment, LoadOp::Clear));
        IRIDIUM_CHECK(graph.reads("transparent.oit.accumulate", "depth.opaque",
            Access::DepthAttachmentRead));
        IRIDIUM_CHECK(graph.writers("depth.opaque").back() ==
            std::string_view("transparent.compatibility.forward"));
        IRIDIUM_CHECK(graph.reads("transparent.oit.resolve",
            "transparency.oit.accumulation", Access::SampledRead));
        IRIDIUM_CHECK(graph.reads("transparent.oit.resolve",
            "transparency.oit.revealage", Access::SampledRead));
        IRIDIUM_CHECK(graph.writes("transparent.oit.resolve", "scene.color",
            Access::ColorAttachment, LoadOp::Load));
        IRIDIUM_CHECK(graph.users("transparency.oit.accumulation").size() == 2u);
        return true;
    }

    // Qualification readbacks are graph-visible: TransferSource only appears on
    // readback/capture hooks, which never write scene-visible images.
    bool testTransferSourceOnlyOnHooks() {
        for (const bool hdr10 : { false, true }) {
            const RenderGraph::CompiledGraph compiled = fullGraph(hdr10);
            const GraphQuery graph(compiled);
            uint32_t hookCount = 0;
            for (const RenderGraph::CompiledPass& pass : compiled.passes()) {
                bool readsTransferSource = false;
                for (const auto& usage : graph.usages(pass))
                    readsTransferSource |= !usage.write &&
                        usage.access == Access::TransferSource;
                if (!readsTransferSource) continue;
                ++hookCount;
                const std::string_view name = pass.name;
                IRIDIUM_CHECK_MSG(name.find("readback") != std::string_view::npos ||
                    name == "final-capture-hook" ||
                    name == "scene-color-capture-hook", name);
                for (const auto& usage : graph.usages(pass)) {
                    if (!usage.write) continue;
                    const auto* resource = graph.resourceAt(usage.logicalResourceIndex);
                    IRIDIUM_CHECK(resource != nullptr);
                    IRIDIUM_CHECK_MSG(resource->desc.lifetime ==
                        RenderGraph::ResourceLifetime::External &&
                        resource->desc.type == RenderGraph::ResourceType::Buffer,
                        name << " writes " << resource->name);
                }
            }
            // Ordinary2, both deep tiers, depth pyramid, the scene-linear and
            // the final capture.
            IRIDIUM_CHECK(hookCount >= 6u);
            IRIDIUM_CHECK(graph.reads("scene-color-capture-hook", "scene.color",
                Access::TransferSource));
            IRIDIUM_CHECK(graph.pass("scene-color-capture-hook")->queue ==
                RenderGraph::QueueClass::Transfer);
            IRIDIUM_CHECK(graph.hasPass("final-capture-hook"));
            IRIDIUM_CHECK(graph.reads("final-capture-hook", "scene.color",
                Access::TransferSource));
            IRIDIUM_CHECK(graph.reads("final-capture-hook", "output.display",
                Access::TransferSource));
        }
        return true;
    }

    // ADR: scene-linear AP1 until the single output transform.
    bool testSingleOutputTransform() {
        for (const bool hdr10 : { false, true }) {
            const RenderGraph::CompiledGraph compiled = fullGraph(hdr10);
            const GraphQuery graph(compiled);
            const auto outputWriters = graph.writers("output.display");
            IRIDIUM_CHECK(outputWriters.size() == 1u &&
                outputWriters.front() == "output-transform");
            IRIDIUM_CHECK(graph.reads("output-transform", "scene.color",
                Access::SampledRead));
            const auto transform = *graph.passOrder("output-transform");
            for (const std::string_view writer : graph.writers("scene.color"))
                IRIDIUM_CHECK_MSG(*graph.passOrder(writer) < transform, writer);
            for (const std::string_view user : graph.users("scene.color")) {
                if (*graph.passOrder(user) <= transform) continue;
                IRIDIUM_CHECK_MSG(user == "final-capture-hook", user);
            }
            // The scene-linear capture reads the last scene writer's output.
            for (const std::string_view writer : graph.writers("scene.color"))
                IRIDIUM_CHECK_MSG(*graph.passOrder(writer) <
                    *graph.passOrder("scene-color-capture-hook"), writer);
            const auto* sceneColor = graph.resource("scene.color");
            IRIDIUM_CHECK(sceneColor != nullptr &&
                sceneColor->desc.image.format == RenderGraph::Format::Rgba16Float);
            // Scene-linear capture, output transform, final capture, then UI.
            IRIDIUM_CHECK(graph.ordered({ "scene-color-capture-hook", "bloom-hook",
                "output-transform", "final-capture-hook",
                hdr10 ? "ui-compose" : "ui-present" }));
            if (hdr10) {
                IRIDIUM_CHECK(graph.ordered({ "output-transform", "ui-compose",
                    "hdr10-encode-present" }));
                IRIDIUM_CHECK(graph.writers("swapchain").size() == 1u &&
                    graph.writers("swapchain").front() == "hdr10-encode-present");
            } else {
                IRIDIUM_CHECK(graph.ordered({ "output-transform", "ui-present" }));
                IRIDIUM_CHECK(graph.writers("swapchain").front() == "ui-present");
            }
        }
        return true;
    }

    // ADR: one clustered-light representation for deferred and forward.
    bool testOneClusteredLightProduct() {
        const RenderGraph::CompiledGraph compiled = fullGraph(false);
        const GraphQuery graph(compiled);
        const std::array product{ kClusterGlobalResourceName, kClusterHeaderResourceName,
            kClusterIndexResourceName, kClusterFallbackResourceName };
        for (const char* name : product) IRIDIUM_CHECK(graph.resource(name) != nullptr);
        const std::array consumers{ "lighting", "forward-opaque",
            "transparent.sorted.forward", "transparent.layered.local-compose",
            "transparent.layered.hero4.local-compose",
            "transparent.layered.cinematic8.local-compose",
            "transparent.compatibility.forward", "transparent.oit.accumulate" };
        for (const char* consumer : consumers) {
            IRIDIUM_CHECK_MSG(graph.hasPass(consumer), consumer);
            for (const char* name : product)
                IRIDIUM_CHECK_MSG(graph.reads(consumer, name, Access::StorageRead),
                    consumer << " does not read " << name);
            for (const char* shadow : { "shadow.directional", "shadow.spot",
                    "shadow.point.256", "shadow.point.512", "shadow.point.1024" })
                IRIDIUM_CHECK_MSG(graph.reads(consumer, shadow, Access::SampledRead),
                    consumer << " does not read " << shadow);
        }
        const auto finalize = *graph.passOrder("lighting.cluster.finalize");
        for (const char* name : product) {
            for (const std::string_view writer : graph.writers(name)) {
                IRIDIUM_CHECK_MSG(writer.starts_with("lighting.cluster."), writer);
                IRIDIUM_CHECK(*graph.passOrder(writer) <= finalize);
            }
        }
        IRIDIUM_CHECK(finalize < *graph.passOrder("lighting"));
        // Exactly one set of cluster resources exists in the graph.
        std::set<std::string> clusterResources;
        for (const auto& resource : compiled.resources())
            if (resource.name.starts_with("lighting.cluster."))
                clusterResources.insert(resource.name);
        for (const char* name : product) IRIDIUM_CHECK(clusterResources.count(name) == 1u);
        return true;
    }

    // M7R R2.9: a backend with no extension attached (every production run,
    // and every IRIDIUM_QUALIFICATION=OFF build) declares no hook passes.
    // The graph then differs from the qualification graph only by the
    // validation readback hooks and the scene-linear capture hook (R3b.5);
    // final-capture-hook stays (retained editor views use it). The VSM depth
    // snapshot changes a usage, not a pass.
    bool testNullExtensionGraphDiffersOnlyByHooks() {
        const auto passNames = [](const RenderGraph::CompiledGraph& compiled) {
            std::vector<std::string> names;
            for (const RenderGraph::CompiledPass& pass : compiled.passes())
                names.emplace_back(pass.name);
            return names;
        };
        // What VulkanQualificationExtension declares without the VSM oracle.
        constexpr VulkanGraphHooks qualificationHooks{ .depthPyramidValidation = true,
            .layeredValidation = true, .virtualShadowDepthSnapshot = false,
            .sceneColorCapture = true };
        const std::array<VulkanLayeredGraphConfig, 2> layeredConfigs{
            VulkanLayeredGraphConfig{},
            VulkanLayeredGraphConfig{ Ordinary2Atlas, Hero4Atlas, Cinematic8Atlas, true } };
        for (const bool hdr10 : { false, true }) {
            for (const VulkanLayeredGraphConfig& layered : layeredConfigs) {
                for (const bool depthPyramid : { false, true }) {
                    VulkanProductionGraphFeatures features{
                        .depthPyramid = depthPyramid,
                        .virtualShadowWorkingSetBytes = depthPyramid ? 1u << 20 : 0u };
                    features.hooks = qualificationHooks;
                    const std::vector<std::string> on =
                        passNames(layeredGraph(layered, features, hdr10));
                    features.hooks = VulkanGraphHooks::none();
                    const std::vector<std::string> off =
                        passNames(layeredGraph(layered, features, hdr10));
                    std::vector<std::string> onWithoutHooks;
                    for (const std::string& name : on)
                        if (!name.ends_with("validation-readback-hook") &&
                            name != "scene-color-capture-hook")
                            onWithoutHooks.push_back(name);
                    IRIDIUM_CHECK(off == onWithoutHooks);
                    IRIDIUM_CHECK(std::ranges::find(off, std::string("final-capture-hook"))
                        != off.end());
                    IRIDIUM_CHECK(std::ranges::find(on,
                        std::string("scene-color-capture-hook")) != on.end());
                    IRIDIUM_CHECK(std::ranges::find(off,
                        std::string("scene-color-capture-hook")) == off.end());
                    // The default (empty-scene) graph differs only by the
                    // scene-linear capture hook.
                    const bool optionalProducts = depthPyramid ||
                        layered.ordinary2AtlasExtent.width != 0u;
                    IRIDIUM_CHECK(optionalProducts || on.size() == off.size() + 1u);
                }
            }
        }
        // VSM depth snapshot: same passes; only the request readback's scene
        // depth TransferSource read differs.
        VulkanProductionGraphFeatures vsm{ .virtualShadowWorkingSetBytes = 1u << 20 };
        vsm.hooks = VulkanGraphHooks::none();
        const RenderGraph::CompiledGraph withoutSnapshot =
            layeredGraph(VulkanLayeredGraphConfig{}, vsm);
        vsm.hooks.virtualShadowDepthSnapshot = true;
        const RenderGraph::CompiledGraph withSnapshot =
            layeredGraph(VulkanLayeredGraphConfig{}, vsm);
        IRIDIUM_CHECK(passNames(withSnapshot) == passNames(withoutSnapshot));
        IRIDIUM_CHECK(GraphQuery(withSnapshot).reads("shadow.virtual.request-readback",
            "depth.opaque", Access::TransferSource));
        IRIDIUM_CHECK(!GraphQuery(withoutSnapshot).reads("shadow.virtual.request-readback",
            "depth.opaque", Access::TransferSource));
        return true;
    }

    // M7R R3b.7/R3b.8: previously undeclared GPU work becomes graph passes.
    // Declaring them at matching positions must keep the R3b.6 compiled order
    // as a subsequence (the passes below removed, the rest is unchanged) and
    // leave every physical slot's membership unchanged (their resources are
    // imported). The golden was generated from the R3b.6 graph.
    struct GoldenTopology {
        const char* name;
        std::vector<std::string_view> passes;
        std::vector<std::vector<std::string_view>> slots;
    };
    const std::vector<GoldenTopology>& r3b6Golden() {
        static const std::vector<GoldenTopology> golden{
#include "fixtures/ProductionGraphR3b6Golden.inc"
        };
        return golden;
    }
    constexpr std::array<std::string_view, 6> DeclaredSinceR3b6{
        "shadow.directional.compact", "shadow.spot.compact", "shadow.point.compact",
        "gpu-scene.opaque.compact", "lighting.probe-cluster", "probe.capture" };
    // Transient resources added after R3b.6 (M9.1, M7.10.2). They are left out
    // of the slot comparison, so the golden still pins every earlier
    // resource's slot membership; slots that held only these resources are
    // dropped.
    constexpr std::array<std::string_view, 2> ResourcesSinceR3b6{ "gbuffer.velocity",
        "lighting.cluster.light-bounds" };

    bool testDeclaredWorkKeepsOrderAndSlots() {
        const VulkanLayeredGraphConfig all{ Ordinary2Atlas, Hero4Atlas, Cinematic8Atlas, true };
        const VulkanProductionGraphFeatures full{ .depthPyramid = true,
            .virtualShadowWorkingSetBytes = 1u << 20 };
        VulkanProductionGraphFeatures fullNone = full;
        fullNone.hooks = VulkanGraphHooks::none();
        VulkanProductionGraphFeatures lean{ .depthPyramid = true,
            .clusterTelemetryReadback = false };
        lean.hooks = VulkanGraphHooks::none();
        const std::array<std::pair<const char*, RenderGraph::CompiledGraph>, 6> topologies{ {
            { "default-sdr", layeredGraph({}) },
            { "default-hdr10", layeredGraph({}, {}, true) },
            { "full-sdr", layeredGraph(all, full) },
            { "full-hdr10", layeredGraph(all, full, true) },
            { "full-sdr-no-hooks", layeredGraph(all, fullNone) },
            { "lean-depth-pyramid", layeredGraph({}, lean) },
        } };
        IRIDIUM_CHECK(r3b6Golden().size() == topologies.size());
        for (size_t index = 0; index < topologies.size(); ++index) {
            const auto& [name, compiled] = topologies[index];
            const GoldenTopology& golden = r3b6Golden()[index];
            IRIDIUM_CHECK_MSG(std::string_view(golden.name) == name, name);
            std::vector<std::string_view> previous;
            for (const RenderGraph::CompiledPass& pass : compiled.passes())
                if (std::ranges::find(DeclaredSinceR3b6, pass.name) ==
                    DeclaredSinceR3b6.end())
                    previous.push_back(pass.name);
            IRIDIUM_CHECK_MSG(previous == golden.passes, name);
            std::vector<std::vector<std::string_view>> slots;
            for (const RenderGraph::PhysicalResourceSlot& slot : compiled.physicalSlots()) {
                std::vector<std::string_view> members;
                for (const uint32_t logical : slot.logicalResources) {
                    const std::string_view member = compiled.resources()[logical].name;
                    if (std::ranges::find(ResourcesSinceR3b6, member) == ResourcesSinceR3b6.end())
                        members.push_back(member);
                }
                if (!members.empty()) slots.push_back(std::move(members));
            }
            IRIDIUM_CHECK_MSG(slots.size() == golden.slots.size(), name);
            for (size_t slot = 0; slot < golden.slots.size() && slot < slots.size(); ++slot)
                IRIDIUM_CHECK_MSG(slots[slot] == golden.slots[slot], name << " slot " << slot);

            // Producers run directly before their consumers (shadows, gbuffer).
            const GraphQuery graph(compiled);
            for (const auto& [producer, consumer] : {
                    std::pair{ "shadow.directional.compact", "shadow.directional" },
                    std::pair{ "shadow.spot.compact", "shadow.spot" },
                    std::pair{ "shadow.point.compact", "shadow.point" },
                    std::pair{ "gpu-scene.opaque.compact", "gbuffer" } }) {
                IRIDIUM_CHECK_MSG(*graph.passOrder(producer) + 1u ==
                    *graph.passOrder(consumer), name << ' ' << producer);
                IRIDIUM_CHECK(graph.pass(producer)->queue == RenderGraph::QueueClass::Compute);
                const std::string view = std::string(producer).substr(0,
                    std::string_view(producer).size() - std::string_view(".compact").size());
                for (const char* suffix : { ".indirect-commands", ".indirect-counts" }) {
                    const std::string buffer = view + suffix;
                    IRIDIUM_CHECK_MSG(graph.writes(producer, buffer,
                        Access::StorageReadWrite), buffer);
                    IRIDIUM_CHECK_MSG(graph.reads(consumer, buffer, Access::IndirectRead),
                        buffer);
                    const auto* resource = graph.resource(buffer);
                    IRIDIUM_CHECK(resource != nullptr && resource->desc.imported &&
                        resource->desc.buffer.variableSize &&
                        resource->physicalSlot == RenderGraph::InvalidIndex);
                }
            }
            IRIDIUM_CHECK(graph.ordered({ "gbuffer", "lighting.probe-cluster",
                "lighting.cluster.clear" }));
            // R3b.8: probe capture runs after the shadow passes whose maps it
            // samples and before the opaque compaction.
            IRIDIUM_CHECK(*graph.passOrder("shadow.point") + 1u ==
                *graph.passOrder("probe.capture"));
            IRIDIUM_CHECK(*graph.passOrder("probe.capture") + 1u ==
                *graph.passOrder("gpu-scene.opaque.compact"));
            for (const char* shadow : { "shadow.directional", "shadow.spot",
                    "shadow.point.256", "shadow.point.512", "shadow.point.1024" })
                IRIDIUM_CHECK_MSG(graph.reads("probe.capture", shadow,
                    Access::SampledRead), shadow);
            IRIDIUM_CHECK(graph.usages(*graph.pass("probe.capture")).size() == 5u);

            // R3b.9: the depth-pyramid history is an imported image sampled by
            // the opaque compaction, rebuilt by the pyramid pass and copied by
            // its validation hook.
            const auto* history = graph.resource("depth.occlusion-pyramid.history");
            IRIDIUM_CHECK_MSG((history != nullptr) == graph.hasPass(
                "depth.occlusion-pyramid.build"), name);
            if (history != nullptr) {
                IRIDIUM_CHECK(history->desc.imported &&
                    history->physicalSlot == RenderGraph::InvalidIndex &&
                    history->desc.image.format == RenderGraph::Format::R32Float &&
                    history->desc.image.mipLevels == 11u);
                IRIDIUM_CHECK(graph.reads("gpu-scene.opaque.compact",
                    "depth.occlusion-pyramid.history", Access::SampledRead));
                IRIDIUM_CHECK(graph.writes("depth.occlusion-pyramid.build",
                    "depth.occlusion-pyramid.history", Access::StorageReadWrite));
                IRIDIUM_CHECK(graph.hasPass(
                    "depth.occlusion-pyramid.validation-readback-hook") ==
                    graph.reads("depth.occlusion-pyramid.validation-readback-hook",
                        "depth.occlusion-pyramid.history", Access::TransferSource));
            }
            for (const char* buffer : { "lighting.probe-cluster.headers",
                    "lighting.probe-cluster.indices" }) {
                IRIDIUM_CHECK(graph.writes("lighting.probe-cluster", buffer,
                    Access::StorageWrite));
                IRIDIUM_CHECK_MSG(graph.reads("lighting", buffer, Access::StorageRead),
                    buffer);
            }
        }
        return true;
    }

    // M7R R4a: every clearing attachment carries the exact value its render
    // pass clears with (R4 design inventory, bd89494), so dynamic-rendering
    // plans clear bit-identically; read-only depth is LOAD + NONE.
    bool testClearValuesMatchRenderPasses() {
        using RenderGraph::ClearValue;
        using RenderGraph::StoreOp;
        const ClearValue opaqueBlack = ClearValue::color(0.0f, 0.0f, 0.0f, 1.0f);
        const ClearValue transparentBlack = ClearValue::color(0.0f, 0.0f, 0.0f, 0.0f);
        const ClearValue zeroUint = ClearValue::colorUint(0u);
        const ClearValue farDepth = ClearValue::depthStencil(1.0f, 0u);
        for (const bool hdr10 : { false, true }) {
            const RenderGraph::CompiledGraph compiled = fullGraph(hdr10);
            const GraphQuery graph(compiled);
            std::vector<std::pair<std::string, std::string>> checked;
            const auto clears = [&](std::string_view pass, std::string_view resource,
                const ClearValue& value) {
                checked.emplace_back(pass, resource);
                for (const auto& usage : graph.usagesOf(pass, resource))
                    if (usage.write && usage.loadOp == LoadOp::Clear &&
                        usage.storeOp == StoreOp::Store && usage.clearValue == value)
                        return true;
                return false;
            };
            IRIDIUM_CHECK(clears("shadow.directional", "shadow.directional", farDepth));
            IRIDIUM_CHECK(clears("gbuffer", "gbuffer.normal", opaqueBlack));
            IRIDIUM_CHECK(clears("gbuffer", "gbuffer.albedo", opaqueBlack));
            IRIDIUM_CHECK(clears("gbuffer", "gbuffer.emissive", transparentBlack));
            IRIDIUM_CHECK(clears("gbuffer", "gbuffer.f0-roughness", opaqueBlack));
            IRIDIUM_CHECK(clears("gbuffer", "gbuffer.material-flags", zeroUint));
            IRIDIUM_CHECK(clears("gbuffer", "depth.opaque", farDepth));
            IRIDIUM_CHECK(clears("lighting", "scene.color", opaqueBlack));
            for (const char* side : { "entry", "exit" }) {
                const std::string pass = std::string("transparent.layered.") + side + ".capture";
                IRIDIUM_CHECK_MSG(clears(pass, std::string("depth.layered.") + side, farDepth), pass);
                IRIDIUM_CHECK_MSG(clears(pass, std::string("identity.layered.") + side, zeroUint),
                    pass);
            }
            IRIDIUM_CHECK(clears("transparent.layered.local-compose",
                "scene.layered.local-color", transparentBlack));
            for (const auto& [tier, count] : { std::pair{ std::string("hero4"), 4u },
                    std::pair{ std::string("cinematic8"), 8u } }) {
                for (uint32_t index = 0; index < count; ++index) {
                    const std::string suffix = tier + ".interface." + std::to_string(index);
                    const std::string pass = "transparent.layered." + suffix + ".capture";
                    IRIDIUM_CHECK_MSG(clears(pass, "depth.layered." + suffix, farDepth), pass);
                    IRIDIUM_CHECK_MSG(clears(pass, "identity.layered." + suffix, zeroUint), pass);
                }
                IRIDIUM_CHECK(clears("transparent.layered." + tier + ".local-compose",
                    "scene.layered." + tier + ".local-color", transparentBlack));
            }
            IRIDIUM_CHECK(clears("transparent.oit.accumulate", "transparency.oit.accumulation",
                transparentBlack));
            IRIDIUM_CHECK(clears("transparent.oit.accumulate", "transparency.oit.revealage",
                ClearValue::color(1.0f, 0.0f, 0.0f, 0.0f)));
            IRIDIUM_CHECK(clears("output-transform", "output.display", opaqueBlack));
            // M9.1: velocity is cleared to zero motion.
            IRIDIUM_CHECK(clears("gbuffer", "gbuffer.velocity", transparentBlack));
            if (hdr10) {
                IRIDIUM_CHECK(clears("ui-compose", "output.ui-composition", opaqueBlack));
                IRIDIUM_CHECK(clears("hdr10-encode-present", "swapchain", opaqueBlack));
            }
            else {
                IRIDIUM_CHECK(clears("ui-present", "swapchain", opaqueBlack));
            }
            // Nothing else clears: spot/point shadows and every scene-colour
            // writer after lighting load.
            for (const RenderGraph::CompiledPass& pass : compiled.passes()) {
                for (const auto& usage : graph.usages(pass)) {
                    const std::string resource = graph.resourceAt(usage.logicalResourceIndex)->name;
                    if (usage.loadOp == LoadOp::Clear)
                        IRIDIUM_CHECK_MSG(std::ranges::find(checked,
                            std::pair{ std::string(pass.name), resource }) != checked.end(),
                            pass.name << " clears " << resource);
                    else
                        IRIDIUM_CHECK(usage.clearValue == ClearValue{});
                    if (!usage.write && usage.access == Access::DepthAttachmentRead)
                        IRIDIUM_CHECK_MSG(usage.loadOp == LoadOp::Load &&
                            usage.storeOp == StoreOp::None, pass.name);
                    if (usage.write && usage.storeOp != StoreOp::Store)
                        IRIDIUM_CHECK_MSG(false, pass.name << " does not store " << resource);
                }
            }
            IRIDIUM_CHECK(graph.writes("shadow.spot", "shadow.spot",
                Access::DepthAttachmentWrite, LoadOp::Load));
            IRIDIUM_CHECK(graph.writes("shadow.point", "shadow.point.1024",
                Access::DepthAttachmentWrite, LoadOp::Load));
        }
        return true;
    }

    // M9.5: auto-exposure is declared only in Auto mode. Manual keeps the
    // graph exactly (no exposure pass, resource or History pair); Auto meters
    // the resolved colour after TAA and before bloom and the output, writes a
    // SurviveCut History buffer pair, and its state reaches TAA (previous)
    // and the output transform (current) as declared storage reads.
    bool testAutoExposureDeclaration() {
        for (const bool taa : { false, true }) {
            VulkanProductionGraphFeatures manualFeatures{};
            manualFeatures.temporalAntiAliasing = taa;
            const RenderGraph::CompiledGraph manual = layeredGraph({}, manualFeatures);
            const GraphQuery manualGraph(manual);
            IRIDIUM_CHECK(!manualGraph.hasPass("post.exposure.histogram"));
            IRIDIUM_CHECK(!manualGraph.hasPass("post.exposure.adapt"));
            for (const auto& resource : manual.resources())
                IRIDIUM_CHECK_MSG(resource.name.rfind("exposure", 0) != 0, resource.name);
            IRIDIUM_CHECK(manual.historyPairs().size() == (taa ? 1u : 0u));
            IRIDIUM_CHECK(manual.topologyHash() == layeredGraph({}, manualFeatures).topologyHash());

            VulkanProductionGraphFeatures autoFeatures = manualFeatures;
            autoFeatures.autoExposure = true;
            const RenderGraph::CompiledGraph compiled = layeredGraph({}, autoFeatures);
            const GraphQuery graph(compiled);
            IRIDIUM_CHECK(compiled.topologyHash() != manual.topologyHash());
            const std::string_view resolved = taa ? "taa.history.current" : "scene.color";
            IRIDIUM_CHECK(graph.pass("post.exposure.histogram")->queue ==
                RenderGraph::QueueClass::Compute);
            IRIDIUM_CHECK(graph.reads("post.exposure.histogram", resolved, Access::SampledRead));
            IRIDIUM_CHECK(graph.writes("post.exposure.histogram", "exposure.histogram-rows",
                Access::StorageWrite));
            IRIDIUM_CHECK(graph.reads("post.exposure.adapt", "exposure.histogram-rows",
                Access::StorageRead));
            IRIDIUM_CHECK(graph.reads("post.exposure.adapt", "exposure.previous",
                Access::StorageRead));
            IRIDIUM_CHECK(graph.writes("post.exposure.adapt", "exposure.current",
                Access::StorageWrite));
            IRIDIUM_CHECK(graph.writers("exposure.current").size() == 1u);
            IRIDIUM_CHECK(graph.reads("output-transform", "exposure.current", Access::StorageRead));
            IRIDIUM_CHECK(graph.reads("final-capture-hook", "exposure.current",
                Access::TransferSource));
            IRIDIUM_CHECK(graph.reads("final-capture-hook", "exposure.metering",
                Access::TransferSource));
            IRIDIUM_CHECK(graph.ordered({ "scene-color-capture-hook", "post.exposure.histogram",
                "post.exposure.adapt", "bloom-hook", "output-transform", "final-capture-hook" }));
            if (taa) {
                IRIDIUM_CHECK(graph.ordered({ "temporal.taa.resolve", "post.exposure.histogram" }));
                IRIDIUM_CHECK(graph.reads("temporal.taa.resolve", "exposure.previous",
                    Access::StorageRead));
            }
            // A 1920x1080 view meters 15x9 tiles of 128 bins.
            const auto* rows = graph.resource("exposure.histogram-rows");
            IRIDIUM_CHECK(rows != nullptr && rows->desc.buffer.size == 15u * 9u * 128u * 4u &&
                rows->desc.lifetime == RenderGraph::ResourceLifetime::Transient);
            const auto* previous = graph.resource("exposure.previous");
            IRIDIUM_CHECK(previous != nullptr &&
                previous->desc.type == RenderGraph::ResourceType::Buffer &&
                previous->desc.buffer.size == 16u &&
                previous->historyRole == RenderGraph::HistoryRole::Previous);
            IRIDIUM_CHECK(compiled.historyPairs().size() == (taa ? 2u : 1u));
            const uint32_t exposurePair = previous->historyPair;
            IRIDIUM_CHECK(compiled.historyPairs()[exposurePair].name == "exposure" &&
                compiled.historyPairs()[exposurePair].reset == RenderGraph::HistoryReset::SurviveCut);

            // The adapted state survives a view cut; TAA history does not.
            RenderGraph::HistoryValidityTracker tracker;
            tracker.resetForGraph(compiled);
            const uint32_t taaPair = taa
                ? graph.resource("taa.history.previous")->historyPair : RenderGraph::InvalidIndex;
            struct Validity { bool exposure; bool taa; };
            // One rendered turn of view `identity`: validity at its start,
            // then every writer runs.
            const auto turn = [&](uint64_t identity, uint64_t resetRevision) {
                tracker.beginFrame({ identity, resetRevision, 0 });
                const Validity validity{ tracker.pairValid(exposurePair),
                    taa && tracker.pairValid(taaPair) };
                for (uint32_t pair = 0; pair < tracker.pairCount(); ++pair)
                    tracker.markWritten(pair);
                tracker.endFrame();
                return validity;
            };
            Validity validity = turn(1, 0);
            IRIDIUM_CHECK(!validity.exposure && !validity.taa);   // first turn
            validity = turn(1, 0);
            IRIDIUM_CHECK(validity.exposure && validity.taa == taa);
            validity = turn(1, 1);   // a cut
            IRIDIUM_CHECK(validity.exposure && !validity.taa);
            validity = turn(2, 1);   // another view identity
            IRIDIUM_CHECK(!validity.exposure && !validity.taa);
        }
        return true;
    }

    // M9.4: bloom replaces the inactive bloom-hook only when enabled. Off, the
    // graph is exactly the M7R/M9 topology (hook present, no chain); on,
    // post.bloom reads the resolved colour after TAA and exposure, writes the
    // transient mipped chain as a whole-resource write (alias-eligible), and
    // the output transform samples it.
    bool testBloomDeclaration() {
        for (const bool taa : { false, true }) {
            for (const bool aliasing : { false, true }) {
                VulkanProductionGraphFeatures offFeatures{};
                offFeatures.temporalAntiAliasing = taa;
                offFeatures.autoExposure = true;
                offFeatures.transientAliasing = aliasing;
                const RenderGraph::CompiledGraph off = layeredGraph({}, offFeatures);
                const GraphQuery offGraph(off);
                IRIDIUM_CHECK(offGraph.hasPass("bloom-hook"));
                IRIDIUM_CHECK(!offGraph.hasPass("post.bloom"));
                IRIDIUM_CHECK(offGraph.resource("bloom.chain") == nullptr);

                VulkanProductionGraphFeatures onFeatures = offFeatures;
                onFeatures.bloomLevels = 6;
                const RenderGraph::CompiledGraph on = layeredGraph({}, onFeatures);
                const GraphQuery graph(on);
                IRIDIUM_CHECK(on.topologyHash() != off.topologyHash());
                IRIDIUM_CHECK(!graph.hasPass("bloom-hook"));
                IRIDIUM_CHECK(graph.pass("post.bloom")->queue == RenderGraph::QueueClass::Compute);
                const std::string_view resolved = taa ? "taa.history.current" : "scene.color";
                IRIDIUM_CHECK(graph.reads("post.bloom", resolved, Access::SampledRead));
                IRIDIUM_CHECK(graph.writes("post.bloom", "bloom.chain",
                    Access::StorageReadWrite, LoadOp::DontCare));
                IRIDIUM_CHECK(graph.writers("bloom.chain").size() == 1u);
                IRIDIUM_CHECK(graph.reads("output-transform", "bloom.chain", Access::SampledRead));
                IRIDIUM_CHECK((graph.users("bloom.chain") ==
                    std::vector<std::string_view>{ "post.bloom", "output-transform" }));
                IRIDIUM_CHECK(graph.ordered({ "scene-color-capture-hook", "post.exposure.adapt",
                    "post.bloom", "output-transform", "final-capture-hook" }));
                if (taa)
                    IRIDIUM_CHECK(graph.ordered({ "temporal.taa.resolve", "post.bloom" }));
                // Half the 1920x1080 scene, six levels down to 30x16, transient
                // and alias-eligible (its first use writes every texel).
                const auto* chain = graph.resource("bloom.chain");
                IRIDIUM_CHECK(chain != nullptr);
                IRIDIUM_CHECK(chain->desc.lifetime == RenderGraph::ResourceLifetime::Transient);
                IRIDIUM_CHECK(chain->desc.image.format == RenderGraph::Format::Rgba16Float);
                IRIDIUM_CHECK(chain->desc.image.extent.width == 960u &&
                    chain->desc.image.extent.height == 540u);
                IRIDIUM_CHECK(chain->desc.image.mipLevels == 6u);
                IRIDIUM_CHECK(chain->aliasEligibility == RenderGraph::AliasEligibility::Eligible);
                IRIDIUM_CHECK(on.historyPairs().size() == off.historyPairs().size());
                if (aliasing) {
                    const auto& slots = on.physicalSlots();
                    IRIDIUM_CHECK(chain->physicalSlot < slots.size() &&
                        slots[chain->physicalSlot].aliased);
                }
            }
        }
        // The level count follows the extent: a 40x20 scene has a 20x10 chain
        // with 5 levels (20, 10, 5, 2, 1).
        IRIDIUM_CHECK(bloomChainLevels(40, 20, 6) == 5u);
        IRIDIUM_CHECK(bloomChainLevels(3840, 2160, 6) == 6u);
        IRIDIUM_CHECK(bloomChainLevels(3840, 2160, 0) == 1u);
        IRIDIUM_CHECK(bloomChainLevels(3840, 2160, 12) == BloomMaximumLevels);
        IRIDIUM_CHECK(bloomChainSize(3839) == 1920u && bloomChainSize(1) == 1u);
        return true;
    }

    // M9c C7: motion blur is declared only when enabled, after exposure metering
    // (which keeps reading the resolved colour, D-C8c), and bloom and the output read
    // its colour.
    bool testMotionBlurDeclaration() {
        for (const bool taa : { false, true }) {
            VulkanProductionGraphFeatures offFeatures{};
            offFeatures.temporalAntiAliasing = taa;
            offFeatures.autoExposure = true;
            offFeatures.bloomLevels = 6;
            const RenderGraph::CompiledGraph off = layeredGraph({}, offFeatures);
            const GraphQuery offGraph(off);
            IRIDIUM_CHECK(!offGraph.hasPass("post.motion-blur"));
            IRIDIUM_CHECK(offGraph.resource("motion-blur.color") == nullptr);

            VulkanProductionGraphFeatures onFeatures = offFeatures;
            onFeatures.motionBlur = true;
            onFeatures.motionBlurTileSize = 32;
            const RenderGraph::CompiledGraph on = layeredGraph({}, onFeatures);
            const GraphQuery graph(on);
            IRIDIUM_CHECK(on.topologyHash() != off.topologyHash());
            IRIDIUM_CHECK(graph.pass("post.motion-blur")->queue == RenderGraph::QueueClass::Compute);
            const std::string_view resolved = taa ? "taa.history.current" : "scene.color";
            IRIDIUM_CHECK(graph.reads("post.motion-blur", resolved, Access::SampledRead));
            IRIDIUM_CHECK(graph.reads("post.motion-blur", "depth.opaque", Access::SampledRead));
            IRIDIUM_CHECK(graph.reads("post.motion-blur", "gbuffer.velocity", Access::SampledRead));
            IRIDIUM_CHECK(graph.reads("post.exposure.histogram", resolved, Access::SampledRead));
            IRIDIUM_CHECK(graph.reads("post.bloom", "motion-blur.color", Access::SampledRead));
            IRIDIUM_CHECK(graph.reads("output-transform", "motion-blur.color", Access::SampledRead));
            IRIDIUM_CHECK(!graph.reads("post.bloom", resolved, Access::SampledRead));
            IRIDIUM_CHECK(graph.ordered({ "post.exposure.adapt", "post.motion-blur", "post.bloom",
                "output-transform" }));
            // 1920 x 1080 in 32-pixel tiles: 60 x 34.
            const auto* tiles = graph.resource("motion-blur.tile-max");
            IRIDIUM_CHECK(tiles != nullptr && tiles->desc.image.extent.width == 60u &&
                tiles->desc.image.extent.height == 34u &&
                tiles->desc.image.format == RenderGraph::Format::Rgba16Float);
            // C7c: each pixel's packed half-vector and distance, written by the pass.
            const auto* packed = graph.resource("motion-blur.packed");
            IRIDIUM_CHECK(packed != nullptr && packed->desc.image.extent.width == 1920u &&
                packed->desc.image.format == RenderGraph::Format::Rgba16Float &&
                packed->desc.lifetime == RenderGraph::ResourceLifetime::Transient);
            IRIDIUM_CHECK(graph.writes("post.motion-blur", "motion-blur.packed",
                Access::StorageReadWrite));
            const auto* color = graph.resource("motion-blur.color");
            IRIDIUM_CHECK(color != nullptr && color->desc.image.extent.width == 1920u &&
                color->desc.lifetime == RenderGraph::ResourceLifetime::Transient);
            IRIDIUM_CHECK(on.historyPairs().size() == off.historyPairs().size());

            // M9c C7b (D-C7a): before TAA, the blur reads scene.color and the TAA
            // resolve reads its output; bloom and the output read the resolved colour.
            // Without TAA the order has no effect.
            VulkanProductionGraphFeatures beforeFeatures = onFeatures;
            beforeFeatures.motionBlurBeforeTemporalAa = true;
            const RenderGraph::CompiledGraph before = layeredGraph({}, beforeFeatures);
            const GraphQuery early(before);
            if (!taa) {
                IRIDIUM_CHECK(before.topologyHash() == on.topologyHash());
                continue;
            }
            IRIDIUM_CHECK(early.resource("motion-blur.color") == nullptr);
            IRIDIUM_CHECK(early.reads("post.motion-blur", "scene.color", Access::SampledRead));
            IRIDIUM_CHECK(early.reads("temporal.taa.resolve", "motion-blur.pre-taa-color",
                Access::SampledRead));
            IRIDIUM_CHECK(!early.reads("temporal.taa.resolve", "scene.color", Access::SampledRead));
            IRIDIUM_CHECK(early.reads("post.bloom", "taa.history.current", Access::SampledRead));
            IRIDIUM_CHECK(early.reads("output-transform", "taa.history.current",
                Access::SampledRead));
            IRIDIUM_CHECK(early.ordered({ "post.motion-blur", "temporal.taa.resolve",
                "post.exposure.adapt", "post.bloom", "output-transform" }));
        }
        return true;
    }

    // M9c C8: depth of field. Absent when off; on the resolved colour after metering
    // (D-C8c), before motion blur; setup then gather; motion blur, bloom and the output
    // read its colour.
    // M9c C9b: the lens flare reads the post colour (bloom's input) into its own mipped
    // quarter-resolution chain, writes its colour and the output transform reads it;
    // independent of bloom; off, nothing changes.
    bool testLensFlareDeclaration() {
        VulkanProductionGraphFeatures offFeatures{};
        offFeatures.temporalAntiAliasing = true;
        offFeatures.autoExposure = true;
        offFeatures.bloomLevels = 6;
        const RenderGraph::CompiledGraph off = layeredGraph({}, offFeatures);
        const GraphQuery offGraph(off);
        IRIDIUM_CHECK(!offGraph.hasPass("post.lens-flare"));
        IRIDIUM_CHECK(!offGraph.hasPass("post.lens-flare.chain"));
        IRIDIUM_CHECK(offGraph.resource("lens-flare.color") == nullptr);

        VulkanProductionGraphFeatures onFeatures = offFeatures;
        onFeatures.lensFlare = true;
        const RenderGraph::CompiledGraph on = layeredGraph({}, onFeatures);
        const GraphQuery graph(on);
        IRIDIUM_CHECK(on.topologyHash() != off.topologyHash());
        IRIDIUM_CHECK(graph.pass("post.lens-flare")->queue == RenderGraph::QueueClass::Compute);
        IRIDIUM_CHECK(graph.pass("post.lens-flare.chain")->queue ==
            RenderGraph::QueueClass::Compute);
        IRIDIUM_CHECK(graph.reads("post.lens-flare.chain", "taa.history.current",
            Access::SampledRead));
        IRIDIUM_CHECK(graph.reads("post.lens-flare.chain", "exposure.current",
            Access::StorageRead));
        IRIDIUM_CHECK(graph.writes("post.lens-flare.chain", "lens-flare.chain",
            Access::StorageReadWrite));
        IRIDIUM_CHECK(graph.reads("post.lens-flare", "lens-flare.chain", Access::SampledRead));
        IRIDIUM_CHECK(graph.writes("post.lens-flare", "lens-flare.color", Access::StorageWrite));
        IRIDIUM_CHECK(graph.reads("output-transform", "lens-flare.color", Access::SampledRead));
        IRIDIUM_CHECK(graph.ordered({ "post.exposure.adapt", "post.lens-flare.chain",
            "post.lens-flare", "output-transform" }));
        // 1920 x 1080: the chain's level 1, 480 x 270.
        const auto* flare = graph.resource("lens-flare.color");
        IRIDIUM_CHECK(flare != nullptr && flare->desc.image.extent.width == 480u &&
            flare->desc.image.extent.height == 270u &&
            flare->desc.image.format == RenderGraph::Format::Rgba16Float &&
            flare->desc.lifetime == RenderGraph::ResourceLifetime::Transient);
        const auto* chain = graph.resource("lens-flare.chain");
        IRIDIUM_CHECK(chain != nullptr && chain->desc.image.mipLevels == 6u &&
            chain->desc.image.extent.width == 480u);
        IRIDIUM_CHECK(on.historyPairs().size() == off.historyPairs().size());
        // Independent of bloom.
        VulkanProductionGraphFeatures noBloom = onFeatures;
        noBloom.bloomLevels = 0;
        const RenderGraph::CompiledGraph withoutBloom = layeredGraph({}, noBloom);
        IRIDIUM_CHECK(GraphQuery(withoutBloom).hasPass("post.lens-flare"));
        IRIDIUM_CHECK(!GraphQuery(withoutBloom).hasPass("post.bloom"));
        return true;
    }

    bool testDepthOfFieldDeclaration() {
        for (const bool taa : { false, true }) {
            VulkanProductionGraphFeatures offFeatures{};
            offFeatures.temporalAntiAliasing = taa;
            offFeatures.autoExposure = true;
            offFeatures.bloomLevels = 6;
            const RenderGraph::CompiledGraph off = layeredGraph({}, offFeatures);
            const GraphQuery offGraph(off);
            IRIDIUM_CHECK(!offGraph.hasPass("post.depth-of-field.setup"));
            IRIDIUM_CHECK(!offGraph.hasPass("post.depth-of-field.gather"));
            IRIDIUM_CHECK(offGraph.resource("depth-of-field.color") == nullptr);

            VulkanProductionGraphFeatures onFeatures = offFeatures;
            onFeatures.depthOfField = true;
            onFeatures.depthOfFieldTileSize = 32;
            const RenderGraph::CompiledGraph on = layeredGraph({}, onFeatures);
            const GraphQuery graph(on);
            IRIDIUM_CHECK(on.topologyHash() != off.topologyHash());
            const std::string_view resolved = taa ? "taa.history.current" : "scene.color";
            IRIDIUM_CHECK(graph.pass("post.depth-of-field.setup")->queue ==
                RenderGraph::QueueClass::Compute);
            IRIDIUM_CHECK(graph.reads("post.depth-of-field.setup", resolved, Access::SampledRead));
            IRIDIUM_CHECK(graph.reads("post.depth-of-field.setup", "depth.opaque",
                Access::SampledRead));
            for (const char* written : { "depth-of-field.coc", "depth-of-field.half-color",
                    "depth-of-field.quarter-color", "depth-of-field.neighbor-max" })
                IRIDIUM_CHECK_MSG(graph.writes("post.depth-of-field.setup", written,
                    Access::StorageWrite), written);
            for (const char* read : { "depth-of-field.coc", "depth-of-field.half-color",
                    "depth-of-field.quarter-color", "depth-of-field.neighbor-max" })
                IRIDIUM_CHECK_MSG(graph.reads("post.depth-of-field.gather", read,
                    Access::SampledRead), read);
            IRIDIUM_CHECK(graph.reads("post.depth-of-field.gather", resolved, Access::SampledRead));
            IRIDIUM_CHECK(graph.writes("post.depth-of-field.gather", "depth-of-field.color",
                Access::StorageWrite));
            IRIDIUM_CHECK(graph.reads("post.exposure.histogram", resolved, Access::SampledRead));
            IRIDIUM_CHECK(graph.reads("post.bloom", "depth-of-field.color", Access::SampledRead));
            IRIDIUM_CHECK(graph.reads("output-transform", "depth-of-field.color",
                Access::SampledRead));
            IRIDIUM_CHECK(graph.ordered({ "post.exposure.adapt", "post.depth-of-field.setup",
                "post.depth-of-field.gather", "post.bloom", "output-transform" }));
            // 1920 x 1080: 32-pixel tiles 60 x 34, half 960 x 540, quarter 480 x 270.
            const auto* tiles = graph.resource("depth-of-field.tile-max");
            IRIDIUM_CHECK(tiles != nullptr && tiles->desc.image.extent.width == 60u &&
                tiles->desc.image.extent.height == 34u &&
                tiles->desc.image.format == RenderGraph::Format::Rg16Float);
            const auto* quarter = graph.resource("depth-of-field.quarter-color");
            IRIDIUM_CHECK(quarter != nullptr && quarter->desc.image.extent.width == 480u &&
                quarter->desc.image.extent.height == 270u);
            const auto* coc = graph.resource("depth-of-field.coc");
            IRIDIUM_CHECK(coc != nullptr && coc->desc.image.format == RenderGraph::Format::R16Float &&
                coc->desc.lifetime == RenderGraph::ResourceLifetime::Transient);
            IRIDIUM_CHECK(on.historyPairs().size() == off.historyPairs().size());
            IRIDIUM_CHECK(!graph.hasPass("post.depth-of-field.gather-half"));
            IRIDIUM_CHECK(graph.resource("depth-of-field.half-defocused") == nullptr);

            // C8c (Optimized): the half-resolution gather runs between the setup and the
            // gather, reads the setup's images (not the full-resolution colour) and writes
            // a half-extent result that the gather samples.
            VulkanProductionGraphFeatures optimizedFeatures = onFeatures;
            optimizedFeatures.depthOfFieldHalfResolution = true;
            const RenderGraph::CompiledGraph optimizedGraph = layeredGraph({}, optimizedFeatures);
            const GraphQuery optimized(optimizedGraph);
            IRIDIUM_CHECK(optimizedGraph.topologyHash() != on.topologyHash());
            for (const char* read : { "depth-of-field.coc", "depth-of-field.half-color",
                    "depth-of-field.quarter-color", "depth-of-field.neighbor-max" })
                IRIDIUM_CHECK_MSG(optimized.reads("post.depth-of-field.gather-half", read,
                    Access::SampledRead), read);
            IRIDIUM_CHECK(!optimized.reads("post.depth-of-field.gather-half", resolved,
                Access::SampledRead));
            IRIDIUM_CHECK(optimized.writes("post.depth-of-field.gather-half",
                "depth-of-field.half-defocused", Access::StorageWrite));
            IRIDIUM_CHECK(optimized.reads("post.depth-of-field.gather",
                "depth-of-field.half-defocused", Access::SampledRead));
            IRIDIUM_CHECK(optimized.ordered({ "post.depth-of-field.setup",
                "post.depth-of-field.gather-half", "post.depth-of-field.gather" }));
            const auto* halfDefocused = optimized.resource("depth-of-field.half-defocused");
            IRIDIUM_CHECK(halfDefocused != nullptr &&
                halfDefocused->desc.image.extent.width == 960u &&
                halfDefocused->desc.image.extent.height == 540u &&
                halfDefocused->desc.image.format == RenderGraph::Format::Rgba16Float &&
                halfDefocused->desc.lifetime == RenderGraph::ResourceLifetime::Transient);

            // With motion blur too: blur reads the defocused colour.
            VulkanProductionGraphFeatures bothFeatures = onFeatures;
            bothFeatures.motionBlur = true;
            const RenderGraph::CompiledGraph both = layeredGraph({}, bothFeatures);
            const GraphQuery chain(both);
            IRIDIUM_CHECK(chain.reads("post.motion-blur", "depth-of-field.color",
                Access::SampledRead));
            IRIDIUM_CHECK(chain.reads("post.bloom", "motion-blur.color", Access::SampledRead));
            IRIDIUM_CHECK(chain.ordered({ "post.depth-of-field.gather", "post.motion-blur",
                "post.bloom" }));

            // C8b (D-C8a): before TAA it reads scene.color and the resolve reads its
            // colour (ahead of a pre-TAA motion blur); without TAA the order has no effect.
            VulkanProductionGraphFeatures beforeFeatures = onFeatures;
            beforeFeatures.depthOfFieldBeforeTemporalAa = true;
            const RenderGraph::CompiledGraph before = layeredGraph({}, beforeFeatures);
            const GraphQuery early(before);
            if (!taa) {
                IRIDIUM_CHECK(before.topologyHash() == on.topologyHash());
                continue;
            }
            IRIDIUM_CHECK(early.resource("depth-of-field.color") == nullptr);
            IRIDIUM_CHECK(early.reads("post.depth-of-field.setup", "scene.color", Access::SampledRead));
            IRIDIUM_CHECK(early.reads("temporal.taa.resolve", "depth-of-field.pre-taa-color",
                Access::SampledRead));
            IRIDIUM_CHECK(early.reads("output-transform", "taa.history.current", Access::SampledRead));
            IRIDIUM_CHECK(early.ordered({ "post.depth-of-field.gather", "temporal.taa.resolve",
                "post.exposure.adapt", "post.bloom" }));
            beforeFeatures.motionBlur = true;
            beforeFeatures.motionBlurBeforeTemporalAa = true;
            const RenderGraph::CompiledGraph bothEarly = layeredGraph({}, beforeFeatures);
            const GraphQuery early2(bothEarly);
            IRIDIUM_CHECK(early2.reads("post.motion-blur", "depth-of-field.pre-taa-color",
                Access::SampledRead));
            IRIDIUM_CHECK(early2.reads("temporal.taa.resolve", "motion-blur.pre-taa-color",
                Access::SampledRead));
        }
        return true;
    }

} // namespace

    // M8.3/M8.4: --geometry-path virtualized. Cluster selection precedes the
    // visibility raster, which reads its mesh-draw arguments; the late pass
    // (two-pass occlusion) reads the first pass's depth, then loads the same
    // payload and depth before "gbuffer" resolves. Without the feature, or
    // without the visibility path, nothing is declared.
    bool testVirtualizedGeometryDeclaration() {
        const RenderGraph::CompiledGraph compiled = layeredGraph({},
            VulkanProductionGraphFeatures{ .visibility = true, .virtualizedGeometry = true });
        const GraphQuery graph(compiled);
        IRIDIUM_CHECK(graph.ordered({ "vgeo.select", "visibility.raster", "vgeo.reselect",
            "vgeo.raster.late", "gbuffer", "lighting" }));
        IRIDIUM_CHECK(graph.reads("visibility.raster", "vgeo.draw-arguments",
            Access::IndirectRead));
        IRIDIUM_CHECK(graph.reads("vgeo.reselect", "depth.opaque", Access::SampledRead));
        IRIDIUM_CHECK(graph.reads("vgeo.raster.late", "vgeo.draw-arguments",
            Access::IndirectRead));
        IRIDIUM_CHECK(graph.writes("vgeo.raster.late", "visibility.payload",
            Access::ColorAttachment, LoadOp::Load));
        IRIDIUM_CHECK(graph.writes("vgeo.raster.late", "depth.opaque",
            Access::DepthAttachmentWrite, LoadOp::Load));
        IRIDIUM_CHECK(graph.reads("gbuffer", "visibility.payload", Access::SampledRead));

        for (const VulkanProductionGraphFeatures& features : {
                VulkanProductionGraphFeatures{ .visibility = true },
                VulkanProductionGraphFeatures{ .virtualizedGeometry = true } }) {
            const RenderGraph::CompiledGraph without = layeredGraph({}, features);
            const GraphQuery query(without);
            IRIDIUM_CHECK(query.resource("vgeo.draw-arguments") == nullptr);
        }
        return true;
    }

    // M7.11b: --opaque-path visibility. The opaque compaction feeds
    // "visibility.raster" (cleared payload and depth); "gbuffer" samples the
    // payload, clears its six attachments as before and keeps the depth.
    bool testVisibilityDeclaration() {
        const RenderGraph::CompiledGraph compiled = layeredGraph({},
            VulkanProductionGraphFeatures{ .visibility = true });
        const GraphQuery graph(compiled);
        IRIDIUM_CHECK(graph.ordered({ "gpu-scene.opaque.compact", "visibility.raster",
            "gbuffer", "lighting" }));
        const RenderGraph::CompiledResource* payload = graph.resource("visibility.payload");
        IRIDIUM_CHECK(payload != nullptr);
        IRIDIUM_CHECK(payload->desc.image.format == RenderGraph::Format::Rgba32Uint);
        IRIDIUM_CHECK(graph.writes("visibility.raster", "visibility.payload",
            Access::ColorAttachment, LoadOp::Clear));
        IRIDIUM_CHECK(graph.writes("visibility.raster", "depth.opaque",
            Access::DepthAttachmentWrite, LoadOp::Clear));
        for (const char* buffer : { "gpu-scene.opaque.indirect-commands",
                "gpu-scene.opaque.indirect-counts" }) {
            IRIDIUM_CHECK_MSG(graph.reads("visibility.raster", buffer,
                Access::IndirectRead), buffer);
            IRIDIUM_CHECK_MSG(graph.reads("gbuffer", buffer, Access::IndirectRead), buffer);
        }
        IRIDIUM_CHECK(graph.reads("gbuffer", "visibility.payload", Access::SampledRead));
        IRIDIUM_CHECK(graph.writes("gbuffer", "depth.opaque",
            Access::DepthAttachmentWrite, LoadOp::Load));
        for (const char* target : { "gbuffer.normal", "gbuffer.albedo", "gbuffer.emissive",
                "gbuffer.f0-roughness", "gbuffer.material-flags", "gbuffer.velocity" })
            IRIDIUM_CHECK_MSG(graph.writes("gbuffer", target, Access::ColorAttachment,
                LoadOp::Clear), target);

        // The default graph declares neither.
        const RenderGraph::CompiledGraph defaultGraph = layeredGraph({});
        const GraphQuery defaults(defaultGraph);
        IRIDIUM_CHECK(!defaults.hasPass("visibility.raster"));
        IRIDIUM_CHECK(defaults.resource("visibility.payload") == nullptr);
        IRIDIUM_CHECK(defaults.writes("gbuffer", "depth.opaque",
            Access::DepthAttachmentWrite, LoadOp::Clear));
        return true;
    }

int main() {
    constexpr Iridium::Test::TestCase tests[] = {
        { "clear values match the render passes", testClearValuesMatchRenderPasses },
        { "Ordinary2 composition wiring", testOrdinary2CompositionWiring },
        { "deep-tier capture and composition wiring", testDeepTierWiring },
        { "WeightedOIT accumulate/resolve wiring", testWeightedOitWiring },
        { "TransferSource only on qualification hooks", testTransferSourceOnlyOnHooks },
        { "single output transform", testSingleOutputTransform },
        { "one clustered-light product", testOneClusteredLightProduct },
        { "null-extension graph differs only by hooks",
            testNullExtensionGraphDiffersOnlyByHooks },
        { "declared work keeps the R3b.6 order and slots",
            testDeclaredWorkKeepsOrderAndSlots },
        { "auto-exposure declaration (M9.5)", testAutoExposureDeclaration },
        { "bloom declaration (M9.4)", testBloomDeclaration },
        { "motion blur declaration (M9c C7)", testMotionBlurDeclaration },
        { "depth of field declaration (M9c C8)", testDepthOfFieldDeclaration },
        { "lens flare declaration (M9c C9b)", testLensFlareDeclaration },
        { "visibility path declaration (M7.11b)", testVisibilityDeclaration },
        { "virtualized geometry declaration (M8.3, M8.4)", testVirtualizedGeometryDeclaration },
    };
    return Iridium::Test::runTests(tests);
}
