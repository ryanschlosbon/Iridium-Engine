// M7R R3c.10/R3c.11: the production Vulkan backend on a device (hidden GLFW
// window, validation with synchronization validation), recording empty frames
// through submitFrame:
//   - without an editor bridge (headless hosts): the UI pass still clears and
//     presents;
//   - with the ImGui editor bridge: viewport, editor-texture and retained-view
//     ids, the final-capture-hook consumer, a scene-extent resize and an
//     output-transport recreate (the bridge's target and presentation events).
//   - M9c C3: output screenshots (IRenderBackend::requestOutputScreenshot) in
//     SDR and, when the device presents them, scRGB and HDR10: complete only
//     at a later frame, equal the qualification final-output capture of the
//     same frame (qualification builds), and the written files decode to it.
// Every run must produce zero validation messages, and submitFrame reports
// its stage boundaries in order.

#include "app/OutputScreenshots.h"
#include "capture/HdrImageWriters.h"
#include "renderer/color/AcesOutputLut.h"
#include "renderer/color/ColorGrade.h"
#include "renderer/rhi/EditorRenderBridge.h"
#include "renderer/rhi/GeometryArena.h"
#include "renderer/rhi/Mesh.h"
#include "renderer/rhi/RenderBackendFactory.h"
#include "renderer/vulkan_imgui/VulkanImGuiEditorBridge.h"

#if IRIDIUM_TEST_QUALIFICATION
#include "qualification/vulkan/VulkanQualificationExtension.h"
#endif

#include <GLFW/glfw3.h>
#include "imgui.h"
#include <stb_image.h>

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <memory>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace Iridium;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::cerr << "  check failed: " #condition " (" << __FILE__ << ':' \
                << __LINE__ << ")\n"; \
            return false; \
        } \
    } while (false)

namespace {

    class HiddenWindow {
    public:
        HiddenWindow() {
            if (glfwInit() != GLFW_TRUE) throw std::runtime_error("glfwInit failed");
            glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
            glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
            window_ = glfwCreateWindow(640, 360, "VulkanBackendFrameTests", nullptr, nullptr);
            if (window_ == nullptr) {
                glfwTerminate();
                throw std::runtime_error("glfwCreateWindow failed");
            }
        }
        ~HiddenWindow() {
            glfwDestroyWindow(window_);
            glfwTerminate();
        }
        HiddenWindow(const HiddenWindow&) = delete;
        HiddenWindow& operator=(const HiddenWindow&) = delete;
        [[nodiscard]] GLFWwindow* get() const noexcept { return window_; }

    private:
        GLFWwindow* window_ = nullptr;
    };

    // VkContext reports validation messages on std::cerr ("[Validation]: ").
    class ValidationCapture {
    public:
        ValidationCapture() : previous_(std::cerr.rdbuf(text_.rdbuf())) {}
        ~ValidationCapture() { std::cerr.rdbuf(previous_); }
        [[nodiscard]] size_t messages() const {
            const std::string text = text_.str();
            size_t count = 0;
            for (size_t at = text.find("[Validation]"); at != std::string::npos;
                    at = text.find("[Validation]", at + 1))
                ++count;
            return count;
        }
        [[nodiscard]] std::string text() const { return text_.str(); }

    private:
        std::ostringstream text_;
        std::streambuf* previous_ = nullptr;
    };

    class StageLog final : public IRenderFrameStageObserver {
    public:
        void onRenderFrameStage(RenderFrameStage stage) override {
            if (count < stages.size()) stages[count] = stage;
            ++count;
        }
        std::array<RenderFrameStage, 8> stages{};
        size_t count = 0;
    };

    RenderBackendConfig deviceConfig() {
        RenderBackendConfig config{};
        config.enableValidation = true;
        config.enableSynchronizationValidation = true;
        return config;
    }

    // The output transform samples the pinned ACES 2 LUT, as in the engine.
    TextureHandle installOutputLut(IRenderBackend& backend) {
        const Color::AcesOutputLut lut = Color::loadAcesOutputLut(
            std::filesystem::path(PROJECT_ROOT_DIR) / "assets" / "color" /
            "aces2_rec709_100nit_srgb_128.irlt");
        const TextureHandle texture = backend.allocateTexture(TextureDesc{
            .width = lut.width(),
            .height = lut.height(),
            .format = TextureFormat::RGBA32_SFloat,
            .usageClass = TextureUsageClass::Sampled2D,
            .sampler = {
                .minFilter = FilterMode::Nearest,
                .magFilter = FilterMode::Nearest,
                .addressU = SamplerAddressMode::ClampToEdge,
                .addressV = SamplerAddressMode::ClampToEdge,
            },
        }, std::as_bytes(std::span(lut.rgba32f)));
        backend.setOutputTransformLut(texture, { .size = lut.size, .logRange = lut.logRange() });
        return texture;
    }

    // An editor texture the UI also draws each frame (null for none).
    TextureHandle gPreviewTexture{};

