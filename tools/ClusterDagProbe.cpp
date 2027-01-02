// M8 harness tool: builds the cluster DAG for a single-primitive glTF (uint32
// indices, float POSITION, optional float NORMAL, one external .bin) and prints
// its size, shape and build time. Used to check the builder at scan scale
// without a full cook. Not a general glTF reader.
//
//   IridiumClusterDagProbe <model.gltf> [--max-triangles 64] [--sloppy 0|1]
//       [--sloppy-factor 2]
#include "assets/model/ModelClusterBuilder.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

    using Json = nlohmann::json;

    std::vector<char> readFile(const std::filesystem::path& path) {
        std::ifstream stream(path, std::ios::binary | std::ios::ate);
        if (!stream) throw std::runtime_error("Could not open " + path.string());
        std::vector<char> bytes(static_cast<size_t>(stream.tellg()));
        stream.seekg(0);
        stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        return bytes;
    }

    struct View {
        const char* data = nullptr;
        size_t count = 0;
        size_t stride = 0;
    };

    View accessorView(const Json& document, const std::vector<char>& buffer,
        size_t accessorIndex, int componentType, const char* type, size_t elementSize) {
        const Json& accessor = document.at("accessors").at(accessorIndex);
        if (accessor.at("componentType").get<int>() != componentType ||
            accessor.at("type").get<std::string>() != type) {
            throw std::runtime_error("Unsupported accessor layout.");
        }
        const Json& view = document.at("bufferViews").at(
            accessor.at("bufferView").get<size_t>());
        const size_t offset = view.value("byteOffset", size_t{ 0 }) +
            accessor.value("byteOffset", size_t{ 0 });
        const size_t stride = view.value("byteStride", elementSize);
        const size_t count = accessor.at("count").get<size_t>();
        if (count != 0 && offset + (count - 1) * stride + elementSize > buffer.size()) {
            throw std::runtime_error("Accessor exceeds the buffer.");
        }
        return { buffer.data() + offset, count, stride };
    }

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "usage: IridiumClusterDagProbe <model.gltf> [--max-triangles N]\n";
            return 2;
        }
        Iridium::ModelClusterBuildSettings settings;
        for (int argument = 2; argument + 1 < argc; argument += 2) {
            if (std::strcmp(argv[argument], "--max-triangles") == 0) {
                settings.maxTriangles = static_cast<uint32_t>(std::stoul(argv[argument + 1]));
                settings.maxVertices = settings.maxTriangles;
            }
            if (std::strcmp(argv[argument], "--sloppy") == 0)
                settings.sloppyFallback = static_cast<uint32_t>(std::stoul(argv[argument + 1]));
            if (std::strcmp(argv[argument], "--preserve-folds") == 0)
                settings.preserveFolds = static_cast<uint32_t>(std::stoul(argv[argument + 1]));
            if (std::strcmp(argv[argument], "--sloppy-factor") == 0)
                settings.sloppyErrorFactor = std::stof(argv[argument + 1]);
        }
        const std::filesystem::path path = argv[1];
        const std::vector<char> text = readFile(path);
        const Json document = Json::parse(text.begin(), text.end());
        const std::vector<char> buffer = readFile(path.parent_path() /
            document.at("buffers").at(0).at("uri").get<std::string>());
        const Json& primitive = document.at("meshes").at(0).at("primitives").at(0);
        const View indices = accessorView(document, buffer,
            primitive.at("indices").get<size_t>(), 5125, "SCALAR", 4);
        const Json& attributes = primitive.at("attributes");
        const View positions = accessorView(document, buffer,
            attributes.at("POSITION").get<size_t>(), 5126, "VEC3", 12);
        View normals;
        if (attributes.contains("NORMAL")) {
            normals = accessorView(document, buffer,
                attributes.at("NORMAL").get<size_t>(), 5126, "VEC3", 12);
        }

        std::vector<Iridium::CookedModelVertex> vertices(positions.count);
        for (size_t item = 0; item < positions.count; ++item) {
            std::memcpy(vertices[item].position.data(),
                positions.data + item * positions.stride, 12);
            if (normals.data) {
                std::memcpy(vertices[item].normal.data(),
                    normals.data + item * normals.stride, 12);
            }
        }
        std::vector<uint32_t> triangleIndices(indices.count);
        for (size_t item = 0; item < indices.count; ++item) {
            std::memcpy(&triangleIndices[item], indices.data + item * indices.stride, 4);
        }

        const auto started = std::chrono::steady_clock::now();
        const Iridium::ModelClusterDag dag =
            Iridium::buildModelClusterDag(vertices, triangleIndices, settings);
        const double seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - started).count();

        std::vector<size_t> levelClusters(dag.levelCount), levelTriangles(dag.levelCount);
        size_t triangles = 0;
        for (const Iridium::ModelCluster& cluster : dag.clusters) {
            const uint32_t depth = dag.groups[cluster.group].depth;
            ++levelClusters[depth];
            levelTriangles[depth] += cluster.triangleCount;
            triangles += cluster.triangleCount;
        }
        const size_t bytes = dag.clusters.size() * sizeof(Iridium::ModelCluster) +
            dag.groups.size() * sizeof(Iridium::ModelClusterGroup) +
            dag.nodes.size() * sizeof(Iridium::ModelClusterNode) +
            dag.vertices.size() * sizeof(Iridium::GeometryClusterVertex) +
            dag.localIndices.size();
        std::cout << "source: " << triangleIndices.size() / 3 << " triangles, "
            << vertices.size() << " vertices\n"
            << "build: " << seconds << " s\n"
            << "dag: " << dag.clusters.size() << " clusters, " << dag.groups.size()
            << " groups, " << dag.nodes.size() << " nodes, " << dag.levelCount
            << " levels, " << triangles << " triangles in all levels, "
            << static_cast<double>(bytes) / (1024.0 * 1024.0) << " MiB in "
            << dag.pages.size() << " pages\n";
        for (uint32_t level = 0; level < dag.levelCount; ++level) {
            std::cout << "  level " << level << ": " << levelClusters[level]
                << " clusters, " << levelTriangles[level] << " triangles\n";
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
}
