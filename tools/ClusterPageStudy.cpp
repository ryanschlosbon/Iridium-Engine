// M8b.3 (ADR-0021): measurements for the paged cluster format, taken from an
// existing cooked model and its cluster children. Nothing here feeds
// production; it packs the cooked DAG into candidate pages and reports sizes.
//
//   IridiumClusterPageStudy <model artifact> [--decode-speed]
//
// Vertex ownership: "cluster" gives every cluster its own contiguous
// vertices (no indirection); "group" stores each group's unique vertices
// once, with a 16-bit reference per cluster vertex.
// Vertex formats: 72 bytes (today's Vertex), the 36-byte layout of ADR-0020
// (fp32 position and uv0, packed normal, tangent, colour and uv1), and a
// 40-byte variant of it that keeps uv1 at fp32.

#include "assets/cooker/CookedArtifact.h"
#include "assets/model/ModelClusterProduct.h"
#include "assets/model/ModelProduct.h"

#include <meshoptimizer.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numeric>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace {

    using namespace Iridium;
    using Json = nlohmann::ordered_json;

    constexpr uint64_t kRecordBytes = 96;
    constexpr uint64_t kNodeBytes = 48;
    constexpr uint64_t kGroupBytes = 16;
    constexpr uint64_t kPageEntryBytes = 16;
    constexpr uint64_t kPageSizes[]{ 32u << 10, 64u << 10, 128u << 10, 256u << 10 };
    constexpr uint64_t kStrides[]{ 72, 40, 36 };

    std::vector<std::byte> readFile(const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        if (!input) throw std::runtime_error("Could not open cooked artifact.");
        const std::streamsize size = input.tellg();
        input.seekg(0, std::ios::beg);
        std::vector<std::byte> bytes(static_cast<size_t>(size));
        if (size != 0 && !input.read(reinterpret_cast<char*>(bytes.data()), size))
            throw std::runtime_error("Could not read cooked artifact.");
        return bytes;
    }

    uint16_t toHalf(float value) {
        uint32_t bits;
        std::memcpy(&bits, &value, 4);
        const uint32_t sign = (bits >> 16) & 0x8000u;
        const int32_t exponent = int32_t((bits >> 23) & 0xffu) - 127 + 15;
        const uint32_t mantissa = bits & 0x7fffffu;
        if (exponent <= 0) return static_cast<uint16_t>(sign);
        if (exponent >= 31) return static_cast<uint16_t>(sign | 0x7c00u);
        return static_cast<uint16_t>(sign | (uint32_t(exponent) << 10) | (mantissa >> 13));
    }

    uint32_t octahedral(const float* n, bool fifteen, bool negative) {
        const float sum = std::abs(n[0]) + std::abs(n[1]) + std::abs(n[2]);
        float x = sum > 0.0f ? n[0] / sum : 0.0f;
        float y = sum > 0.0f ? n[1] / sum : 0.0f;
        if (n[2] < 0.0f) {
            const float ox = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
            const float oy = (1.0f - std::abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
            x = ox;
            y = oy;
        }
        const uint32_t px = uint32_t(int32_t(std::lround(x * 32767.0f)) & 0xffff);
        uint32_t py = uint32_t(int32_t(std::lround(y * (fifteen ? 16383.0f : 32767.0f))));
        py &= fifteen ? 0x7fffu : 0xffffu;
        return px | (py << 16) | (fifteen && negative ? 0x80000000u : 0u);
    }

    void encodeCompact(const CookedModelVertex& v, uint32_t* out) {
        std::memcpy(out, v.position.data(), 12);
        out[3] = octahedral(v.normal.data(), false, false);
        out[4] = octahedral(v.tangent.data(), true, v.tangent[3] < 0.0f);
        std::memcpy(out + 5, v.texCoord0.data(), 8);
        uint32_t colour = 0;
        for (int c = 0; c < 4; ++c) {
            colour |= uint32_t(std::lround(std::clamp(v.color[c], 0.0f, 1.0f) * 255.0f))
                << (c * 8);
        }
        out[7] = colour;
        out[8] = uint32_t(toHalf(v.texCoord1[0])) | (uint32_t(toHalf(v.texCoord1[1])) << 16);
    }

    // The 40-byte variant keeps uv1 at fp32.
    void encodeCompact40(const CookedModelVertex& v, uint32_t* out) {
        encodeCompact(v, out);
        std::memcpy(out + 8, v.texCoord1.data(), 8);
    }

    struct Packing {
        uint64_t pages = 0, bytes = 0, oversizeGroups = 0, maxGroupBytes = 0;
        uint64_t singlePagePrimitives = 0, firstPageBytes = 0;
    };

    struct Codec {
        uint64_t rawVertexBytes = 0, encodedVertexBytes = 0;
        uint64_t rawIndexBytes = 0, encodedIndexBytes = 0;
        uint64_t rawRecordBytes = 0, encodedRecordBytes = 0;
        double decodeSeconds = 0.0;
    };

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: IridiumClusterPageStudy <model artifact> [--decode-speed]\n";
        return 1;
    }
    const bool decodeSpeed = argc > 2 && std::string_view(argv[2]) == "--decode-speed";
    try {
        const std::vector<std::byte> bytes = readFile(argv[1]);
        const CookedArtifactReadResult artifact = readCookedArtifact(bytes);
        if (!artifact.valid()) throw std::runtime_error("Artifact validation failed.");
        const std::optional<DirectoryArtifactResolver> children =
            siblingArtifactResolver(argv[1], artifact.artifact->cookKey);
        const CookedModelReadResult model = readCookedModelProduct(*artifact.artifact,
            children ? &*children : nullptr);
        if (!model.valid()) throw std::runtime_error("Model validation failed.");

        uint64_t primitives = 0, clusters = 0, groups = 0, nodes = 0, triangles = 0;
        uint64_t sharedVertices = 0, clusterVertices = 0, groupVertices = 0;
        uint64_t level0ClusterVertices = 0, level0Triangles = 0, todayClusterBytes = 0;
        std::vector<uint64_t> groupClusterHistogram(65, 0);
        // [pageSize][stride][ownership]
        Packing packing[std::size(kPageSizes)][std::size(kStrides)][2]{};
        Codec codec[std::size(kStrides)]{};

        std::vector<uint32_t> stamp;
        std::vector<unsigned char> raw, encoded, decoded;
        for (const CookedModelClusterReference& reference : model.data->clusterReferences) {
            std::vector<CookDiagnostic> diagnostics;
            const CookedModelPrimitive& source =
                model.data->manifest.primitives[reference.primitiveIndex];
            const std::optional<ModelClusterDag> dag = resolveModelClusterDag(
                reference, source, children ? &*children : nullptr, diagnostics);
            if (!dag) throw std::runtime_error("Cluster child failed validation.");
            const CookedModelVertex* vertices =
                model.data->vertices.data() + source.firstVertex;
            ++primitives;
            clusters += dag->clusters.size();
            groups += dag->groups.size();
            nodes += dag->nodes.size();
            sharedVertices += source.vertexCount;
            todayClusterBytes += 32u + dag->clusters.size() * kRecordBytes +
                dag->vertexRefs.size() * 4u + dag->localIndices.size() +
                dag->nodes.size() * kNodeBytes + dag->groups.size() * 8u;

            // Per group: clusters, per-cluster vertices, unique vertices, index bytes.
            struct GroupSize { uint64_t clusters, ownVertices, uniqueVertices, indexBytes; };
            std::vector<GroupSize> sizes(dag->groups.size());
            stamp.assign(static_cast<size_t>(source.vertexCount), 0xffffffffu);
            for (uint32_t g = 0; g < dag->groups.size(); ++g) {
                const ModelClusterGroup& group = dag->groups[g];
                GroupSize& size = sizes[g];
                size.clusters = group.clusterCount;
                ++groupClusterHistogram[std::min<uint32_t>(group.clusterCount, 64u)];
                for (uint32_t c = 0; c < group.clusterCount; ++c) {
                    const ModelCluster& cluster = dag->clusters[group.firstCluster + c];
                    size.ownVertices += cluster.vertexCount;
                    size.indexBytes += (cluster.triangleCount * 3u + 3u) & ~3u;
                    triangles += cluster.triangleCount;
                    if (group.depth == 0u) {
                        level0ClusterVertices += cluster.vertexCount;
                        level0Triangles += cluster.triangleCount;
                    }
                    for (uint32_t v = 0; v < cluster.vertexCount; ++v) {
                        uint32_t& mark = stamp[dag->vertexRefs[cluster.firstVertexRef + v]];
                        if (mark != g) {
                            mark = g;
                            ++size.uniqueVertices;
                        }
                    }
                }
                clusterVertices += size.ownVertices;
                groupVertices += size.uniqueVertices;
            }

            // Pages hold whole groups, coarsest level first, in build order
            // within a level (the builder sorts a level's groups spatially).
            std::vector<uint32_t> order(dag->groups.size());
            std::iota(order.begin(), order.end(), 0u);
            std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b) {
                return dag->groups[a].depth > dag->groups[b].depth;
            });
            for (size_t p = 0; p < std::size(kPageSizes); ++p) {
                for (size_t s = 0; s < std::size(kStrides); ++s) {
                    for (int ownership = 0; ownership < 2; ++ownership) {
                        Packing& pack = packing[p][s][ownership];
                        uint64_t fill = 0, pagesHere = 0, firstPage = 0;
                        for (const uint32_t g : order) {
                            const GroupSize& size = sizes[g];
                            const uint64_t groupBytes = size.clusters * kRecordBytes +
                                size.indexBytes + (ownership == 0
                                    ? size.ownVertices * kStrides[s]
                                    : size.uniqueVertices * kStrides[s] +
                                        ((size.ownVertices * 2u + 3u) & ~3ull));
                            pack.maxGroupBytes = std::max(pack.maxGroupBytes, groupBytes);
                            if (groupBytes > kPageSizes[p]) ++pack.oversizeGroups;
                            if (fill != 0 && fill + groupBytes > kPageSizes[p]) {
                                if (pagesHere == 0) firstPage = fill;
                                ++pagesHere;
                                fill = 0;
                            }
                            fill += groupBytes;
                            pack.bytes += groupBytes;
                        }
                        if (fill != 0) {
                            if (pagesHere == 0) firstPage = fill;
                            ++pagesHere;
                        }
                        pack.pages += pagesHere;
                        pack.firstPageBytes += firstPage;
                        if (pagesHere == 1) ++pack.singlePagePrimitives;
                    }
                }
            }

            // Lossless storage coding (meshoptimizer's vertex codec, already
            // linked) of per-cluster vertices, indices and records, in runs of
            // about 128 KiB as a page would hold.
            const auto encode = [&](size_t count, size_t stride, uint64_t& rawTotal,
                    uint64_t& encodedTotal, double* seconds) {
                if (count == 0) return;
                encoded.resize(meshopt_encodeVertexBufferBound(count, stride));
                const size_t size = meshopt_encodeVertexBuffer(encoded.data(),
                    encoded.size(), raw.data(), count, stride);
                rawTotal += count * stride;
                encodedTotal += size;
                if (seconds != nullptr) {
                    decoded.resize(count * stride);
                    const auto start = std::chrono::steady_clock::now();
                    if (meshopt_decodeVertexBuffer(decoded.data(), count, stride,
                            encoded.data(), size) != 0)
                        throw std::runtime_error("Vertex decode failed.");
                    *seconds += std::chrono::duration<double>(
                        std::chrono::steady_clock::now() - start).count();
                    if (std::memcmp(decoded.data(), raw.data(), count * stride) != 0)
                        throw std::runtime_error("Vertex codec is not lossless.");
                }
            };
            for (size_t s = 0; s < std::size(kStrides); ++s) {
                const size_t stride = kStrides[s];
                const size_t runVertices = (128u << 10) / stride;
                raw.clear();
                size_t count = 0;
                const auto flush = [&] {
                    encode(count, stride, codec[s].rawVertexBytes,
                        codec[s].encodedVertexBytes,
                        decodeSpeed ? &codec[s].decodeSeconds : nullptr);
                    raw.clear();
                    count = 0;
                };
                for (const uint32_t g : order) {
                    const ModelClusterGroup& group = dag->groups[g];
                    for (uint32_t c = 0; c < group.clusterCount; ++c) {
                        const ModelCluster& cluster = dag->clusters[group.firstCluster + c];
                        for (uint32_t v = 0; v < cluster.vertexCount; ++v) {
                            const CookedModelVertex& vertex =
                                vertices[dag->vertexRefs[cluster.firstVertexRef + v]];
                            const size_t at = raw.size();
                            raw.resize(at + stride);
                            if (stride == 72) std::memcpy(raw.data() + at, &vertex, 72);
                            else {
                                uint32_t words[10];
                                if (stride == 40) encodeCompact40(vertex, words);
                                else encodeCompact(vertex, words);
                                std::memcpy(raw.data() + at, words, stride);
                            }
                            ++count;
                        }
                    }
                    if (count >= runVertices) flush();
                }
                flush();
            }
            // Indices as four-byte triangles, records as they are today.
            raw.clear();
            for (const ModelCluster& cluster : dag->clusters) {
                for (uint32_t t = 0; t < cluster.triangleCount; ++t) {
                    for (uint32_t c = 0; c < 3u; ++c)
                        raw.push_back(dag->localIndices[cluster.firstLocalIndex + t * 3u + c]);
                    raw.push_back(0);
                }
            }
            for (size_t at = 0, total = raw.size() / 4u; at < total;) {
                const size_t run = std::min<size_t>(total - at, 16384);
                std::vector<unsigned char> part(raw.begin() + at * 4u,
                    raw.begin() + (at + run) * 4u);
                std::swap(part, raw);
                encode(run, 4, codec[0].rawIndexBytes, codec[0].encodedIndexBytes, nullptr);
                std::swap(part, raw);
                at += run;
            }
            raw.clear();
            for (const ModelCluster& cluster : dag->clusters) {
                float record[24]{};
                std::memcpy(record, cluster.bounds.center.data(), 12);
                record[3] = cluster.bounds.radius;
                const ModelClusterBounds& parent = dag->groups[cluster.group].simplified;
                std::memcpy(record + 8, parent.center.data(), 12);
                record[11] = parent.radius;
                record[17] = parent.error;
                if (cluster.refinedGroup != kNoModelClusterGroup) {
                    const ModelClusterBounds& refined =
                        dag->groups[cluster.refinedGroup].simplified;
                    std::memcpy(record + 4, refined.center.data(), 12);
                    record[7] = refined.radius;
                    record[16] = refined.error;
                }
                std::memcpy(record + 12, cluster.coneAxis.data(), 12);
                record[15] = cluster.coneCutoff;
                const size_t at = raw.size();
                raw.resize(at + kRecordBytes);
                std::memcpy(raw.data() + at, record, kRecordBytes);
            }
            for (size_t at = 0, total = raw.size() / kRecordBytes; at < total;) {
                const size_t run = std::min<size_t>(total - at, 1024);
                std::vector<unsigned char> part(raw.begin() + at * kRecordBytes,
                    raw.begin() + (at + run) * kRecordBytes);
                std::swap(part, raw);
                encode(run, kRecordBytes, codec[0].rawRecordBytes,
                    codec[0].encodedRecordBytes, nullptr);
                std::swap(part, raw);
                at += run;
            }
        }

        Json output{
            { "primitives", primitives }, { "clusters", clusters }, { "groups", groups },
            { "nodes", nodes }, { "trianglesAllLevels", triangles },
            { "level0Triangles", level0Triangles },
            { "sharedStreamVertices", sharedVertices },
            { "level0ClusterVertices", level0ClusterVertices },
            { "perClusterVertices", clusterVertices },
            { "perGroupUniqueVertices", groupVertices },
            { "today", {
                { "clusterStreamBytes", todayClusterBytes },
                { "vertexStreamBytes", sharedVertices * 72u },
            } },
            { "alwaysResidentIndexBytes", nodes * kNodeBytes + groups * kGroupBytes },
        };
        Json histogram = Json::object();
        for (size_t count = 0; count < groupClusterHistogram.size(); ++count) {
            if (groupClusterHistogram[count] != 0)
                histogram[std::to_string(count)] = groupClusterHistogram[count];
        }
        output["clustersPerGroup"] = std::move(histogram);
        output["packing"] = Json::array();
        for (size_t p = 0; p < std::size(kPageSizes); ++p) {
            for (size_t s = 0; s < std::size(kStrides); ++s) {
                for (int ownership = 0; ownership < 2; ++ownership) {
                    const Packing& pack = packing[p][s][ownership];
                    output["packing"].push_back({
                        { "pageKiB", kPageSizes[p] >> 10 }, { "vertexBytes", kStrides[s] },
                        { "ownership", ownership == 0 ? "cluster" : "group" },
                        { "payloadBytes", pack.bytes }, { "pages", pack.pages },
                        { "fill", pack.pages == 0 ? 0.0
                            : double(pack.bytes) / double(pack.pages * kPageSizes[p]) },
                        { "oversizeGroups", pack.oversizeGroups },
                        { "maxGroupBytes", pack.maxGroupBytes },
                        { "singlePagePrimitives", pack.singlePagePrimitives },
                        { "firstPageBytes", pack.firstPageBytes },
                        { "pageTableBytes", pack.pages * kPageEntryBytes },
                    });
                }
            }
        }
        output["storageCoding"] = Json::array();
        for (size_t s = 0; s < std::size(kStrides); ++s) {
            Json row{
                { "vertexBytes", kStrides[s] },
                { "rawVertexBytes", codec[s].rawVertexBytes },
                { "encodedVertexBytes", codec[s].encodedVertexBytes },
            };
            if (decodeSpeed && codec[s].decodeSeconds > 0.0) {
                row["decodeMiBPerSecondOneThread"] = double(codec[s].rawVertexBytes) /
                    (1024.0 * 1024.0) / codec[s].decodeSeconds;
            }
            output["storageCoding"].push_back(std::move(row));
        }
        output["indexCoding"] = { { "rawBytes", codec[0].rawIndexBytes },
            { "encodedBytes", codec[0].encodedIndexBytes } };
        output["recordCoding"] = { { "rawBytes", codec[0].rawRecordBytes },
            { "encodedBytes", codec[0].encodedRecordBytes } };
        std::cout << output.dump(2) << '\n';
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "Cluster page study failed: " << exception.what() << '\n';
        return 2;
    }
}