    // One empty frame through the public frame pipeline. Returns false when
    // the swapchain asked to be recreated.
    bool renderFrame(IRenderBackend& backend, IEditorRenderBridge* bridge,
        GLFWwindow* window, bool retainedViews, uint32_t renderView,
        StageLog* stages = nullptr, RenderFrameOutputSettings output = {},
        bool gridOverlay = false) {
        const LightingFramePacket lights{};
        const ReflectionProbeGpuFramePacket probes{};
        backend.prepareLighting(lights.requiredCapacity);
        backend.prepareGpuScene({});
        backend.prepareReflectionProbes(probes.requiredCapacity, {});
        if (bridge != nullptr) bridge->prepareRetainedViews(retainedViews, renderView);
        if (backend.beginFrame() == FrameStatus::RecreateSwapchain) {
            backend.recreateSwapchain(window);
            return false;
        }
        if (bridge != nullptr) {
            bridge->beginUI();
            ImGui::Begin("Viewport");
            ImGui::Image(reinterpret_cast<ImTextureID>(bridge->sceneTextureId()),
                ImVec2(64.0f, 36.0f));
            ImGui::Text("Iridium");
            if (gPreviewTexture.isValid()) {
                if (void* const preview = bridge->editorTextureId(gPreviewTexture))
                    ImGui::Image(reinterpret_cast<ImTextureID>(preview), ImVec2(64.0f, 32.0f));
            }
            ImGui::End();
        }
        const RenderExtent extent = backend.getRenderExtent();
        const glm::vec3 eye{ 0.0f, 1.0f, 4.0f };
        const glm::mat4 view = glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        glm::mat4 projection = glm::perspective(glm::radians(60.0f),
            static_cast<float>(extent.width) / static_cast<float>(extent.height),
            0.1f, 100.0f);
        projection[1][1] *= -1.0f;
        RenderFrame frame{
            .view = makeViewTransportRecord(view, projection, eye, 0.1f, 100.0f,
                { extent.width, extent.height }),
            // Retained views keep their own History set, as extraction gives
            // the scene view and the asset preview (M9 G2).
            .history = { .identity = 1u + (retainedViews ? renderView : 0u),
                .historySet = retainedViews ? renderView : 0u },
            .output = output,
        };
        if (gridOverlay)   // structure in the output (screenshot tests)
            frame.gridOverlay = { .inverseViewProjection = glm::inverse(projection * view),
                .visible = true };
        frame.submitReflectionProbeCaptures = true;
        frame.lights = &lights;
        frame.reflectionProbes = &probes;
        frame.stageObserver = stages;
        backend.submitFrame(frame);
        if (backend.endFrame() == FrameStatus::RecreateSwapchain) {
            backend.recreateSwapchain(window);
            return false;
        }
        return true;
    }

    bool testHeadlessFramesWithoutEditorBridge() {
        HiddenWindow window;
        ValidationCapture validation;
        {
            std::unique_ptr<IRenderBackend> backend =
                createRenderBackend(RenderBackendCreateInfo{});
            backend->init(window.get(), deviceConfig());
            (void)installOutputLut(*backend);
            uint32_t presented = 0;
            for (uint32_t frame = 0; frame < 8; ++frame)
                if (renderFrame(*backend, nullptr, window.get(), false, 0)) ++presented;
            CHECK(presented >= 6u);

            StageLog stages;
            (void)renderFrame(*backend, nullptr, window.get(), false, 0, &stages);
            constexpr std::array<RenderFrameStage, 7> expected{
                RenderFrameStage::DirectionalShadows, RenderFrameStage::SpotShadows,
                RenderFrameStage::PointShadows,
                RenderFrameStage::ReflectionProbeCaptures, RenderFrameStage::Lighting,
                RenderFrameStage::SceneLinearComplete, RenderFrameStage::OutputComplete };
            CHECK(stages.count == expected.size());
            for (size_t index = 0; index < expected.size(); ++index)
                CHECK(stages.stages[index] == expected[index]);

            // A frame outside beginFrame/endFrame, or without its packets, is
            // rejected.
            bool rejected = false;
            try { backend->submitFrame(RenderFrame{}); }
            catch (const std::logic_error&) { rejected = true; }
            CHECK(rejected);
            backend->cleanup();
        }
        if (validation.messages() != 0u) std::cout << validation.text();
        CHECK(validation.messages() == 0u);
        return true;
    }

