#pragma once
#include <cstdint>
#include <string>
#include <type_traits>
#include <glm/glm.hpp>
#include "core/types/RenderHandles.h" 
#include "material/MaterialRuntime.h"

namespace Iridium {

    enum class ShaderProgram : uint8_t {
        CanonicalPbrGBuffer,
        CanonicalComplexOpaqueForward,
        CanonicalComplexForward,
    };
    enum class RenderPassClass : uint8_t { GBuffer, Forward, Transparent };
    enum class PrimitiveTopology : uint8_t { TriangleList };
    enum class PolygonMode : uint8_t { Fill, Line };
    enum class CullMode : uint8_t { None, Front, Back };
    enum class FrontFace : uint8_t { Clockwise, CounterClockwise };
    enum class RenderQueue : uint8_t {
        Opaque,
        ForwardOpaque,
        Transparent,
    };

    constexpr bool renderQueueWritesDepth(RenderQueue queue) noexcept {
        return queue == RenderQueue::Opaque ||
            queue == RenderQueue::ForwardOpaque;
    }

    enum class BlendMode : uint8_t {
        Opaque,
        AlphaBlend,
        PremultipliedAlpha,
        Additive,
    };
    enum class DepthCompare : uint8_t { Less, LessOrEqual, Greater, Always };

    constexpr uint8_t ColorWriteR = 0x01;
    constexpr uint8_t ColorWriteG = 0x02;
    constexpr uint8_t ColorWriteB = 0x04;
    constexpr uint8_t ColorWriteA = 0x08;
    constexpr uint8_t ColorWriteAll = 0x0F;

    // Defines exactly how the GPU should render this specific material
    struct PipelineStateDesc {
        ShaderProgram shaderProgram = ShaderProgram::CanonicalPbrGBuffer;
        RenderPassClass renderPass = RenderPassClass::GBuffer;
        PrimitiveTopology topology = PrimitiveTopology::TriangleList;
        PolygonMode polygonMode = PolygonMode::Fill;
        CullMode cullMode = CullMode::Back;
        FrontFace frontFace = FrontFace::Clockwise;
        BlendMode blendMode = BlendMode::Opaque;
        DepthCompare depthCompare = DepthCompare::Less;
        uint8_t colorWriteMask = ColorWriteAll;
        bool depthTest = true;
        bool depthWrite = true;

        constexpr bool operator==(const PipelineStateDesc&) const noexcept = default;
    };

    static_assert(std::is_trivially_copyable_v<PipelineStateDesc>);

    // The complete package handed from the AssetManager to the Backend
    struct MaterialAsset {
        std::string name;

        // Visual Data
        TextureHandle albedoMap;
        TextureHandle normalMap;
        TextureHandle pbrMap;
        TextureHandle emissiveMap;
        TextureHandle transmissionMap;

        glm::vec4 baseColor = glm::vec4(1.0f);
        glm::vec4 emissiveFactor = glm::vec4(0.0f);
        float metallic = 0.0f;
        float roughness = 1.0f;
        float normalScale = 1.0f;
        RenderQueue renderQueue = RenderQueue::Opaque;
        float alphaCutoff = 0.0f;
        float transmissionFactor = 0.0f;

        // Pipeline State Data
        PipelineStateDesc pipelineState;
    };

    struct MaterialBinding {
        MaterialHandle material;
        PipelineHandle pipeline;
        RenderQueue renderQueue;
        uint64_t opaqueSortKey;
        // M8b.6: the same state with the other front face, for an instance
        // whose transform mirrors (its windings arrive reversed). Equal to
        // `pipeline` for a material that culls nothing; invalid on a binding
        // built without one, which then draws with `pipeline`.
        PipelineHandle mirroredPipeline{};
    };

    // The pipeline an instance under `worldTransform` draws a binding with.
    [[nodiscard]] constexpr PipelineHandle instancePipeline(
        const MaterialBinding& binding, bool mirrored) noexcept {
        return mirrored && binding.mirroredPipeline.isValid()
            ? binding.mirroredPipeline : binding.pipeline;
    }

    struct CanonicalMaterialAsset {
        std::string name;
        PackedGpuMaterial packed;
        std::array<TextureHandle, PackedGpuMaterial::MaxTextureUses> textures{};
        PipelineStateDesc pipelineState;
    };

    constexpr uint64_t makeOpaqueSortKey(PipelineHandle pipeline, MaterialHandle material) noexcept {
        return (static_cast<uint64_t>(pipeline.id) << 32) | material.id;
    }

}
