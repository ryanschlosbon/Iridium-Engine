#include "assets/model/GltfParsedIntermediate.h"

#include <nlohmann/json.hpp>

#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace Iridium {

    namespace {

        // Floats per vertex in the geometry block, in GltfWorkingVertex field order.
        constexpr size_t VertexFloats = 3 + 4 + 3 + 2 + 4 + 2;
        constexpr size_t VertexBytes = VertexFloats * sizeof(float);
        constexpr std::array<char, 4> Magic{ 'I', 'G', 'P', 'I' };
        constexpr size_t HeaderBytes = 4 + 4 + 8;

        // nlohmann's dump of a number_float_t (double) value: "null" for
        // non-finite values, else its Grisu2 shortest round-trip form. The JSON
        // tree stored each float as a double, so the float is widened first.
        void appendNumber(std::string& out, float value) {
            const double widened = static_cast<double>(value);
            if (!std::isfinite(widened)) {
                out += "null";
                return;
            }
            std::array<char, 64> buffer{};
            char* end = ::nlohmann::detail::to_chars(buffer.data(),
                buffer.data() + buffer.size(), widened);
            out.append(buffer.data(), end);
        }

        void appendUnsigned(std::string& out, uint64_t value) {
            std::array<char, 24> buffer{};
            const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
            out.append(buffer.data(), result.ptr);
        }

        template <size_t N>
        void appendVector(std::string& out, const float* values) {
            out += '[';
            for (size_t index = 0; index < N; ++index) {
                if (index != 0) out += ',';
                appendNumber(out, values[index]);
            }
            out += ']';
        }

        void appendVertex(std::string& out, const GltfWorkingVertex& vertex) {
            out += "{\"color\":";
            appendVector<4>(out, &vertex.color.x);
            out += ",\"normal\":";
            appendVector<3>(out, &vertex.normal.x);
            out += ",\"position\":";
            appendVector<3>(out, &vertex.pos.x);
            out += ",\"tangent\":";
            appendVector<4>(out, &vertex.tangent.x);
            out += ",\"texcoord0\":";
            appendVector<2>(out, &vertex.uv0.x);
            out += ",\"texcoord1\":";
            appendVector<2>(out, &vertex.uv1.x);
            out += '}';
        }

        void checkRange(std::span<const std::byte> geometry, uint64_t offset, uint64_t count,
            size_t elementBytes) {
            if (count > (UINT64_MAX - offset) / elementBytes ||
                offset + count * elementBytes > geometry.size())
                throw std::runtime_error("Parsed glTF geometry range is out of bounds.");
        }

    } // namespace

    std::string gltfPrimitiveFingerprintText(uint32_t attributeMask,
        std::span<const uint32_t> indices, uint32_t topology,
        std::string_view transformJson, std::span<const GltfWorkingVertex> vertices,
        std::string_view materialContentHashJson) {
        std::string out;
        // Typical vertex text is ~250 bytes; reserving avoids regrowth.
        out.reserve(128 + indices.size() * 7 + vertices.size() * 256 + transformJson.size());
        out += "{\"attribute_mask\":";
        appendUnsigned(out, attributeMask);
        out += ",\"indices\":[";
        for (size_t index = 0; index < indices.size(); ++index) {
            if (index != 0) out += ',';
            appendUnsigned(out, indices[index]);
        }
        out += "],\"topology\":";
        appendUnsigned(out, topology);
        out += ",\"transform\":";
        out += transformJson;
        out += ",\"vertices\":[";
        for (size_t index = 0; index < vertices.size(); ++index) {
            if (index != 0) out += ',';
            appendVertex(out, vertices[index]);
        }
        out += "],\"material_content_hash\":";
        out += materialContentHashJson;
        out += '}';
        return out;
    }

    GltfGeometryRange GltfGeometryBlockWriter::append(
        std::span<const GltfWorkingVertex> vertices, std::span<const uint32_t> indices) {
        GltfGeometryRange range;
        range.vertexOffset = bytes_.size();
        range.vertexCount = vertices.size();
        bytes_.resize(bytes_.size() + vertices.size() * VertexBytes);
        std::byte* out = bytes_.data() + range.vertexOffset;
        for (const GltfWorkingVertex& vertex : vertices) {
            const float values[VertexFloats]{
                vertex.pos.x, vertex.pos.y, vertex.pos.z,
                vertex.color.x, vertex.color.y, vertex.color.z, vertex.color.w,
                vertex.normal.x, vertex.normal.y, vertex.normal.z,
                vertex.uv0.x, vertex.uv0.y,
                vertex.tangent.x, vertex.tangent.y, vertex.tangent.z, vertex.tangent.w,
                vertex.uv1.x, vertex.uv1.y,
            };
            std::memcpy(out, values, VertexBytes);
            out += VertexBytes;
        }
        range.indexOffset = bytes_.size();
        range.indexCount = indices.size();
        bytes_.resize(bytes_.size() + indices.size_bytes());
        if (!indices.empty())
            std::memcpy(bytes_.data() + range.indexOffset, indices.data(), indices.size_bytes());
        return range;
    }

    std::vector<std::byte> encodeGltfParsedDocument(uint32_t schema, std::string_view json,
        std::span<const std::byte> geometry) {
        const size_t jsonEnd = HeaderBytes + json.size();
        const size_t geometryStart = (jsonEnd + 7u) & ~size_t{ 7u };
        std::vector<std::byte> bytes(geometryStart + geometry.size());
        const uint64_t jsonBytes = json.size();
        std::memcpy(bytes.data(), Magic.data(), Magic.size());
        std::memcpy(bytes.data() + 4, &schema, sizeof(schema));
        std::memcpy(bytes.data() + 8, &jsonBytes, sizeof(jsonBytes));
        std::memcpy(bytes.data() + HeaderBytes, json.data(), json.size());
        if (!geometry.empty())
            std::memcpy(bytes.data() + geometryStart, geometry.data(), geometry.size());
        return bytes;
    }

    GltfParsedDocumentView decodeGltfParsedDocument(std::span<const std::byte> bytes) {
        if (bytes.size() < HeaderBytes ||
            std::memcmp(bytes.data(), Magic.data(), Magic.size()) != 0)
            throw std::runtime_error("Parsed glTF intermediate is not a schema 3 container.");
        GltfParsedDocumentView view;
        uint64_t jsonBytes = 0;
        std::memcpy(&view.schema, bytes.data() + 4, sizeof(view.schema));
        std::memcpy(&jsonBytes, bytes.data() + 8, sizeof(jsonBytes));
        if (jsonBytes > bytes.size() - HeaderBytes)
            throw std::runtime_error("Parsed glTF intermediate JSON section is truncated.");
        const size_t jsonEnd = HeaderBytes + static_cast<size_t>(jsonBytes);
        const size_t geometryStart = std::min(bytes.size(), (jsonEnd + 7u) & ~size_t{ 7u });
        view.json = std::string_view(
            reinterpret_cast<const char*>(bytes.data() + HeaderBytes), static_cast<size_t>(jsonBytes));
        view.geometry = bytes.subspan(geometryStart);
        return view;
    }

    void readGltfVertices(std::span<const std::byte> geometry, const GltfGeometryRange& range,
        std::vector<GltfWorkingVertex>& vertices) {
        checkRange(geometry, range.vertexOffset, range.vertexCount, VertexBytes);
        vertices.resize(static_cast<size_t>(range.vertexCount));
        const std::byte* in = geometry.data() + range.vertexOffset;
        for (GltfWorkingVertex& vertex : vertices) {
            float values[VertexFloats];
            std::memcpy(values, in, VertexBytes);
            in += VertexBytes;
            for (const float value : values) {
                if (!std::isfinite(value))
                    throw std::runtime_error("Parsed vertex contains a non-finite value.");
            }
            vertex.pos = { values[0], values[1], values[2] };
            vertex.color = { values[3], values[4], values[5], values[6] };
            vertex.normal = { values[7], values[8], values[9] };
            vertex.uv0 = { values[10], values[11] };
            vertex.tangent = { values[12], values[13], values[14], values[15] };
            vertex.uv1 = { values[16], values[17] };
        }
    }

    void readGltfIndices(std::span<const std::byte> geometry, const GltfGeometryRange& range,
        std::vector<uint32_t>& indices) {
        checkRange(geometry, range.indexOffset, range.indexCount, sizeof(uint32_t));
        indices.resize(static_cast<size_t>(range.indexCount));
        if (!indices.empty())
            std::memcpy(indices.data(), geometry.data() + range.indexOffset,
                indices.size() * sizeof(uint32_t));
    }

} // namespace Iridium