    // M9c C3: a generated-shape output LUT (the 192^3 RGBA16F 2D tile atlas) binds
    // and renders; a table that is not its shape's atlas is refused. A Texture3D
    // (RHI capability kept for later volume work) allocates, uploads and frees.
    bool testOutputLutAtlasAndTexture3D() {
        HiddenWindow window;
        ValidationCapture validation;
        {
            std::unique_ptr<IRenderBackend> backend =
                createRenderBackend(RenderBackendCreateInfo{});
            backend->init(window.get(), deviceConfig());
            const TextureHandle pinned = installOutputLut(*backend);

            constexpr uint32_t size = 192;
            const uint32_t width = Color::AcesOutputLut::atlasColumns(size) * size;
            const uint32_t height = size * size * size / width;
            CHECK(width == 12288 && height == 576);
            const TextureDesc atlasDesc{ .width = width, .height = height,
                .format = TextureFormat::RGBA16_SFloat,
                .usageClass = TextureUsageClass::Sampled2D,
                .sampler = { .minFilter = FilterMode::Nearest,
                    .magFilter = FilterMode::Nearest } };
            const std::vector<std::byte> atlasBytes(
                static_cast<size_t>(textureDataSize(atlasDesc)), std::byte{ 0x3c });
            const TextureHandle atlas = backend->allocateTexture(atlasDesc, atlasBytes);
            backend->setOutputTransformLut(atlas, { .size = size, .logRange = 21.58f });
            backend->freeTexture(pinned);
            for (uint32_t frame = 0; frame < 3; ++frame)
                (void)renderFrame(*backend, nullptr, window.get(), false, 0);
            bool rejected = false;
            try { backend->setOutputTransformLut(atlas, { .size = 128, .logRange = 26.0f }); }
            catch (const std::invalid_argument&) { rejected = true; }
            CHECK(rejected);

            const TextureDesc volumeDesc{ .width = 4, .height = 4,
                .format = TextureFormat::RGBA16_SFloat,
                .usageClass = TextureUsageClass::Sampled2D,
                .topology = TextureTopology::Texture3D, .depth = 4 };
            CHECK(validTextureTopology(volumeDesc) && textureDataSize(volumeDesc) == 512u);
            const std::vector<std::byte> volumeBytes(512, std::byte{ 0x11 });
            const TextureHandle volume = backend->allocateTexture(volumeDesc, volumeBytes);
            CHECK(volume.isValid());
            (void)renderFrame(*backend, nullptr, window.get(), false, 0);

            // M9c C5b: volume grade parameters bind, render and unbind; a texture of the
            // wrong shape is refused.
            const Color::GradeShaderParameters gradeParameters =
                Color::ColorGradeFunction(Color::ColorGrade{ .contrast = 1.2f }).shaderParameters();
            const TextureHandle grade = backend->allocateTexture(TextureDesc{
                .width = Color::GradeShaderParameters::TexelCount, .height = 1,
                .format = TextureFormat::RGBA32_SFloat,
                .usageClass = TextureUsageClass::Sampled2D,
                .sampler = { .minFilter = FilterMode::Nearest, .magFilter = FilterMode::Nearest } },
                std::as_bytes(std::span(gradeParameters.texels)));
            // M9c C5c: with a 2-node look LUT atlas (4 x 2).
            const std::array<float, 4 * 2 * 4> lutTexels{};
            const TextureHandle look = backend->allocateTexture(TextureDesc{
                .width = 4, .height = 2, .format = TextureFormat::RGBA32_SFloat,
                .usageClass = TextureUsageClass::Sampled2D,
                .sampler = { .minFilter = FilterMode::Nearest, .magFilter = FilterMode::Nearest } },
                std::as_bytes(std::span(lutTexels)));
            backend->setOutputVolumeGrade(grade, look);
            for (uint32_t frame = 0; frame < 3; ++frame)
                (void)renderFrame(*backend, nullptr, window.get(), false, 0);
            rejected = false;
            try { backend->setOutputVolumeGrade(volume, {}); }
            catch (const std::invalid_argument&) { rejected = true; }
            CHECK(rejected);
            rejected = false;
            try { backend->setOutputVolumeGrade(grade, grade); }   // not size^2 x size
            catch (const std::invalid_argument&) { rejected = true; }
            CHECK(rejected);
            backend->setOutputVolumeGrade({}, {});
            backend->freeTexture(look);
            backend->freeTexture(grade);
            (void)renderFrame(*backend, nullptr, window.get(), false, 0);

            backend->freeTexture(volume);
            (void)renderFrame(*backend, nullptr, window.get(), false, 0);
            backend->freeTexture(atlas);
            backend->cleanup();
        }
        if (validation.messages() != 0u) std::cout << validation.text();
        CHECK(validation.messages() == 0u);
        return true;
    }

