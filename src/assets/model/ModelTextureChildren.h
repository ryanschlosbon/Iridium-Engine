#pragma once

// M7.9.1c: schema 8 model parents reference their texture views as child
// artifacts instead of embedding the payloads. The MTR1 section lists, in
// view order, each view's identity, manifest and payload size plus the
// child's CookKey and artifact hash. Decoding resolves every child and yields
// exactly the embedded CookedModelTextureView, so consumers are unchanged.

#include "assets/cooker/CookedArtifactResolver.h"
#include "assets/cooker/CookTypes.h"
#include "assets/texture/TextureProduct.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Iridium {

    struct CookedModelTextureView;

    inline constexpr uint32_t kCookedModelTextureReferenceSection = 0x4d545231; // MTR1
    inline constexpr uint32_t kCookedModelTextureReferenceSectionSchemaVersion = 1;

    struct CookedModelTextureChild {
        std::string cookKey;
        std::string artifactHash;

        bool operator==(const CookedModelTextureChild&) const = default;
    };

    struct CookedModelTextureReference {
        AssetGuid textureGuid;
        uint32_t sourceImageIndex = 0;
        std::string viewKey;
        CookedTextureManifest manifest;
        uint64_t payloadSize = 0;
        CookedModelTextureChild child;

        bool operator==(const CookedModelTextureReference&) const = default;
    };

    // Throws std::invalid_argument when the spans differ in length or a key or
    // hash is not 64 lower-case hex characters.
    [[nodiscard]] std::vector<std::byte> serializeModelTextureReferences(
        std::span<const CookedModelTextureView> views,
        std::span<const CookedModelTextureChild> children);
    [[nodiscard]] std::optional<std::vector<CookedModelTextureReference>>
        readModelTextureReferences(std::span<const std::byte> bytes,
            std::vector<CookDiagnostic>& diagnostics);

    // Fetches and validates every child (artifact hash, type, schema, GUID,
    // CookKey, manifest and payload size). MODEL_TEXTURE_CHILD_MISSING when
    // there is no resolver or a child is unavailable.
    [[nodiscard]] std::optional<std::vector<CookedModelTextureView>>
        resolveModelTextureReferences(
            std::span<const CookedModelTextureReference> references,
            const CookedArtifactResolver* resolver,
            std::vector<CookDiagnostic>& diagnostics);

    // True when decoding failed only because a texture child is unavailable,
    // the case the editor recovers from by cooking the parent again.
    [[nodiscard]] bool hasMissingTextureChild(
        std::span<const CookDiagnostic> diagnostics) noexcept;

} // namespace Iridium
