#include "assets/color/ColorLutProduct.h"

#include <cmath>
#include <cstring>

namespace Iridium {

    namespace {

        static_assert(sizeof(glm::vec3) == 3 * sizeof(float), "nodes are packed float3");
        constexpr size_t HeaderFloats = 6;   // domain min xyz, domain max xyz
        constexpr size_t HeaderBytes = sizeof(uint32_t) + HeaderFloats * sizeof(float);

        void error(std::vector<CookDiagnostic>& diagnostics, std::string code,
            std::string message) {
            diagnostics.push_back({ .code = std::move(code), .field = "/",
                .message = std::move(message) });
        }

        template <typename T>
        void append(std::vector<std::byte>& bytes, const T& value) {
            const auto* p = reinterpret_cast<const std::byte*>(&value);
            bytes.insert(bytes.end(), p, p + sizeof(T));
        }

    } // namespace

    CookProduct makeCookedColorLutProduct(const Color::ColorLut& lut) {
        CookProduct result{
            .artifactType = std::string(kColorLutAssetType),
            .artifactSchemaVersion = kCookedColorLutSchemaVersion,
        };
        if (!lut.valid()) {
            error(result.diagnostics, "COLOR_LUT_INVALID",
                "The look LUT is not a valid 2..128 node 3D table.");
            return result;
        }
        std::vector<std::byte> bytes;
        bytes.reserve(HeaderBytes + lut.nodes.size() * 3 * sizeof(float));
        append(bytes, lut.size);
        for (int i = 0; i < 3; ++i) append(bytes, lut.domainMin[i]);
        for (int i = 0; i < 3; ++i) append(bytes, lut.domainMax[i]);
        for (const glm::vec3& node : lut.nodes)
            for (int i = 0; i < 3; ++i) append(bytes, node[i]);
        result.sections.push_back({ .id = kCookedColorLutSection,
            .schemaVersion = kCookedColorLutSchemaVersion, .alignment = 16,
            .bytes = std::move(bytes) });
        return result;
    }

    CookedColorLutReadResult readCookedColorLutProduct(const CookedArtifact& artifact) {
        CookedColorLutReadResult result;
        if (artifact.artifactType != kColorLutAssetType ||
            artifact.artifactSchemaVersion != kCookedColorLutSchemaVersion ||
            artifact.sections.size() != 1 ||
            artifact.sections[0].id != kCookedColorLutSection ||
            artifact.sections[0].schemaVersion != kCookedColorLutSchemaVersion) {
            error(result.diagnostics, "COLOR_LUT_ARTIFACT",
                "Cooked artifact is not a supported look LUT.");
            return result;
        }
        const std::vector<std::byte>& bytes = artifact.sections[0].bytes;
        if (bytes.size() < HeaderBytes) {
            error(result.diagnostics, "COLOR_LUT_TRUNCATED", "Look LUT header is truncated.");
            return result;
        }
        Color::ColorLut lut;
        std::memcpy(&lut.size, bytes.data(), sizeof(uint32_t));
        float header[HeaderFloats];
        std::memcpy(header, bytes.data() + sizeof(uint32_t), sizeof(header));
        lut.domainMin = { header[0], header[1], header[2] };
        lut.domainMax = { header[3], header[4], header[5] };
        if (lut.size < 2 || lut.size > Color::ColorLut::MaxStoredSize) {
            error(result.diagnostics, "COLOR_LUT_SIZE", "Look LUT size is out of range.");
            return result;
        }
        const size_t count = static_cast<size_t>(lut.size) * lut.size * lut.size;
        if (bytes.size() != HeaderBytes + count * 3 * sizeof(float)) {
            error(result.diagnostics, "COLOR_LUT_TRUNCATED", "Look LUT payload size is wrong.");
            return result;
        }
        lut.nodes.resize(count);
        std::memcpy(lut.nodes.data(), bytes.data() + HeaderBytes, count * 3 * sizeof(float));
        for (const glm::vec3& node : lut.nodes)
            if (!std::isfinite(node.x) || !std::isfinite(node.y) || !std::isfinite(node.z)) {
                error(result.diagnostics, "COLOR_LUT_FINITE", "Look LUT holds a non-finite node.");
                return result;
            }
        if (!lut.valid()) {
            error(result.diagnostics, "COLOR_LUT_INVALID", "Look LUT domain is empty.");
            return result;
        }
        result.lut = std::move(lut);
        return result;
    }

} // namespace Iridium