    bool testEditorBridgeFrames() {
        HiddenWindow window;
        ValidationCapture validation;
        {
            const std::unique_ptr<IEditorRenderBridge> bridge =
                createVulkanImGuiEditorBridge(window.get());
            IRenderBackendExtension* const extensions[]{ &bridge->backendExtension() };
            std::unique_ptr<IRenderBackend> backend = createRenderBackend(
                RenderBackendCreateInfo{ .extensions = extensions });
            backend->init(window.get(), deviceConfig());
            (void)installOutputLut(*backend);
            // The bridge created the ImGui context; keep imgui.ini out of the tree.
            ImGui::GetIO().IniFilename = nullptr;

            for (uint32_t frame = 0; frame < 4; ++frame)
                (void)renderFrame(*backend, bridge.get(), window.get(), false, 0);
            CHECK(bridge->sceneTextureId() != nullptr);
            CHECK(bridge->glassDepthTextureId() != nullptr);
            CHECK(bridge->retainedViewTextureId(0) == nullptr);

            // A backend texture as an editor preview, released with the texture.
            const std::array<std::byte, 16> pixels{};
            const TextureHandle texture = backend->allocateTexture(
                TextureDesc{ .width = 2, .height = 2 }, pixels);
            CHECK(bridge->editorTextureId(texture) != nullptr);
            CHECK(bridge->editorTextureId(texture) == bridge->editorTextureId(texture));

            // Dual retained views alternate through the final-capture hook.
            for (uint32_t frame = 0; frame < 4; ++frame)
                (void)renderFrame(*backend, bridge.get(), window.get(), true, frame % 2u);
            CHECK(bridge->retainedViewTextureId(0) != nullptr);
            CHECK(bridge->retainedViewTextureId(1) != nullptr);
            CHECK(bridge->retainedViewTextureId(0) != bridge->retainedViewTextureId(1));

            backend->freeTexture(texture);
            CHECK(bridge->editorTextureId(texture) == nullptr);

            // Scene targets rebuilt (onFrameTargetsReleased/Created) and the
            // swapchain recreated (onPresentationChanged).
            std::string diagnostic;
            CHECK(backend->resizeSceneRenderExtent({ 320, 180 }, diagnostic));
            void* const resizedScene = bridge->sceneTextureId();
            CHECK(resizedScene != nullptr);
            backend->setOutputTransport(window.get(), Color::OutputTransport::SdrSrgb);
            for (uint32_t frame = 0; frame < 4; ++frame)
                (void)renderFrame(*backend, bridge.get(), window.get(), frame >= 2u, 0);
            CHECK(bridge->sceneTextureId() != nullptr);
            // M9.2c: a live anti-aliasing switch rebuilds the graph and the
            // editor targets, both ways; the same mode is a no-op.
            CHECK(backend->setAntiAliasing(AntiAliasingMode::Taa, diagnostic));
            CHECK(diagnostic.empty());
            CHECK(bridge->sceneTextureId() != nullptr);
            for (uint32_t frame = 0; frame < 4; ++frame)
                (void)renderFrame(*backend, bridge.get(), window.get(), frame >= 2u, 0);
            // M9.6: alternating retained views with TAA: each view's TAA
            // history lives in its own set (set 1 is created on first use).
            for (uint32_t frame = 0; frame < 6; ++frame)
                (void)renderFrame(*backend, bridge.get(), window.get(), true, frame % 2u);
            CHECK(bridge->retainedViewTextureId(0) != bridge->retainedViewTextureId(1));
            // M9.6: a scene resize with TAA on rebuilds every history.
            CHECK(backend->resizeSceneRenderExtent({ 256, 144 }, diagnostic));
            for (uint32_t frame = 0; frame < 2; ++frame)
                (void)renderFrame(*backend, bridge.get(), window.get(), true, frame % 2u);
            CHECK(backend->setAntiAliasing(AntiAliasingMode::Taa, diagnostic));
            CHECK(backend->setAntiAliasing(AntiAliasingMode::None, diagnostic));
            for (uint32_t frame = 0; frame < 2; ++frame)
                (void)renderFrame(*backend, bridge.get(), window.get(), false, 0);
            CHECK(bridge->sceneTextureId() != nullptr);
            // M9.4: bloom on rebuilds the graph (post.bloom and its chain),
            // with and without TAA; an intensity or threshold change applies
            // without a rebuild; off restores the hook topology.
            BloomSettings bloom{};
            bloom.enabled = true;
            CHECK(backend->setBloom(bloom, diagnostic));
            CHECK(diagnostic.empty());
            CHECK(bridge->sceneTextureId() != nullptr);
            for (uint32_t frame = 0; frame < 3; ++frame)
                (void)renderFrame(*backend, bridge.get(), window.get(), frame >= 1u, 0);
            bloom.intensity = 0.2f;
            bloom.threshold = 1.0f;
            bloom.knee = 0.5f;
            bloom.radius = 0.5f;
            bloom.tint = { 1.0f, 0.9f, 0.8f };
            CHECK(backend->setBloom(bloom, diagnostic));
            CHECK(backend->setAntiAliasing(AntiAliasingMode::Taa, diagnostic));
            for (uint32_t frame = 0; frame < 3; ++frame)
                (void)renderFrame(*backend, bridge.get(), window.get(), false, 0);
            // Live auto-exposure: Manual -> Auto declares the exposure passes
            // (the bloom threshold then reads the adapted state), a settings
            // change applies without a rebuild, and Auto -> Manual removes them.
            AutoExposureSettings autoExposure{};
            CHECK(backend->setExposure(ExposureMode::Auto, autoExposure, diagnostic));
            CHECK(diagnostic.empty());
            for (uint32_t frame = 0; frame < 3; ++frame)
                (void)renderFrame(*backend, bridge.get(), window.get(), false, 0);
            autoExposure.adaptation = ExposureAdaptation::Linear;
            autoExposure.speedUpEvPerSecond = 0.5f;
            CHECK(backend->setExposure(ExposureMode::Auto, autoExposure, diagnostic));
            (void)renderFrame(*backend, bridge.get(), window.get(), false, 0);
            CHECK(backend->setExposure(ExposureMode::Manual, autoExposure, diagnostic));
            (void)renderFrame(*backend, bridge.get(), window.get(), false, 0);
            CHECK(backend->setAntiAliasing(AntiAliasingMode::None, diagnostic));
            bloom.enabled = false;
            CHECK(backend->setBloom(bloom, diagnostic));
            (void)renderFrame(*backend, bridge.get(), window.get(), false, 0);
            CHECK(bridge->sceneTextureId() != nullptr);
            // Live output settings reach the bridge's display colour.
            (void)renderFrame(*backend, bridge.get(), window.get(), false, 0, nullptr,
                { .manualExposureEv = 0.5f, .paperWhiteNits = 240.0f, .peakNits = 1000.0f });
            backend->cleanup();
            CHECK(bridge->sceneTextureId() == nullptr);
        }
        if (validation.messages() != 0u) std::cout << validation.text();
        CHECK(validation.messages() == 0u);
        return true;
    }

