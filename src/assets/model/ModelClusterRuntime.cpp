#include "assets/model/ModelClusterRuntime.h"

#include "assets/model/ModelClusterProduct.h"
#include "renderer/rhi/GeometryClusters.h"

#include <algorithm>
#include <cfloat>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace Iridium {

    namespace {

        void copySphere(float* destination, const ModelClusterBounds& bounds) {
            destination[0] = bounds.center[0];
            destination[1] = bounds.center[1];
            destination[2] = bounds.center[2];
            destination[3] = bounds.radius;
        }

        // Nodes on the longest root-to-leaf path (the traversal steps a
        // selection needs); the roots are nodes [0, levelCount).
        uint32_t hierarchyDepth(const ModelClusterDag& dag) {
            std::vector<uint32_t> depth(dag.nodes.size(), 0u);
            std::vector<uint32_t> stack;
            uint32_t deepest = 0;
            for (uint32_t root = 0; root < dag.levelCount && root < dag.nodes.size(); ++root) {
                depth[root] = 1u;
                stack.push_back(root);
            }
            while (!stack.empty()) {
                const uint32_t index = stack.back();
                stack.pop_back();
                deepest = (std::max)(deepest, depth[index]);
                const ModelClusterNode& node = dag.nodes[index];
                if (node.group != kNoModelClusterGroup) continue;
                for (uint32_t child = 0; child < node.childCount; ++child) {
                    const uint32_t childIndex = node.firstChild + child;
                    // A malformed hierarchy reports no depth (0: unknown).
                    if (childIndex >= dag.nodes.size() || depth[childIndex] != 0u) return 0u;
                    depth[childIndex] = depth[index] + 1u;
                    stack.push_back(childIndex);
                }
            }
            return deepest;
        }

    } // namespace

    namespace {

        uint64_t alignPage(uint64_t value) {
            return (value + GeometryClusterPageAlignment - 1u) &
                ~uint64_t{ GeometryClusterPageAlignment - 1u };
        }

        // Header, nodes, groups, each cluster's page and room for the page
        // table; returns the blob's offset in the stream and its header.
        uint64_t appendIndex(std::vector<std::byte>& stream, uint32_t levelCount,
            std::span<const ModelClusterGroup> groups,
            std::span<const ModelClusterNode> nodes,
            std::span<const ModelClusterPage> pages, uint32_t clusterCount,
            uint64_t pageBytes, GeometryClusterHeader& header) {
            header = {};
            header.clusterCount = clusterCount;
            header.nodeCount = static_cast<uint32_t>(nodes.size());
            header.levelCount = levelCount;
            uint64_t size = sizeof(GeometryClusterHeader);
            header.nodeOffset = static_cast<uint32_t>(size);
            size += nodes.size() * sizeof(GeometryClusterNode);
            header.groupOffset = static_cast<uint32_t>(size);
            size += groups.size() * sizeof(GeometryClusterGroup);
            header.clusterPageOffset = static_cast<uint32_t>(size);
            size += uint64_t{ clusterCount } * sizeof(uint32_t);
            header.pageTableOffset = static_cast<uint32_t>(size);
            size = alignPage(size + pages.size() * sizeof(GeometryClusterPageEntry));
            // Shaders address a primitive's cluster data with 32-bit offsets.
            if (size + pageBytes > std::numeric_limits<uint32_t>::max()) {
                throw std::length_error("Cluster data of one primitive exceeds 4 GiB.");
            }
            const uint64_t offset = stream.size();
            stream.resize(static_cast<size_t>(offset + size + pageBytes));
            std::byte* const base = stream.data() + offset;
            std::memcpy(base, &header, sizeof(header));
            for (size_t index = 0; index < nodes.size(); ++index) {
                const ModelClusterNode& source = nodes[index];
                GeometryClusterNode node;
                copySphere(node.sphere, source.bounds);
                node.error = source.bounds.error >= FLT_MAX
                    ? GeometryClusterRootError : source.bounds.error;
                node.group = source.group;
                node.firstChild = source.firstChild;
                node.childCount = source.childCount;
                node.cullSphere[0] = source.cullCenter[0];
                node.cullSphere[1] = source.cullCenter[1];
                node.cullSphere[2] = source.cullCenter[2];
                node.cullSphere[3] = source.cullRadius;
                std::memcpy(base + header.nodeOffset + index * sizeof(node), &node,
                    sizeof(node));
            }
            for (size_t index = 0; index < groups.size(); ++index) {
                const GeometryClusterGroup group{ groups[index].firstCluster,
                    groups[index].clusterCount };
                std::memcpy(base + header.groupOffset + index * sizeof(group), &group,
                    sizeof(group));
            }
            for (uint32_t pageIndex = 0; pageIndex < pages.size(); ++pageIndex) {
                const ModelClusterPage& page = pages[pageIndex];
                const GeometryClusterPageEntry entry{ 0u, page.firstCluster, 0u, 0u };
                std::memcpy(base + header.pageTableOffset + pageIndex * sizeof(entry),
                    &entry, sizeof(entry));
                for (uint32_t item = 0; item < page.clusterCount; ++item) {
                    std::memcpy(base + header.clusterPageOffset +
                        (page.firstCluster + item) * sizeof(uint32_t), &pageIndex,
                        sizeof(uint32_t));
                }
            }
            return offset;
        }

        // One page as the GPU holds it. `clusters`, `vertices` and
        // `localIndices` are the page's own (clusters keep the DAG's offsets).
        void writePage(std::byte* pageBase, std::span<const ModelClusterGroup> groups,
            std::span<const uint32_t> groupPages, const ModelClusterPage& page,
            const ModelCluster* clusters, const GeometryClusterVertex* vertices,
            const uint8_t* localIndices) {
            const uint32_t indexBase =
                page.clusterCount * static_cast<uint32_t>(sizeof(GeometryClusterRecord));
            const uint32_t vertexBase = indexBase + ((page.localIndexCount + 3u) & ~3u);
            for (uint32_t item = 0; item < page.clusterCount; ++item) {
                const ModelCluster& cluster = clusters[item];
                const ModelClusterGroup& group = groups[cluster.group];
                GeometryClusterRecord record;
                copySphere(record.boundsSphere, cluster.bounds);
                if (cluster.refinedGroup == kNoModelClusterGroup) {
                    copySphere(record.refinedSphere, cluster.bounds);
                    record.refinedError = 0.0f;
                } else {
                    const ModelClusterBounds& refined = groups[cluster.refinedGroup].simplified;
                    copySphere(record.refinedSphere, refined);
                    record.refinedError = refined.error;
                    record.refinedPage = groupPages[cluster.refinedGroup];
                }
                copySphere(record.parentSphere, group.simplified);
                record.parentError = group.simplified.error >= FLT_MAX
                    ? GeometryClusterRootError : group.simplified.error;
                record.coneAxisCutoff[0] = cluster.coneAxis[0];
                record.coneAxisCutoff[1] = cluster.coneAxis[1];
                record.coneAxisCutoff[2] = cluster.coneAxis[2];
                record.coneAxisCutoff[3] = cluster.coneCutoff;
                record.vertexWord = (vertexBase + (cluster.firstVertex - page.firstVertex) *
                    static_cast<uint32_t>(sizeof(GeometryClusterVertex))) / 4u;
                record.localIndexByte = indexBase +
                    (cluster.firstLocalIndex - page.firstLocalIndex);
                record.counts = cluster.triangleCount | (cluster.vertexCount << 8u);
                record.level = group.depth;
                std::memcpy(pageBase + item * sizeof(record), &record, sizeof(record));
            }
            std::memcpy(pageBase + indexBase, localIndices, page.localIndexCount);
            std::memcpy(pageBase + vertexBase, vertices,
                size_t{ page.vertexCount } * sizeof(GeometryClusterVertex));
        }

    } // namespace

    std::vector<uint32_t> modelClusterGroupPages(std::span<const ModelClusterPage> pages,
        size_t groupCount) {
        std::vector<uint32_t> groupPages(groupCount, 0u);
        for (uint32_t index = 0; index < pages.size(); ++index) {
            for (uint32_t item = 0; item < pages[index].groupCount; ++item)
                groupPages[pages[index].firstGroup + item] = index;
        }
        return groupPages;
    }

    uint64_t appendGeometryClusterBlob(std::vector<std::byte>& stream,
        const ModelClusterDag& dag, uint32_t residentPages) {
        residentPages = (std::max)(residentPages, 1u);
        // Resident pages are packed one after another after the index;
        // offset 0 marks an absent page.
        uint64_t pageBytes = 0;
        for (size_t index = 0; index < dag.pages.size() && index < residentPages; ++index) {
            const ModelClusterPage& page = dag.pages[index];
            pageBytes += alignPage(modelClusterPageGpuBytes(page.clusterCount,
                page.localIndexCount, page.vertexCount));
        }
        GeometryClusterHeader header;
        const uint64_t offset = appendIndex(stream, dag.levelCount, dag.groups, dag.nodes,
            dag.pages, static_cast<uint32_t>(dag.clusters.size()), pageBytes, header);
        std::byte* const base = stream.data() + offset;
        const std::vector<uint32_t> groupPages =
            modelClusterGroupPages(dag.pages, dag.groups.size());
        uint64_t pageOffset = alignPage(header.pageTableOffset +
            dag.pages.size() * sizeof(GeometryClusterPageEntry));
        for (uint32_t pageIndex = 0; pageIndex < dag.pages.size() &&
                pageIndex < residentPages; ++pageIndex) {
            const ModelClusterPage& page = dag.pages[pageIndex];
            const GeometryClusterPageEntry entry{
                static_cast<uint32_t>(pageOffset / GeometryClusterPageAlignment),
                page.firstCluster, 0u, 0u };
            std::memcpy(base + header.pageTableOffset + pageIndex * sizeof(entry), &entry,
                sizeof(entry));
            writePage(base + pageOffset, dag.groups, groupPages, page,
                dag.clusters.data() + page.firstCluster,
                dag.vertices.data() + page.firstVertex,
                dag.localIndices.data() + page.firstLocalIndex);
            pageOffset += alignPage(modelClusterPageGpuBytes(page.clusterCount,
                page.localIndexCount, page.vertexCount));
        }
        return offset;
    }

    uint64_t appendGeometryClusterIndexBlob(std::vector<std::byte>& stream,
        const ModelClusterIndex& index, uint32_t& pageTableOffset) {
        GeometryClusterHeader header;
        const uint64_t offset = appendIndex(stream, index.levelCount, index.groups,
            index.nodes, index.pages, index.clusterCount, 0u, header);
        pageTableOffset = header.pageTableOffset;
        return offset;
    }

    void buildGeometryClusterPage(const ModelClusterStreamSource& source, uint32_t page,
        const ModelClusterPageData& data, std::vector<std::byte>& bytes) {
        const ModelClusterPage& layout = source.index.pages[page];
        bytes.assign(static_cast<size_t>(alignPage(modelClusterPageGpuBytes(
            layout.clusterCount, layout.localIndexCount, layout.vertexCount))), std::byte{});
        writePage(bytes.data(), source.index.groups, source.groupPages, layout,
            data.clusters.data(), data.vertices.data(), data.localIndices.data());
    }

    bool applyModelClusterFallbacks(CookedModelProductData& data) {
        if (!data.clusterRuntime) return false;
        const std::vector<CookedModelPrimitive>& primitives = data.manifest.primitives;
        // Primitives in a LOD chain keep the chain (handled below).
        std::vector<uint8_t> chained(primitives.size(), 0u);
        for (const CookedModelLodChain& chain : data.lodChains) {
            if (chain.basePrimitiveIndex < chained.size()) chained[chain.basePrimitiveIndex] = 1u;
            for (const CookedModelLodLevel& level : chain.levels) {
                if (level.primitiveIndex < chained.size()) chained[level.primitiveIndex] = 1u;
            }
        }
        std::vector<const ModelClusterIndex*> fallback(primitives.size(), nullptr);
        bool any = false;
        for (const CookedModelClusterRuntime::Range& range : data.clusterRuntime->ranges) {
            if (!range.stream || range.stream->index.fallbackIndices.empty() ||
                range.primitiveIndex >= primitives.size() ||
                chained[range.primitiveIndex] != 0u ||
                primitives[range.primitiveIndex].lodSection != kNoModelSection) {
                continue;
            }
            fallback[range.primitiveIndex] = &range.stream->index;
            any = true;
        }
        // M8b.5: a streamed primitive with a LOD chain starts the chain at
        // its first level within the fallback's triangle budget: the base and
        // the finer levels draw that level's mesh, and the meshes they had
        // are dropped with everything else no primitive names any more.
        for (const CookedModelLodChain& chain : data.lodChains) {
            if (chain.levels.size() < 2u || chain.basePrimitiveIndex >= primitives.size())
                continue;
            const bool streamed = std::ranges::any_of(data.clusterRuntime->ranges,
                [&](const CookedModelClusterRuntime::Range& range) {
                    return range.stream && range.primitiveIndex == chain.basePrimitiveIndex;
                });
            if (!streamed) continue;
            const uint64_t budget = (std::max)(
                uint64_t{ kModelClusterFallbackMinTriangles } * 3u,
                primitives[chain.basePrimitiveIndex].indexCount / 64u);
            size_t first = chain.levels.size() - 1u;
            for (size_t level = 1; level < chain.levels.size(); ++level) {
                if (chain.levels[level].primitiveIndex < primitives.size() &&
                    primitives[chain.levels[level].primitiveIndex].indexCount <= budget) {
                    first = level;
                    break;
                }
            }
            if (chain.levels[first].primitiveIndex >= primitives.size()) continue;
            const CookedModelPrimitive source = primitives[chain.levels[first].primitiveIndex];
            for (size_t level = 0; level < first; ++level) {
                if (chain.levels[level].primitiveIndex >= primitives.size()) continue;
                CookedModelPrimitive& primitive =
                    data.manifest.primitives[chain.levels[level].primitiveIndex];
                primitive.firstVertex = source.firstVertex;
                primitive.vertexCount = source.vertexCount;
                primitive.firstIndex = source.firstIndex;
                primitive.indexCount = source.indexCount;
            }
            any = true;
        }
        if (!any) return false;

        // The vertex and index ranges the other primitives still use, merged.
        struct Interval { uint64_t first, end, moved; };
        const auto merged = [&](bool vertices) {
            std::vector<Interval> intervals;
            for (size_t index = 0; index < primitives.size(); ++index) {
                if (fallback[index] != nullptr) continue;
                const CookedModelPrimitive& primitive = primitives[index];
                const uint64_t first = vertices ? primitive.firstVertex : primitive.firstIndex;
                const uint64_t count = vertices ? primitive.vertexCount : primitive.indexCount;
                if (count != 0) intervals.push_back({ first, first + count, 0u });
            }
            std::ranges::sort(intervals, {}, &Interval::first);
            std::vector<Interval> result;
            for (const Interval& interval : intervals) {
                if (!result.empty() && interval.first <= result.back().end) {
                    result.back().end = (std::max)(result.back().end, interval.end);
                } else {
                    result.push_back(interval);
                }
            }
            uint64_t next = 0;
            for (Interval& interval : result) {
                interval.moved = next;
                next += interval.end - interval.first;
            }
            return result;
        };
        const std::vector<Interval> vertexIntervals = merged(true);
        const std::vector<Interval> indexIntervals = merged(false);
        const auto moved = [](const std::vector<Interval>& intervals, uint64_t value) {
            auto found = std::ranges::upper_bound(intervals, value, {}, &Interval::first);
            if (found == intervals.begin()) return value;
            --found;
            return value - found->first + found->moved;
        };

        std::vector<CookedModelVertex> vertices;
        std::vector<uint32_t> indices;
        for (const Interval& interval : vertexIntervals) {
            vertices.insert(vertices.end(),
                data.vertices.begin() + static_cast<ptrdiff_t>(interval.first),
                data.vertices.begin() + static_cast<ptrdiff_t>(interval.end));
        }
        for (const Interval& interval : indexIntervals) {
            for (uint64_t item = interval.first; item < interval.end; ++item) {
                indices.push_back(static_cast<uint32_t>(
                    moved(vertexIntervals, data.indices[static_cast<size_t>(item)])));
            }
        }
        for (size_t index = 0; index < primitives.size(); ++index) {
            CookedModelPrimitive& primitive = data.manifest.primitives[index];
            if (fallback[index] == nullptr) {
                primitive.firstVertex = moved(vertexIntervals, primitive.firstVertex);
                primitive.firstIndex = moved(indexIntervals, primitive.firstIndex);
                continue;
            }
            const ModelClusterIndex& source = *fallback[index];
            primitive.firstVertex = vertices.size();
            primitive.vertexCount = source.fallbackVertices.size();
            primitive.firstIndex = indices.size();
            primitive.indexCount = source.fallbackIndices.size();
            vertices.insert(vertices.end(), source.fallbackVertices.begin(),
                source.fallbackVertices.end());
            for (const uint32_t corner : source.fallbackIndices) {
                indices.push_back(static_cast<uint32_t>(primitive.firstVertex + corner));
            }
        }
        if (vertices.size() > std::numeric_limits<uint32_t>::max()) return false;
        data.vertices = std::move(vertices);
        data.indices = std::move(indices);
        data.manifest.vertexCount = data.vertices.size();
        data.manifest.indexCount = data.indices.size();
        return true;
    }

    std::shared_ptr<const CookedModelClusterRuntime> loadModelClusterRuntime(
        const CookedModelProductData& data, const CookedArtifactResolver* resolver,
        bool streamPages) {
        if (data.clusterReferences.empty() || resolver == nullptr) return nullptr;
        auto runtime = std::make_shared<CookedModelClusterRuntime>();
        if (!streamPages) {
            uint64_t reserve = 0;
            for (const CookedModelClusterReference& reference : data.clusterReferences) {
                reserve += sizeof(GeometryClusterHeader) + 16u +
                    uint64_t{ reference.nodeCount } * sizeof(GeometryClusterNode) +
                    uint64_t{ reference.groupCount } * sizeof(GeometryClusterGroup) +
                    uint64_t{ reference.clusterCount } *
                        (sizeof(GeometryClusterRecord) + sizeof(uint32_t)) +
                    uint64_t{ reference.pageCount } *
                        (sizeof(GeometryClusterPageEntry) + 20u) +
                    uint64_t{ reference.vertexCount } * sizeof(GeometryClusterVertex) +
                    reference.localIndexCount;
            }
            runtime->blob.reserve(static_cast<size_t>(reserve));
        }
        size_t unavailable = 0;
        for (const CookedModelClusterReference& reference : data.clusterReferences) {
            std::vector<CookDiagnostic> diagnostics;
            const CookedModelPrimitive& primitive =
                data.manifest.primitives[reference.primitiveIndex];
            if (streamPages) {
                // Only the index is resident; the streamer brings the pages.
                // A child on disk is read in ranges: its index now, its pages
                // as they are wanted.
                auto source = std::make_shared<ModelClusterStreamSource>();
                std::optional<ModelClusterIndex> index;
                if (std::optional<ModelClusterFileSource> file =
                        openModelClusterFile(reference, resolver)) {
                    source->path = std::move(file->path);
                    source->payloadOffset = file->payloadOffset;
                    index = std::move(file->index);
                } else if (std::optional<std::vector<std::byte>> section =
                        resolveModelClusterSection(reference, primitive, resolver,
                            diagnostics)) {
                    index = readModelClusterIndex(*section);
                    source->section = std::move(*section);
                }
                if (!index || index->clusterCount != reference.clusterCount ||
                    index->pages.size() != reference.pageCount) {
                    ++unavailable;
                    continue;
                }
                source->groupPages =
                    modelClusterGroupPages(index->pages, index->groups.size());
                source->index = std::move(*index);
                ModelClusterDag hierarchy;
                hierarchy.levelCount = source->index.levelCount;
                hierarchy.nodes = source->index.nodes;
                uint32_t pageTableOffset = 0;
                const uint64_t offset = appendGeometryClusterIndexBlob(runtime->blob,
                    source->index, pageTableOffset);
                runtime->ranges.push_back({ reference.primitiveIndex, offset,
                    source->index.clusterCount, hierarchyDepth(hierarchy),
                    pageTableOffset, std::move(source) });
                continue;
            }
            const std::optional<ModelClusterDag> dag = resolveModelClusterDag(reference,
                primitive, resolver, diagnostics);
            if (!dag) {
                ++unavailable;
                continue;
            }
            const uint64_t offset = appendGeometryClusterBlob(runtime->blob, *dag);
            runtime->ranges.push_back({ reference.primitiveIndex, offset,
                static_cast<uint32_t>(dag->clusters.size()), hierarchyDepth(*dag) });
            GeometryClusterHeader header;
            std::memcpy(&header, runtime->blob.data() + offset, sizeof(header));
            runtime->ranges.back().pageTableOffset = header.pageTableOffset;
        }
        // M8b.1: a child that is missing or was cooked for another cluster
        // format leaves its primitive on the indexed path; say so.
        if (unavailable != 0) {
            std::cerr << "Cluster data of " << unavailable << " of "
                << data.clusterReferences.size() << " primitives is missing or was cooked "
                "for another cluster format (expected schema "
                << kCookedModelClusterSchemaVersion << "); they draw through the indexed "
                "path until the model is cooked again." << std::endl;
        }
        if (runtime->ranges.empty()) return nullptr;
        return runtime;
    }

} // namespace Iridium
