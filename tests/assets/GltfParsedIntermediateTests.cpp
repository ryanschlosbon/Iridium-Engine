// M7.9.1a: the binary parsed glTF intermediate. The primitive fingerprint text
// must stay byte-identical to the schema 2 form (nlohmann::ordered_json dump of
// the fingerprint record), and the container must round-trip vertex and index
// arrays exactly and reject malformed input.
#include "assets/model/GltfParsedIntermediate.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

    using namespace Iridium;
    using Json = nlohmann::ordered_json;

    int failures = 0;
#define CHECK(condition)                                                              \
    do {                                                                              \
        if (!(condition)) {                                                           \
            std::cerr << "check failed: " #condition " (" << __FILE__ << ":" << __LINE__ \
                      << ")\n";                                                       \
            ++failures;                                                               \
        }                                                                             \
    } while (false)

    Json vec(const float* values, int count) {
        Json array = Json::array();
        for (int index = 0; index < count; ++index) array.push_back(values[index]);
        return array;
    }

    // The schema 2 construction, verbatim in shape: primitive record, then the
    // fingerprint record derived from it.
    std::string referenceText(uint32_t attributeMask, const std::vector<uint32_t>& indices,
        uint32_t topology, const Json& transform, const std::vector<GltfWorkingVertex>& vertices,
        const std::string& materialHash) {
        Json vertexJson = Json::array();
        for (const GltfWorkingVertex& vertex : vertices) {
            vertexJson.push_back({
                { "color", vec(&vertex.color.x, 4) },
                { "normal", vec(&vertex.normal.x, 3) },
                { "position", vec(&vertex.pos.x, 3) },
                { "tangent", vec(&vertex.tangent.x, 4) },
                { "texcoord0", vec(&vertex.uv0.x, 2) },
                { "texcoord1", vec(&vertex.uv1.x, 2) },
            });
        }
        Json record{
            { "attribute_mask", attributeMask },
            { "indices", indices },
            { "material_index", 3 },
            { "source_mesh", 1 },
            { "source_node", 2 },
            { "source_primitive", 0 },
            { "topology", topology },
            { "transform", transform },
            { "vertices", std::move(vertexJson) },
        };
        record.erase("source_mesh");
        record.erase("source_node");
        record.erase("source_primitive");
        record["material_content_hash"] = materialHash;
        record.erase("material_index");
        return record.dump();
    }

    float randomFloat(std::mt19937& random) {
        // Mix ordinary values with edge cases the formatter must match.
        static const float specials[]{ 0.0f, -0.0f, 1.0f, -1.0f, 0.5f, 0.1f, 1.0e-7f,
            3.4028235e38f, -3.4028235e38f, 1.17549435e-38f, 1.4e-45f /* denormal */,
            123456.0f, 1.0e15f, 1.0e16f, 1.0e-5f, 1.0e-4f, 16777217.0f,
            std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() };
        std::uniform_int_distribution<int> pick(0, 9);
        if (pick(random) == 0) {
            std::uniform_int_distribution<size_t> special(0, std::size(specials) - 1);
            return specials[special(random)];
        }
        uint32_t bits = static_cast<uint32_t>(random());
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        if (pick(random) < 5) value = std::uniform_real_distribution<float>(-100.0f, 100.0f)(random);
        return value;
    }

    void testFingerprintMatchesSchema2Dump() {
        std::mt19937 random(91);
        for (int trial = 0; trial < 200; ++trial) {
            std::vector<GltfWorkingVertex> vertices(static_cast<size_t>(trial % 17));
            for (GltfWorkingVertex& vertex : vertices) {
                float* fields[]{ &vertex.pos.x, &vertex.color.x, &vertex.normal.x, &vertex.uv0.x,
                    &vertex.tangent.x, &vertex.uv1.x };
                const int sizes[]{ 3, 4, 3, 2, 4, 2 };
                for (int field = 0; field < 6; ++field)
                    for (int component = 0; component < sizes[field]; ++component)
                        fields[field][component] = randomFloat(random);
            }
            std::vector<uint32_t> indices(static_cast<size_t>((trial * 7) % 23));
            for (uint32_t& index : indices) index = static_cast<uint32_t>(random());
            Json transform = Json::array();
            for (int index = 0; index < 16; ++index) transform.push_back(randomFloat(random));
            const std::string hash = trial % 5 == 0 ? "default" : "ab\"c\\d" + std::to_string(trial);
            const uint32_t mask = static_cast<uint32_t>(random());
            const uint32_t topology = static_cast<uint32_t>(trial % 7);
            const std::string expected =
                referenceText(mask, indices, topology, transform, vertices, hash);
            const std::string actual = gltfPrimitiveFingerprintText(
                mask, indices, topology, transform.dump(), vertices, Json(hash).dump());
            CHECK(actual == expected);
            if (actual != expected) {
                std::cerr << "  expected: " << expected.substr(0, 400) << "\n  actual:   "
                          << actual.substr(0, 400) << '\n';
                return;
            }
        }
    }

    void testContainerRoundTrip() {
        std::vector<GltfWorkingVertex> first(5);
        for (size_t index = 0; index < first.size(); ++index) {
            first[index].pos = { float(index), -0.0f, 1.0e-30f };
            first[index].uv1 = { 0.25f, float(index) * 3.0f };
        }
        std::vector<GltfWorkingVertex> second(3);
        second[2].tangent = { 0.0f, 1.0f, 0.0f, -1.0f };
        const std::vector<uint32_t> firstIndices{ 0, 1, 2, 2, 3, 4 };
        const std::vector<uint32_t> secondIndices{};

        GltfGeometryBlockWriter writer;
        const GltfGeometryRange a = writer.append(first, firstIndices);
        const GltfGeometryRange b = writer.append(second, secondIndices);
        for (const size_t jsonLength : { 0u, 1u, 7u, 8u, 13u }) {
            const std::string json(jsonLength, 'x');
            const std::vector<std::byte> bytes = encodeGltfParsedDocument(3, json, writer.bytes());
            const GltfParsedDocumentView view = decodeGltfParsedDocument(bytes);
            CHECK(view.schema == 3);
            CHECK(view.json == json);
            std::vector<GltfWorkingVertex> vertices;
            std::vector<uint32_t> indices;
            readGltfVertices(view.geometry, a, vertices);
            readGltfIndices(view.geometry, a, indices);
            CHECK(vertices.size() == first.size() &&
                std::memcmp(vertices.data(), first.data(), sizeof(GltfWorkingVertex) * first.size()) == 0);
            CHECK(indices == firstIndices);
            readGltfVertices(view.geometry, b, vertices);
            readGltfIndices(view.geometry, b, indices);
            CHECK(vertices.size() == second.size() &&
                std::memcmp(vertices.data(), second.data(), sizeof(GltfWorkingVertex) * second.size()) == 0);
            CHECK(indices.empty());
        }
    }

    template <class Fn>
    bool throws(Fn&& fn) {
        try {
            fn();
        }
        catch (const std::runtime_error&) {
            return true;
        }
        return false;
    }

    void testRejectsMalformed() {
        GltfGeometryBlockWriter writer;
        std::vector<GltfWorkingVertex> vertices(2);
        vertices[1].normal.y = std::numeric_limits<float>::quiet_NaN();
        const GltfGeometryRange range = writer.append(vertices, std::vector<uint32_t>{ 0, 1 });
        const std::vector<std::byte> bytes = encodeGltfParsedDocument(3, "{}", writer.bytes());
        const GltfParsedDocumentView view = decodeGltfParsedDocument(bytes);
        std::vector<GltfWorkingVertex> read;
        std::vector<uint32_t> indices;
        CHECK(throws([&] { readGltfVertices(view.geometry, range, read); })); // NaN
        GltfGeometryRange past = range;
        past.indexCount = 3;
        CHECK(throws([&] { readGltfIndices(view.geometry, past, indices); }));
        GltfGeometryRange huge = range;
        huge.vertexCount = UINT64_MAX / 8;
        CHECK(throws([&] { readGltfVertices(view.geometry, huge, read); }));
        const std::string text = "{\"schema\":2}";
        CHECK(throws([&] { (void)decodeGltfParsedDocument(std::as_bytes(std::span(text))); }));
        std::vector<std::byte> truncated = bytes;
        truncated.resize(10);
        CHECK(throws([&] { (void)decodeGltfParsedDocument(truncated); }));
    }

} // namespace

int main() {
    testFingerprintMatchesSchema2Dump();
    testContainerRoundTrip();
    testRejectsMalformed();
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "GltfParsedIntermediateTests passed\n";
    return 0;
}