    // M7.9.3: a texture published level range by level range, coarse to fine,
    // with an editor preview that follows the resident levels and a texture
    // freed while its finer levels are still in flight.
    bool testProgressiveTextureLevels() {
        HiddenWindow window;
        ValidationCapture validation;
        {
            const std::unique_ptr<IEditorRenderBridge> bridge =
                createVulkanImGuiEditorBridge(window.get());
            IRenderBackendExtension* const extensions[]{ &bridge->backendExtension() };
            std::unique_ptr<IRenderBackend> backend = createRenderBackend(
                RenderBackendCreateInfo{ .extensions = extensions });
            backend->init(window.get(), deviceConfig());
            (void)installOutputLut(*backend);
            ImGui::GetIO().IniFilename = nullptr;

            const TextureDesc desc{ .width = 64, .height = 32,
                .format = TextureFormat::BC7_UNorm, .mipLevels = 7 };
            // 64x32 .. 1x1 in 4x4 blocks: 128, 32, 8, 2, 1, 1, 1 blocks of 16 bytes.
            CHECK(textureLevelRangeDataSize(desc, 0, 7) == textureDataSize(desc));
            CHECK(textureLevelRangeDataSize(desc, 4, 3) == (1u + 1u + 1u) * 16u);
            CHECK(textureLevelRangeDataSize(desc, 2, 2) == (8u + 2u) * 16u);
            std::vector<std::byte> chain(static_cast<size_t>(textureDataSize(desc)));
            for (size_t index = 0; index < chain.size(); ++index)
                chain[index] = static_cast<std::byte>(index * 7u);
            const auto levels = [&](uint32_t first, uint32_t count) {
                const size_t offset = static_cast<size_t>(
                    textureDataSize(desc) - textureLevelRangeDataSize(desc, first, 7u - first));
                return std::span(chain).subspan(offset,
                    static_cast<size_t>(textureLevelRangeDataSize(desc, first, count)));
            };

            const TextureHandle texture = backend->allocateTextureLevels(desc, 4, levels(4, 3));
            CHECK(texture.isValid());
            void* const coarse = bridge->editorTextureId(texture);
            CHECK(coarse != nullptr);
            gPreviewTexture = texture;
            for (uint32_t frame = 0; frame < 2; ++frame)
                (void)renderFrame(*backend, bridge.get(), window.get(), false, 0);
            CHECK(bridge->editorTextureId(texture) == coarse);

            // Levels must be finer than the resident ones and sized exactly.
            bool rejected = false;
            try { backend->uploadTextureLevels(texture, 4, levels(4, 1)); }
            catch (const std::invalid_argument&) { rejected = true; }
            CHECK(rejected);
            rejected = false;
            try { backend->uploadTextureLevels(texture, 2, levels(2, 1)); }
            catch (const std::invalid_argument&) { rejected = true; }
            CHECK(rejected);

            backend->uploadTextureLevels(texture, 2, levels(2, 2));
            // The switch waits for the frame that acquires the upload.
            CHECK(bridge->editorTextureId(texture) == coarse);
            (void)renderFrame(*backend, bridge.get(), window.get(), false, 0);
            void* const finer = bridge->editorTextureId(texture);
            CHECK(finer != nullptr && finer != coarse);
            backend->uploadTextureLevels(texture, 0, levels(0, 2));
            for (uint32_t frame = 0; frame < 3; ++frame)
                (void)renderFrame(*backend, bridge.get(), window.get(), false, 0);
            CHECK(bridge->editorTextureId(texture) != nullptr);

            // Freed with finer levels pending: nothing switches or leaks.
            const TextureHandle pending = backend->allocateTextureLevels(desc, 5, levels(5, 2));
            backend->uploadTextureLevels(pending, 1, levels(1, 4));
            backend->freeTexture(pending);
            // A full range is an ordinary texture.
            const TextureHandle full = backend->allocateTextureLevels(desc, 0, levels(0, 7));
            for (uint32_t frame = 0; frame < 3; ++frame)
                (void)renderFrame(*backend, bridge.get(), window.get(), false, 0);
            CHECK(bridge->editorTextureId(pending) == nullptr);
            gPreviewTexture = {};
            backend->freeTexture(full);
            backend->freeTexture(texture);
            backend->cleanup();
        }
        if (validation.messages() != 0u) std::cout << validation.text();
        CHECK(validation.messages() == 0u);
        return true;
    }

