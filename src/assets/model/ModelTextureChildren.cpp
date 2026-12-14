#include "assets/model/ModelTextureChildren.h"

#include "assets/model/ModelProduct.h"

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace Iridium {

    namespace {

        constexpr std::array<std::byte, 8> kTextureReferenceMagic{
            std::byte{ 'I' }, std::byte{ 'R' }, std::byte{ 'M' }, std::byte{ 'T' },
            std::byte{ 'R' }, std::byte{ 'E' }, std::byte{ 'F' }, std::byte{ '1' },
        };
        // GUID, source image, manifest size, payload size, view key, child
        // CookKey, child artifact hash.
        constexpr size_t kFixedRecordSize = 16 + 4 + 4 + 8 + 64 + 64 + 64;

        template <typename Integer>
        void appendInteger(std::vector<std::byte>& output, Integer value) {
            using Unsigned = std::make_unsigned_t<Integer>;
            const Unsigned bits = static_cast<Unsigned>(value);
            for (size_t index = 0; index < sizeof(Integer); ++index) {
                output.push_back(static_cast<std::byte>((bits >> (index * 8)) & 0xffu));
            }
        }

        template <typename Integer>
        Integer readInteger(std::span<const std::byte> bytes, size_t offset) {
            using Unsigned = std::make_unsigned_t<Integer>;
            Unsigned bits = 0;
            for (size_t index = 0; index < sizeof(Integer); ++index) {
                bits |= static_cast<Unsigned>(
                    static_cast<Unsigned>(std::to_integer<uint8_t>(bytes[offset + index]))
                    << (index * 8));
            }
            return static_cast<Integer>(bits);
        }

        void appendText(std::vector<std::byte>& output, std::string_view text) {
            const auto* begin = reinterpret_cast<const std::byte*>(text.data());
            output.insert(output.end(), begin, begin + text.size());
        }

        std::string readText(std::span<const std::byte> bytes, size_t offset, size_t size) {
            return std::string(reinterpret_cast<const char*>(bytes.data() + offset), size);
        }

        void addError(std::vector<CookDiagnostic>& diagnostics, std::string code,
            std::string field, std::string message) {
            diagnostics.push_back(CookDiagnostic{
                .severity = CookDiagnosticSeverity::Error,
                .code = std::move(code),
                .field = std::move(field),
                .message = std::move(message),
            });
        }

        CookSection* findChildSection(CookedArtifact& artifact, uint32_t id) {
            const auto found = std::ranges::find_if(artifact.sections,
                [id](const CookSection& section) { return section.id == id; });
            return found == artifact.sections.end() ? nullptr : &*found;
        }

    } // namespace

    std::vector<std::byte> serializeModelTextureReferences(
        std::span<const CookedModelTextureView> views,
        std::span<const CookedModelTextureChild> children) {
        if (views.size() != children.size() ||
            views.size() > std::numeric_limits<uint32_t>::max()) {
            throw std::invalid_argument(
                "Texture references need exactly one child per texture view.");
        }
        std::vector<std::byte> output(kTextureReferenceMagic.begin(), kTextureReferenceMagic.end());
        appendInteger<uint32_t>(output, kCookedModelTextureReferenceSectionSchemaVersion);
        appendInteger<uint32_t>(output, static_cast<uint32_t>(views.size()));
        for (size_t index = 0; index < views.size(); ++index) {
            const CookedModelTextureView& view = views[index];
            const CookedModelTextureChild& child = children[index];
            const std::vector<std::byte> manifest = serializeTextureManifest(view.manifest);
            if (view.viewKey.size() != 64 || !isCookKeyText(child.cookKey) ||
                !isCookKeyText(child.artifactHash) ||
                manifest.size() > std::numeric_limits<uint32_t>::max()) {
                throw std::invalid_argument("Texture reference record exceeds schema limits.");
            }
            const auto& guid = view.textureGuid.bytes();
            output.insert(output.end(), reinterpret_cast<const std::byte*>(guid.data()),
                reinterpret_cast<const std::byte*>(guid.data() + guid.size()));
            appendInteger<uint32_t>(output, view.sourceImageIndex);
            appendInteger<uint32_t>(output, static_cast<uint32_t>(manifest.size()));
            appendInteger<uint64_t>(output, view.payload.size());
            appendText(output, view.viewKey);
            appendText(output, child.cookKey);
            appendText(output, child.artifactHash);
            output.insert(output.end(), manifest.begin(), manifest.end());
        }
        return output;
    }

    std::optional<std::vector<CookedModelTextureReference>> readModelTextureReferences(
        std::span<const std::byte> bytes, std::vector<CookDiagnostic>& diagnostics) {
        constexpr size_t headerSize = kTextureReferenceMagic.size() + 8;
        if (bytes.size() < headerSize ||
            !std::equal(kTextureReferenceMagic.begin(), kTextureReferenceMagic.end(),
                bytes.begin())) {
            addError(diagnostics, "MODEL_TEXTURE_REFERENCE_HEADER", "/texture_references",
                "Cooked model texture-reference section header is invalid.");
            return std::nullopt;
        }
        const uint32_t schema = readInteger<uint32_t>(bytes, 8);
        const uint32_t count = readInteger<uint32_t>(bytes, 12);
        if (schema != kCookedModelTextureReferenceSectionSchemaVersion) {
            addError(diagnostics, "MODEL_TEXTURE_REFERENCE_SCHEMA", "/texture_references",
                "Cooked model texture-reference section schema is unsupported.");
            return std::nullopt;
        }
        std::vector<CookedModelTextureReference> result;
        result.reserve(std::min<size_t>(count, bytes.size() / kFixedRecordSize));
        size_t offset = headerSize;
        for (uint32_t index = 0; index < count; ++index) {
            const std::string field = "/texture_references/" + std::to_string(index);
            if (kFixedRecordSize > bytes.size() - offset) {
                addError(diagnostics, "MODEL_TEXTURE_REFERENCE_RECORD", field,
                    "Texture reference record is truncated.");
                return std::nullopt;
            }
            CookedModelTextureReference reference;
            AssetGuid::Bytes guid{};
            std::ranges::transform(bytes.subspan(offset, guid.size()), guid.begin(),
                [](std::byte value) { return std::to_integer<uint8_t>(value); });
            reference.textureGuid = AssetGuid(guid);
            reference.sourceImageIndex = readInteger<uint32_t>(bytes, offset + 16);
            const uint32_t manifestSize = readInteger<uint32_t>(bytes, offset + 20);
            reference.payloadSize = readInteger<uint64_t>(bytes, offset + 24);
            reference.viewKey = readText(bytes, offset + 32, 64);
            reference.child.cookKey = readText(bytes, offset + 96, 64);
            reference.child.artifactHash = readText(bytes, offset + 160, 64);
            offset += kFixedRecordSize;
            if (!isCookKeyText(reference.viewKey) || !isCookKeyText(reference.child.cookKey) ||
                !isCookKeyText(reference.child.artifactHash) ||
                manifestSize > bytes.size() - offset) {
                addError(diagnostics, "MODEL_TEXTURE_REFERENCE_RECORD", field,
                    "Texture reference keys or manifest bounds are invalid.");
                return std::nullopt;
            }
            std::vector<CookDiagnostic> textureDiagnostics;
            const auto manifest =
                readTextureManifest(bytes.subspan(offset, manifestSize), textureDiagnostics);
            if (!manifest || hasCookErrors(textureDiagnostics) ||
                hasCookErrors(validateTextureProduct(*manifest, reference.payloadSize))) {
                addError(diagnostics, "MODEL_TEXTURE_REFERENCE_MANIFEST", field,
                    "Referenced texture manifest is invalid.");
                return std::nullopt;
            }
            reference.manifest = *manifest;
            offset += manifestSize;
            result.push_back(std::move(reference));
        }
        if (offset != bytes.size()) {
            addError(diagnostics, "MODEL_TEXTURE_REFERENCE_TRAILING_DATA",
                "/texture_references", "Texture-reference section has trailing data.");
            return std::nullopt;
        }
        return result;
    }

    std::optional<std::vector<CookedModelTextureView>> resolveModelTextureReferences(
        std::span<const CookedModelTextureReference> references,
        const CookedArtifactResolver* resolver, std::vector<CookDiagnostic>& diagnostics) {
        std::vector<CookedModelTextureView> views;
        views.reserve(references.size());
        for (size_t index = 0; index < references.size(); ++index) {
            const CookedModelTextureReference& reference = references[index];
            const std::string field = "/texture_references/" + std::to_string(index);
            std::optional<CookedArtifactBlob> blob =
                resolver ? resolver->resolve(reference.child.cookKey) : std::nullopt;
            if (!blob) {
                addError(diagnostics, "MODEL_TEXTURE_CHILD_MISSING", field,
                    "Texture child " + reference.child.cookKey + " is not available" +
                        (resolver ? "." : " (no resolver)."));
                return std::nullopt;
            }
            if (blob->artifactHash != reference.child.artifactHash) {
                addError(diagnostics, "MODEL_TEXTURE_CHILD_HASH", field,
                    "Texture child artifact hash does not match its parent reference.");
                return std::nullopt;
            }
            CookedArtifactReadResult child = readCookedArtifact(blob->bytes, blob->artifactHash);
            const CookSection* manifestSection = child.valid()
                ? findChildSection(*child.artifact, kCookedTextureManifestSection) : nullptr;
            CookSection* payloadSection = child.valid()
                ? findChildSection(*child.artifact, kCookedTexturePayloadSection) : nullptr;
            if (!child.valid() || child.artifact->artifactType != "iridium.texture" ||
                child.artifact->artifactSchemaVersion != kCookedTextureSchemaVersion ||
                child.artifact->assetGuid != reference.textureGuid ||
                child.artifact->cookKey != reference.child.cookKey ||
                !manifestSection || !payloadSection ||
                manifestSection->bytes != serializeTextureManifest(reference.manifest) ||
                payloadSection->bytes.size() != reference.payloadSize) {
                addError(diagnostics, "MODEL_TEXTURE_CHILD_INVALID", field,
                    "Texture child does not match its parent reference.");
                return std::nullopt;
            }
            views.push_back(CookedModelTextureView{
                .textureGuid = reference.textureGuid,
                .sourceImageIndex = reference.sourceImageIndex,
                .viewKey = reference.viewKey,
                .manifest = reference.manifest,
                .payload = std::move(payloadSection->bytes),
            });
        }
        return views;
    }

    bool hasMissingTextureChild(std::span<const CookDiagnostic> diagnostics) noexcept {
        return std::ranges::any_of(diagnostics, [](const CookDiagnostic& diagnostic) {
            return diagnostic.severity == CookDiagnosticSeverity::Error &&
                (diagnostic.code == "MODEL_TEXTURE_CHILD_MISSING" ||
                    diagnostic.code == "MODEL_TEXTURE_CHILD_HASH" ||
                    diagnostic.code == "MODEL_TEXTURE_CHILD_INVALID");
        });
    }

} // namespace Iridium
