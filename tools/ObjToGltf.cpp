// IridiumObjToGltf (M8.1): converts a Wavefront OBJ triangle or polygon mesh to a
// glTF 2.0 file with one binary buffer, so dense scans distributed as OBJ can go
// through the engine's glTF importer. Fixture tooling only; no third-party code.
//
//   IridiumObjToGltf <input.obj> <output.gltf> [--base-color-texture <uri>]
//                    [--scale <factor>] [--name <mesh name>] [--recompute-normals]
//                    [--ignore-texture-coordinates]
//
// Reads positions, optional normals and texture coordinates, and faces of any
// arity (fan-triangulated); groups, objects and materials are merged into one
// primitive. Vertices are welded on their (position, uv, normal) index triple.
// Without normals in the file, or with --recompute-normals (for exports that
// write a separate normal per face corner, which would unweld every triangle),
// area-weighted normals are computed per position. --ignore-texture-coordinates
// drops per-corner atlas coordinates the same way, leaving a position-welded mesh.
// OBJ's V coordinate is flipped to glTF's. Output is deterministic.
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace {

    struct Vec3 { float x = 0, y = 0, z = 0; };
    struct Vec2 { float u = 0, v = 0; };

    std::vector<char> readAll(const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        if (!input) throw std::runtime_error("Could not open " + path.string());
        const std::streamsize size = input.tellg();
        input.seekg(0);
        std::vector<char> bytes(static_cast<size_t>(size));
        constexpr std::streamsize chunk = 256ll * 1024 * 1024;
        for (std::streamsize offset = 0; offset < size; offset += chunk) {
            if (!input.read(bytes.data() + offset, std::min(chunk, size - offset))) {
                throw std::runtime_error("Could not read " + path.string());
            }
        }
        return bytes;
    }

    void skipSpace(const char*& p, const char* end) {
        while (p < end && (*p == ' ' || *p == '\t')) ++p;
    }

    bool readFloat(const char*& p, const char* end, float& value) {
        skipSpace(p, end);
        if (p < end && *p == '+') ++p;
        const auto result = std::from_chars(p, end, value);
        if (result.ec != std::errc{}) return false;
        p = result.ptr;
        return true;
    }

    bool readInt(const char*& p, const char* end, int64_t& value) {
        const auto result = std::from_chars(p, end, value);
        if (result.ec != std::errc{}) return false;
        p = result.ptr;
        return true;
    }

    // Open-addressing table from an index triple to a welded vertex index.
    class VertexTable {
    public:
        explicit VertexTable(size_t expected) {
            size_t capacity = 1024;
            while (capacity < expected * 2) capacity *= 2;
            keys_.assign(capacity, Key{});
            values_.assign(capacity, UINT32_MAX);
        }

        // Returns the existing index, or stores and returns next.
        uint32_t findOrInsert(uint32_t position, uint32_t uv, uint32_t normal,
            uint32_t next, bool& inserted) {
            if ((count_ + 1) * 2 > keys_.size()) grow();
            const Key key{ position, uv, normal };
            size_t slot = hash(key) & (keys_.size() - 1);
            while (values_[slot] != UINT32_MAX) {
                if (keys_[slot] == key) { inserted = false; return values_[slot]; }
                slot = (slot + 1) & (keys_.size() - 1);
            }
            keys_[slot] = key;
            values_[slot] = next;
            ++count_;
            inserted = true;
            return next;
        }

    private:
        struct Key {
            uint32_t position = 0, uv = 0, normal = 0;
            bool operator==(const Key&) const = default;
        };

        static size_t hash(const Key& key) {
            uint64_t h = key.position * 0x9E3779B97F4A7C15ull;
            h ^= (key.uv + 0x7F4A7C15ull) * 0xC2B2AE3D27D4EB4Full + (h << 6) + (h >> 2);
            h ^= (key.normal + 0x165667B1ull) * 0xFF51AFD7ED558CCDull + (h << 6) + (h >> 2);
            return static_cast<size_t>(h ^ (h >> 29));
        }

        void grow() {
            std::vector<Key> oldKeys = std::move(keys_);
            std::vector<uint32_t> oldValues = std::move(values_);
            keys_.assign(oldKeys.size() * 2, Key{});
            values_.assign(oldValues.size() * 2, UINT32_MAX);
            for (size_t i = 0; i < oldKeys.size(); ++i) {
                if (oldValues[i] == UINT32_MAX) continue;
                size_t slot = hash(oldKeys[i]) & (keys_.size() - 1);
                while (values_[slot] != UINT32_MAX) slot = (slot + 1) & (keys_.size() - 1);
                keys_[slot] = oldKeys[i];
                values_[slot] = oldValues[i];
            }
        }

        std::vector<Key> keys_;
        std::vector<uint32_t> values_;
        size_t count_ = 0;
    };

    constexpr uint32_t kNone = UINT32_MAX;

    uint32_t resolveIndex(int64_t index, size_t count, const char* what) {
        const int64_t resolved = index > 0 ? index - 1
            : static_cast<int64_t>(count) + index;
        if (index == 0 || resolved < 0 || resolved >= static_cast<int64_t>(count)) {
            throw std::runtime_error(std::string("Face references a missing ") + what + ".");
        }
        return static_cast<uint32_t>(resolved);
    }

    template <typename T>
    void appendBytes(std::ofstream& output, const std::vector<T>& values, uint64_t& offset) {
        const uint64_t size = values.size() * sizeof(T);
        constexpr uint64_t chunk = 256ull * 1024 * 1024;
        const char* data = reinterpret_cast<const char*>(values.data());
        for (uint64_t written = 0; written < size; written += chunk) {
            output.write(data + written,
                static_cast<std::streamsize>(std::min(chunk, size - written)));
        }
        offset += size;
        static constexpr char padding[4] = {};
        if (offset % 4 != 0) {
            const uint64_t pad = 4 - offset % 4;
            output.write(padding, static_cast<std::streamsize>(pad));
            offset += pad;
        }
    }

    int run(int argc, char** argv) {
        if (argc < 3) {
            std::cerr << "Usage: IridiumObjToGltf <input.obj> <output.gltf> "
                "[--base-color-texture <uri>] [--scale <factor>] [--name <mesh name>] "
                "[--recompute-normals] [--ignore-texture-coordinates]\n";
            return 1;
        }
        const std::filesystem::path inputPath = argv[1];
        const std::filesystem::path outputPath = argv[2];
        std::string texture;
        std::string name = inputPath.stem().string();
        float scale = 1.0f;
        bool recomputeNormals = false;
        bool ignoreUvs = false;
        for (int i = 3; i < argc; ++i) {
            const std::string_view option = argv[i];
            if (option == "--recompute-normals") { recomputeNormals = true; continue; }
            if (option == "--ignore-texture-coordinates") { ignoreUvs = true; continue; }
            if (i + 1 >= argc) throw std::runtime_error("Missing value for " + std::string(option));
            if (option == "--base-color-texture") texture = argv[++i];
            else if (option == "--scale") scale = std::stof(argv[++i]);
            else if (option == "--name") name = argv[++i];
            else throw std::runtime_error("Unknown option " + std::string(option));
        }

        const std::vector<char> text = readAll(inputPath);
        const char* p = text.data();
        const char* const end = p + text.size();

        std::vector<Vec3> positions, normals;
        std::vector<Vec2> uvs;
        // Face corners as index triples, three per triangle.
        std::vector<std::array<uint32_t, 3>> corners;
        positions.reserve(text.size() / 80);
        corners.reserve(text.size() / 30);
        std::vector<std::array<uint32_t, 3>> polygon;
        uint64_t line = 0;
        while (p < end) {
            ++line;
            const char* lineEnd = static_cast<const char*>(
                std::memchr(p, '\n', static_cast<size_t>(end - p)));
            if (!lineEnd) lineEnd = end;
            const char* q = p;
            p = lineEnd < end ? lineEnd + 1 : end;
            skipSpace(q, lineEnd);
            if (q + 1 >= lineEnd) continue;
            if (q[0] == 'v' && (q[1] == ' ' || q[1] == '\t')) {
                ++q;
                Vec3 v;
                if (!readFloat(q, lineEnd, v.x) || !readFloat(q, lineEnd, v.y) ||
                    !readFloat(q, lineEnd, v.z)) {
                    throw std::runtime_error("Malformed vertex on line " + std::to_string(line));
                }
                positions.push_back({ v.x * scale, v.y * scale, v.z * scale });
            }
            else if (q[0] == 'v' && q[1] == 'n') {
                q += 2;
                Vec3 n;
                if (!readFloat(q, lineEnd, n.x) || !readFloat(q, lineEnd, n.y) ||
                    !readFloat(q, lineEnd, n.z)) {
                    throw std::runtime_error("Malformed normal on line " + std::to_string(line));
                }
                normals.push_back(n);
            }
            else if (q[0] == 'v' && q[1] == 't') {
                q += 2;
                Vec2 t;
                if (!readFloat(q, lineEnd, t.u) || !readFloat(q, lineEnd, t.v)) {
                    throw std::runtime_error("Malformed texture coordinate on line " + std::to_string(line));
                }
                uvs.push_back({ t.u, 1.0f - t.v });
            }
            else if (q[0] == 'f' && (q[1] == ' ' || q[1] == '\t')) {
                ++q;
                polygon.clear();
                for (;;) {
                    skipSpace(q, lineEnd);
                    if (q >= lineEnd || *q == '\r' || *q == '#') break;
                    std::array<uint32_t, 3> corner{ kNone, kNone, kNone };
                    int64_t index = 0;
                    if (!readInt(q, lineEnd, index)) {
                        throw std::runtime_error("Malformed face on line " + std::to_string(line));
                    }
                    corner[0] = resolveIndex(index, positions.size(), "position");
                    if (q < lineEnd && *q == '/') {
                        ++q;
                        if (q < lineEnd && *q != '/' && readInt(q, lineEnd, index)) {
                            corner[1] = resolveIndex(index, uvs.size(), "texture coordinate");
                        }
                        if (q < lineEnd && *q == '/') {
                            ++q;
                            if (readInt(q, lineEnd, index)) {
                                corner[2] = resolveIndex(index, normals.size(), "normal");
                            }
                        }
                    }
                    polygon.push_back(corner);
                }
                if (polygon.size() < 3) {
                    throw std::runtime_error("Face with fewer than three corners on line " + std::to_string(line));
                }
                for (size_t i = 1; i + 1 < polygon.size(); ++i) {
                    corners.push_back(polygon[0]);
                    corners.push_back(polygon[i]);
                    corners.push_back(polygon[i + 1]);
                }
            }
        }
        if (corners.empty()) throw std::runtime_error("The OBJ file has no faces.");

        const bool hasUv = !ignoreUvs && std::ranges::all_of(corners,
            [](const auto& corner) { return corner[1] != kNone; });
        const bool hasNormal = !recomputeNormals && std::ranges::all_of(corners,
            [](const auto& corner) { return corner[2] != kNone; });

        // Without file normals: area-weighted, per position index.
        std::vector<Vec3> computed;
        if (!hasNormal) {
            computed.assign(positions.size(), Vec3{});
            for (size_t i = 0; i < corners.size(); i += 3) {
                const Vec3& a = positions[corners[i][0]];
                const Vec3& b = positions[corners[i + 1][0]];
                const Vec3& c = positions[corners[i + 2][0]];
                const double ux = double(b.x) - a.x, uy = double(b.y) - a.y, uz = double(b.z) - a.z;
                const double vx = double(c.x) - a.x, vy = double(c.y) - a.y, vz = double(c.z) - a.z;
                const Vec3 n{ float(uy * vz - uz * vy), float(uz * vx - ux * vz), float(ux * vy - uy * vx) };
                for (size_t k = 0; k < 3; ++k) {
                    Vec3& sum = computed[corners[i + k][0]];
                    sum.x += n.x; sum.y += n.y; sum.z += n.z;
                }
            }
        }

        std::vector<Vec3> outPositions, outNormals;
        std::vector<Vec2> outUvs;
        std::vector<uint32_t> indices;
        indices.reserve(corners.size());
        VertexTable table(positions.size() + positions.size() / 4);
        for (const auto& corner : corners) {
            bool inserted = false;
            const uint32_t next = static_cast<uint32_t>(outPositions.size());
            const uint32_t index = table.findOrInsert(corner[0],
                hasUv ? corner[1] : 0u, hasNormal ? corner[2] : 0u, next, inserted);
            if (inserted) {
                if (outPositions.size() >= UINT32_MAX - 1) {
                    throw std::runtime_error("The mesh has too many vertices for 32-bit indices.");
                }
                outPositions.push_back(positions[corner[0]]);
                Vec3 n = hasNormal ? normals[corner[2]] : computed[corner[0]];
                const double length = std::sqrt(double(n.x) * n.x + double(n.y) * n.y + double(n.z) * n.z);
                if (length > 0.0 && std::isfinite(length)) {
                    n = { float(n.x / length), float(n.y / length), float(n.z / length) };
                }
                else n = { 0.0f, 1.0f, 0.0f };
                outNormals.push_back(n);
                if (hasUv) outUvs.push_back(uvs[corner[1]]);
            }
            indices.push_back(index);
        }

        Vec3 minimum = outPositions.front(), maximum = outPositions.front();
        for (const Vec3& v : outPositions) {
            minimum = { std::min(minimum.x, v.x), std::min(minimum.y, v.y), std::min(minimum.z, v.z) };
            maximum = { std::max(maximum.x, v.x), std::max(maximum.y, v.y), std::max(maximum.z, v.z) };
        }

        std::filesystem::path binPath = outputPath;
        binPath.replace_extension(".bin");
        nlohmann::ordered_json views = nlohmann::ordered_json::array();
        nlohmann::ordered_json accessors = nlohmann::ordered_json::array();
        uint64_t offset = 0;
        {
            std::ofstream bin(binPath, std::ios::binary | std::ios::trunc);
            if (!bin) throw std::runtime_error("Could not write " + binPath.string());
            const auto addView = [&](uint64_t size, int target) {
                views.push_back({ { "buffer", 0 }, { "byteOffset", offset },
                    { "byteLength", size }, { "target", target } });
            };
            addView(indices.size() * 4ull, 34963);
            appendBytes(bin, indices, offset);
            accessors.push_back({ { "bufferView", 0 }, { "componentType", 5125 },
                { "count", indices.size() }, { "type", "SCALAR" } });
            addView(outPositions.size() * 12ull, 34962);
            appendBytes(bin, outPositions, offset);
            accessors.push_back({ { "bufferView", 1 }, { "componentType", 5126 },
                { "count", outPositions.size() }, { "type", "VEC3" },
                { "min", { minimum.x, minimum.y, minimum.z } },
                { "max", { maximum.x, maximum.y, maximum.z } } });
            addView(outNormals.size() * 12ull, 34962);
            appendBytes(bin, outNormals, offset);
            accessors.push_back({ { "bufferView", 2 }, { "componentType", 5126 },
                { "count", outNormals.size() }, { "type", "VEC3" } });
            if (hasUv) {
                addView(outUvs.size() * 8ull, 34962);
                appendBytes(bin, outUvs, offset);
                accessors.push_back({ { "bufferView", 3 }, { "componentType", 5126 },
                    { "count", outUvs.size() }, { "type", "VEC2" } });
            }
            if (!bin) throw std::runtime_error("Could not write " + binPath.string());
        }

        nlohmann::ordered_json attributes{ { "POSITION", 1 }, { "NORMAL", 2 } };
        if (hasUv) attributes["TEXCOORD_0"] = 3;
        nlohmann::ordered_json material{
            { "name", name },
            { "pbrMetallicRoughness", {
                { "baseColorFactor", { 0.8, 0.8, 0.8, 1.0 } },
                { "metallicFactor", 0.0 }, { "roughnessFactor", 0.7 } } },
        };
        nlohmann::ordered_json document{
            { "asset", { { "version", "2.0" }, { "generator", "IridiumObjToGltf" } } },
            { "scene", 0 },
            { "scenes", { { { "nodes", { 0 } } } } },
            { "nodes", { { { "name", name }, { "mesh", 0 } } } },
            { "meshes", { { { "name", name }, { "primitives", { {
                { "attributes", attributes }, { "indices", 0 }, { "material", 0 },
                { "mode", 4 } } } } } } },
        };
        if (!texture.empty() && hasUv) {
            material["pbrMetallicRoughness"]["baseColorFactor"] = { 1.0, 1.0, 1.0, 1.0 };
            material["pbrMetallicRoughness"]["baseColorTexture"] = { { "index", 0 } };
            document["textures"] = nlohmann::ordered_json::array(
                { nlohmann::ordered_json{ { "source", 0 } } });
            document["images"] = nlohmann::ordered_json::array(
                { nlohmann::ordered_json{ { "uri", texture } } });
        }
        document["materials"] = nlohmann::ordered_json::array({ material });
        document["accessors"] = accessors;
        document["bufferViews"] = views;
        document["buffers"] = nlohmann::ordered_json::array({ nlohmann::ordered_json{
            { "uri", binPath.filename().string() }, { "byteLength", offset } } });
        {
            std::ofstream gltf(outputPath, std::ios::binary | std::ios::trunc);
            gltf << document.dump(2) << '\n';
            if (!gltf) throw std::runtime_error("Could not write " + outputPath.string());
        }

        std::cout << nlohmann::ordered_json{
            { "status", "converted" },
            { "output", outputPath.generic_string() },
            { "sourcePositions", positions.size() },
            { "vertices", outPositions.size() },
            { "triangles", indices.size() / 3 },
            { "normals", hasNormal ? "file" : "computed" },
            { "textureCoordinates", hasUv },
            { "boundsMin", { minimum.x, minimum.y, minimum.z } },
            { "boundsMax", { maximum.x, maximum.y, maximum.z } },
            { "binaryBytes", offset },
        }.dump(2) << '\n';
        return 0;
    }

} // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    }
    catch (const std::exception& exception) {
        std::cerr << "OBJ conversion failed: " << exception.what() << '\n';
        return 3;
    }
}