    // M7.9.3e: an arena reserved, then filled in parts across frames, each
    // part released by the transfer lane and acquired for its range only.
    bool testGeometryArenaInParts() {
        HiddenWindow window;
        ValidationCapture validation;
        {
            std::unique_ptr<IRenderBackend> backend =
                createRenderBackend(RenderBackendCreateInfo{});
            backend->init(window.get(), deviceConfig());
            (void)installOutputLut(*backend);

            const auto guid = [](uint8_t value) {
                AssetGuid::Bytes bytes{};
                bytes.fill(value);
                return AssetGuid(bytes);
            };
            GeometryArenaData arena;
            arena.vertexCount = 4096;
            arena.uint16Indices = { 0, 1, 2, 2, 1, 3 };
            arena.uint32Indices = { 0, 1, 2 };
            arena.primitives = {
                { { guid(1), guid(2) }, GeometryArenaIndexStream::UInt16, 0, 6, 0 },
                { { guid(3), guid(4) }, GeometryArenaIndexStream::UInt32, 0, 3, 100 },
            };
            std::vector<Vertex> vertices(arena.vertexCount);
            for (size_t index = 0; index < vertices.size(); ++index)
                vertices[index].pos = glm::vec3(static_cast<float>(index), 0.0f, 0.0f);
            const std::span<const std::byte> vertexBytes = std::as_bytes(std::span(vertices));
            const std::span<const std::byte> u16 = std::as_bytes(std::span(arena.uint16Indices));
            const std::span<const std::byte> u32 = std::as_bytes(std::span(arena.uint32Indices));
            CHECK(geometryArenaStreamBytes(arena, sizeof(Vertex), GeometryArenaStream::Vertex) ==
                vertexBytes.size());

            const GeometryArenaAllocation parts = backend->reserveGeometryArena(sizeof(Vertex), arena);
            CHECK(parts.valid() && parts.primitiveGeometry.size() == 2);
            // Vertices in three parts over three frames, the index streams in
            // the last.
            const size_t third = vertexBytes.size() / 3;
            backend->uploadGeometryArenaBytes(parts.primitiveGeometry,
                GeometryArenaStream::Vertex, 0, vertexBytes.subspan(0, third));
            (void)renderFrame(*backend, nullptr, window.get(), false, 0);
            backend->uploadGeometryArenaBytes(parts.primitiveGeometry,
                GeometryArenaStream::Vertex, third, vertexBytes.subspan(third, third));
            (void)renderFrame(*backend, nullptr, window.get(), false, 0);
            backend->uploadGeometryArenaBytes(parts.primitiveGeometry,
                GeometryArenaStream::Vertex, 2 * third, vertexBytes.subspan(2 * third));
            backend->uploadGeometryArenaBytes(parts.primitiveGeometry,
                GeometryArenaStream::UInt16Index, 0, u16);
            backend->uploadGeometryArenaBytes(parts.primitiveGeometry,
                GeometryArenaStream::UInt32Index, 0, u32.subspan(0, 4));
            backend->uploadGeometryArenaBytes(parts.primitiveGeometry,
                GeometryArenaStream::UInt32Index, 4, u32.subspan(4));

            // Out of range, or a stream the arena does not have, is rejected.
            bool rejected = false;
            try {
                backend->uploadGeometryArenaBytes(parts.primitiveGeometry,
                    GeometryArenaStream::Vertex, vertexBytes.size() - 8, vertexBytes.subspan(0, 16));
            } catch (const std::out_of_range&) { rejected = true; }
            CHECK(rejected);
            GeometryArenaData indices16 = arena;
            indices16.uint32Indices.clear();
            indices16.primitives.pop_back();
            const GeometryArenaAllocation narrow = backend->reserveGeometryArena(sizeof(Vertex), indices16);
            rejected = false;
            try {
                backend->uploadGeometryArenaBytes(narrow.primitiveGeometry,
                    GeometryArenaStream::UInt32Index, 0, u32);
            } catch (const std::invalid_argument&) { rejected = true; }
            CHECK(rejected);
            // Freed with parts still to upload.
            backend->uploadGeometryArenaBytes(narrow.primitiveGeometry,
                GeometryArenaStream::Vertex, 0, vertexBytes.subspan(0, third));
            backend->freeGeometryArena(narrow.primitiveGeometry);

            // A whole arena alongside, as allocateGeometryArena uploads it.
            const GeometryArenaAllocation whole =
                backend->allocateGeometryArena(sizeof(Vertex), vertexBytes, arena);
            CHECK(whole.valid());
            for (uint32_t frame = 0; frame < 4; ++frame)
                (void)renderFrame(*backend, nullptr, window.get(), false, 0);
            backend->freeGeometryArena(parts.primitiveGeometry);
            backend->freeGeometryArena(whole.primitiveGeometry);
            for (uint32_t frame = 0; frame < 3; ++frame)
                (void)renderFrame(*backend, nullptr, window.get(), false, 0);
            backend->cleanup();
        }
        if (validation.messages() != 0u) std::cout << validation.text();
        CHECK(validation.messages() == 0u);
        return true;
    }

