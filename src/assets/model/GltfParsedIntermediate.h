#pragma once

// M7.9.1a: the glTF importer's parsed intermediate (parse -> cook, in process).
// Schema 3 carries primitive vertex and index arrays as raw binary blocks next to
// a small JSON document, instead of one JSON object per vertex (schema 2 wrote
// about 96 MB of text for the Alfa model and spent ~4-5 s writing and re-parsing
// it on every cook). Primitive structural fingerprints keep hashing the schema 2
// text form, produced here directly without building the JSON tree.

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Iridium {

    struct GltfWorkingVertex {
        glm::vec3 pos{ 0.0f };
        glm::vec4 color{ 1.0f };
        glm::vec3 normal{ 0.0f, 1.0f, 0.0f };
        glm::vec2 uv0{ 0.0f };
        glm::vec4 tangent{ 1.0f, 0.0f, 0.0f, 1.0f };
        glm::vec2 uv1{ 0.0f };
    };

    // The primitive structural fingerprint text: byte-identical to
    // nlohmann::ordered_json::dump() of the schema 2 fingerprint record
    // {attribute_mask, indices, topology, transform, vertices (color, normal,
    // position, tangent, texcoord0, texcoord1), material_content_hash}.
    // `transformJson` and `materialContentHashJson` are already-dumped JSON
    // values (an array of 16 numbers and a string).
    [[nodiscard]] std::string gltfPrimitiveFingerprintText(uint32_t attributeMask,
        std::span<const uint32_t> indices, uint32_t topology,
        std::string_view transformJson, std::span<const GltfWorkingVertex> vertices,
        std::string_view materialContentHashJson);

    // Where one primitive's arrays live in the geometry block (byte offsets).
    struct GltfGeometryRange {
        uint64_t vertexOffset = 0;
        uint64_t vertexCount = 0;
        uint64_t indexOffset = 0;
        uint64_t indexCount = 0;
    };

    // Appends primitive arrays to the geometry block.
    class GltfGeometryBlockWriter {
    public:
        GltfGeometryRange append(std::span<const GltfWorkingVertex> vertices,
            std::span<const uint32_t> indices);
        [[nodiscard]] std::span<const std::byte> bytes() const noexcept { return bytes_; }

    private:
        std::vector<std::byte> bytes_;
    };

    // Container: magic, schema, JSON length, JSON text, padding to 8, geometry block.
    [[nodiscard]] std::vector<std::byte> encodeGltfParsedDocument(uint32_t schema,
        std::string_view json, std::span<const std::byte> geometry);

    struct GltfParsedDocumentView {
        uint32_t schema = 0;
        std::string_view json;
        std::span<const std::byte> geometry;
    };
    // Throws std::runtime_error on a malformed container.
    [[nodiscard]] GltfParsedDocumentView decodeGltfParsedDocument(
        std::span<const std::byte> bytes);

    // Read one primitive's arrays; throw on out-of-range ranges or non-finite
    // vertex values (as the schema 2 reader did).
    void readGltfVertices(std::span<const std::byte> geometry, const GltfGeometryRange& range,
        std::vector<GltfWorkingVertex>& vertices);
    void readGltfIndices(std::span<const std::byte> geometry, const GltfGeometryRange& range,
        std::vector<uint32_t>& indices);

} // namespace Iridium