    std::vector<uint8_t> readBytes(const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
    }

    // One screenshot at the backend's current transport. `reference` is the
    // qualification final-output capture of the same frame (null without
    // qualification).
    bool shootAndCheck(IRenderBackend& backend, GLFWwindow* window, uint64_t requestId,
        const std::function<void()>& armReference,
        const std::function<std::optional<FrameCapture>()>& takeReference) {
        const auto frame = [&] {
            return renderFrame(backend, nullptr, window, false, 0, nullptr, {}, true);
        };
        for (uint32_t warm = 0; warm < 3; ++warm) (void)frame();
        const Color::OutputTransport transport =
            backend.getRuntimeInfo().effectiveOutputTransportMode;
        std::string diagnostic;
        CHECK(backend.requestOutputScreenshot(requestId, diagnostic));
        CHECK(!backend.requestOutputScreenshot(requestId + 100u, diagnostic));
        CHECK(!diagnostic.empty());
        armReference();
        CHECK(frame());
        // Never waits: the frame's fence is seen at a later beginFrame.
        CHECK(!backend.takeOutputScreenshot());
        std::optional<OutputScreenshotImage> image;
        for (uint32_t later = 0; later < 6 && !image; ++later) {
            (void)frame();
            image = backend.takeOutputScreenshot();
        }
        CHECK(image.has_value());
        CHECK(!backend.takeOutputScreenshot());   // handed out once
        CHECK(image->failure == nullptr);
        CHECK(image->requestId == requestId);
        CHECK(image->transport == transport);
        const RenderExtent extent = backend.getRenderExtent();
        CHECK(image->width == extent.width && image->height == extent.height);
        CHECK(image->format == (transport == Color::OutputTransport::SdrSrgb
            ? OutputScreenshotPixelFormat::Bgra8Srgb : OutputScreenshotPixelFormat::Rgba16Float));
        CHECK(image->pixels.size() == size_t(extent.width) * extent.height *
            image->bytesPerPixel());
        // Still in use: another request is refused until release.
        CHECK(!backend.requestOutputScreenshot(requestId + 100u, diagnostic));

        const FrameCapture capture = outputScreenshotCapture(*image);
        // The grid drew something: not every pixel equals the first.
        const size_t stride = capture.pixelFormat == FrameCapturePixelFormat::Rgba32Float
            ? 16u : 4u;
        bool structured = false;
        for (size_t at = stride; at + stride <= capture.pixels.size() && !structured;
                at += stride)
            structured = std::memcmp(capture.pixels.data() + at, capture.pixels.data(),
                stride) != 0;
        CHECK(structured);
        const std::optional<FrameCapture> reference = takeReference();
        if (reference) {
            CHECK(reference->width == capture.width && reference->height == capture.height);
            CHECK(reference->pixelFormat == capture.pixelFormat);
            CHECK(reference->colorDomain == capture.colorDomain);
            CHECK(reference->pixels == capture.pixels);
        }

        // The files decode to the same values.
        const std::filesystem::path root = std::filesystem::current_path() /
            "vulkan_backend_frame_screenshots";
        const std::string stem = "shot-" + std::string(outputScreenshotTransportName(transport));
        const OutputScreenshotResult result = writeOutputScreenshot(root, stem, *image,
            capture, {});
        backend.releaseOutputScreenshot(requestId);
        CHECK(result.succeeded);
        const FrameCapture& expected = reference ? *reference : capture;
        if (transport == Color::OutputTransport::SdrSrgb) {
            const std::vector<uint8_t> file = readBytes(root / (stem + ".png"));
            int width = 0, height = 0, channels = 0;
            stbi_uc* decoded = stbi_load_from_memory(file.data(), int(file.size()),
                &width, &height, &channels, 3);
            CHECK(decoded != nullptr);
            bool same = width == int(expected.width) && height == int(expected.height);
            for (size_t pixel = 0; same && pixel < size_t(width) * height; ++pixel) {
                const auto* bgra = reinterpret_cast<const uint8_t*>(
                    expected.pixels.data()) + pixel * 4u;
                same = decoded[pixel * 3] == bgra[2] && decoded[pixel * 3 + 1] == bgra[1] &&
                    decoded[pixel * 3 + 2] == bgra[0];
            }
            stbi_image_free(decoded);
            CHECK(same);
        }
        else {
            const HdrOutputEncoding encoding{
                .primaries = transport == Color::OutputTransport::ScRgb
                    ? HdrPrimaries::Rec709 : HdrPrimaries::Rec2020,
                .paperWhiteNits = image->paperWhiteNits, .peakNits = image->peakNits };
            (void)writeFrameCapturePngPq(root / "expected.png", expected, encoding);
            CHECK(readBytes(root / (stem + ".png")) == readBytes(root / "expected.png"));
            if (jpegXrSupported()) {
                (void)writeFrameCaptureJpegXr(root / "expected.jxr", expected, encoding);
                const JpegXrHalfImage shot = readJpegXrHalf(root / (stem + ".jxr"));
                const JpegXrHalfImage want = readJpegXrHalf(root / "expected.jxr");
                CHECK(shot.width == want.width && shot.height == want.height);
                CHECK(shot.rgbaHalf == want.rgbaHalf);
            }
        }
        std::filesystem::remove_all(root);
        // Released: the next request is accepted (and cancelled unrecorded).
        CHECK(backend.requestOutputScreenshot(requestId + 1u, diagnostic));
        backend.releaseOutputScreenshot(requestId + 1u);
        CHECK(backend.requestOutputScreenshot(requestId + 2u, diagnostic));
        backend.releaseOutputScreenshot(requestId + 2u);
        std::cout << "  " << outputScreenshotTransportName(transport) << ' '
            << image->width << 'x' << image->height
            << (reference ? ", equal to the final-output capture" : "") << '\n';
        return true;
    }

    bool testOutputScreenshots() {
        HiddenWindow window;
        ValidationCapture validation;
        {
#if IRIDIUM_TEST_QUALIFICATION
            VulkanQualificationExtension qualification;
            IRenderBackendExtension* const extensions[] = { &qualification };
            std::unique_ptr<IRenderBackend> backend =
                createRenderBackend(RenderBackendCreateInfo{ .extensions = extensions });
#else
            std::unique_ptr<IRenderBackend> backend =
                createRenderBackend(RenderBackendCreateInfo{});
#endif
            backend->init(window.get(), deviceConfig());
            (void)installOutputLut(*backend);
            uint64_t requestId = 1;
            for (const Color::OutputTransport transport : { Color::OutputTransport::SdrSrgb,
                     Color::OutputTransport::ScRgb, Color::OutputTransport::Hdr10Pq }) {
                if (transport != Color::OutputTransport::SdrSrgb) {
                    backend->setOutputTransport(window.get(), transport);
                    if (backend->getRuntimeInfo().effectiveOutputTransportMode != transport) {
                        std::cout << "  " << outputScreenshotTransportName(transport)
                            << " not presentable here; skipped\n";
                        continue;
                    }
                }
                const uint64_t id = requestId;
                requestId += 10u;
#if IRIDIUM_TEST_QUALIFICATION
                const FrameCapturePoint point = transport == Color::OutputTransport::SdrSrgb
                    ? FrameCapturePoint::FinalSdr : FrameCapturePoint::FinalOutput;
                const bool ok = shootAndCheck(*backend, window.get(), id,
                    [&] { qualification.armFrameCapture(id, point); },
                    [&]() -> std::optional<FrameCapture> {
                        // Collected at the same retirement; no wait.
                        std::vector<FrameCapture> captures =
                            qualification.collectFrameCaptures(false);
                        if (captures.size() != 1u) return std::nullopt;
                        return std::move(captures.front());
                    });
#else
                const bool ok = shootAndCheck(*backend, window.get(), id, [] {},
                    []() -> std::optional<FrameCapture> { return std::nullopt; });
#endif
                CHECK(ok);
            }
            backend->setOutputTransport(window.get(), Color::OutputTransport::SdrSrgb);
            backend->cleanup();
        }
        if (validation.messages() != 0u) std::cout << validation.text();
        CHECK(validation.messages() == 0u);
        return true;
    }

    struct TestCase {
        const char* name;
        bool (*run)();
    };

} // namespace

int main() {
    constexpr TestCase tests[] = {
        { "Headless frames without an editor bridge", testHeadlessFramesWithoutEditorBridge },
        { "Output LUT atlas and Texture3D", testOutputLutAtlasAndTexture3D },
        { "Editor bridge frames", testEditorBridgeFrames },
        { "Progressive texture levels", testProgressiveTextureLevels },
        { "Geometry arena in parts", testGeometryArenaInParts },
        { "Output screenshots", testOutputScreenshots },
    };
    size_t failures = 0;
    for (const TestCase& test : tests) {
        try {
            if (test.run()) {
                std::cout << "[PASS] " << test.name << '\n';
            }
            else {
                ++failures;
                std::cerr << "[FAIL] " << test.name << '\n';
            }
        }
        catch (const std::exception& exception) {
            ++failures;
            std::cerr << "[FAIL] " << test.name << ": " << exception.what() << '\n';
        }
    }
    constexpr size_t testCount = sizeof(tests) / sizeof(tests[0]);
    std::cout << testCount - failures << '/' << testCount << " tests passed\n";
    return failures == 0 ? 0 : 1;
}
