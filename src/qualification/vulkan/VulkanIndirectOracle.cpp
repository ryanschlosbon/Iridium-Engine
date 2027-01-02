#include "qualification/vulkan/VulkanIndirectOracle.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <stdexcept>
#include <tuple>

namespace Iridium {

    namespace {
        [[nodiscard]] size_t shadowViewIndex(VulkanIndirectOracleView view) {
            switch (view) {
            case VulkanIndirectOracleView::DirectionalShadow: return 0u;
            case VulkanIndirectOracleView::SpotShadow: return 1u;
            case VulkanIndirectOracleView::PointShadow: return 2u;
            case VulkanIndirectOracleView::ReflectionProbe: return 3u;
            default:
                throw std::invalid_argument(
                    "Indirect oracle view is not a shadow/probe consumer");
            }
        }

        [[nodiscard]] bool commandLess(const GpuSceneIndexedIndirectCommand& left,
            const GpuSceneIndexedIndirectCommand& right) noexcept {
            return std::tie(left.firstInstance, left.indexCount,
                left.firstIndex, left.vertexOffset, left.instanceCount) <
                std::tie(right.firstInstance, right.indexCount,
                    right.firstIndex, right.vertexOffset, right.instanceCount);
        }

        [[nodiscard]] bool commandEqual(const GpuSceneIndexedIndirectCommand& left,
            const GpuSceneIndexedIndirectCommand& right) noexcept {
            return left.indexCount == right.indexCount &&
                left.instanceCount == right.instanceCount &&
                left.firstIndex == right.firstIndex &&
                left.vertexOffset == right.vertexOffset &&
                left.firstInstance == right.firstInstance;
        }
    }

    bool VulkanIndirectOracle::enabled(
        VulkanIndirectOracleView view) const noexcept {
        switch (view) {
        case VulkanIndirectOracleView::DirectionalShadow:
        case VulkanIndirectOracleView::SpotShadow:
        case VulkanIndirectOracleView::PointShadow:
            return config_.shadowIndirect;
        case VulkanIndirectOracleView::ReflectionProbe:
            return config_.shadowIndirect || config_.probeLod;
        case VulkanIndirectOracleView::OpaqueLod:
            return config_.gpuLod;
        case VulkanIndirectOracleView::DepthOcclusion:
            return config_.depthOcclusion;
        }
        return false;
    }

    VulkanIndirectOracle::ShadowSlot& VulkanIndirectOracle::shadowSlot(
        VulkanIndirectOracleView view, uint32_t slot) {
        if (slot >= FramesInFlight)
            throw std::out_of_range("Indirect oracle frame slot");
        return shadow_[shadowViewIndex(view)][slot];
    }

    void VulkanIndirectOracle::beginShadowWork(VulkanIndirectOracleView view,
        uint32_t slot, size_t countRegionCount) {
        ShadowSlot& work = shadowSlot(view, slot);
        work.begun = true;
        work.expectedCounts.assign(countRegionCount, 0u);
        work.expectedCommands.assign(countRegionCount, {});
    }

    void VulkanIndirectOracle::expectShadowCommand(VulkanIndirectOracleView view,
        uint32_t slot, size_t countIndex,
        const GpuSceneIndexedIndirectCommand& command) {
        ShadowSlot& work = shadowSlot(view, slot);
        if (!work.begun || countIndex >= work.expectedCounts.size()) return;
        ++work.expectedCounts[countIndex];
        work.expectedCommands[countIndex].push_back(command);
    }

    VulkanIndirectOracleResult VulkanIndirectOracle::verifyShadowWork(
        VulkanIndirectOracleView view, uint32_t slot,
        const VulkanIndirectReadback& readback) {
        ShadowSlot& work = shadowSlot(view, slot);
        VulkanIndirectOracleResult result{};
        if (!work.begun) return result;
        result.validated = true;
        const auto baseIndexCount = [&](uint32_t primitiveIndex) {
            if (primitiveIndex >= readback.primitives.size()) return 0u;
            const uint32_t geometryIndex =
                readback.primitives[primitiveIndex].binding.y;
            return geometryIndex < readback.geometries.size()
                ? readback.geometries[geometryIndex].draw.y : 0u;
        };
        std::vector<GpuSceneIndexedIndirectCommand> actualCommands;
        for (size_t index = 0; index < readback.countCapacities.size(); ++index) {
            const uint32_t capacity = readback.countCapacities[index];
            const uint32_t deviceCount = readback.counts != nullptr
                ? readback.counts[index] : 0u;
            const uint32_t submitted = (std::min)(deviceCount, capacity);
            const uint32_t commandOffset = index < readback.commandOffsets.size()
                ? readback.commandOffsets[index] : 0u;
            actualCommands.clear();
            actualCommands.reserve(submitted);
            for (uint32_t commandIndex = 0u;
                    readback.commands != nullptr && commandIndex < submitted;
                    ++commandIndex)
                actualCommands.push_back(
                    readback.commands[commandOffset + commandIndex]);
            const uint32_t expectedCount = index < work.expectedCounts.size()
                ? work.expectedCounts[index] : 0u;
            result.oracleCommands += expectedCount;
            result.mismatchedBins += submitted != expectedCount ? 1u : 0u;
            auto sortedExpected = index < work.expectedCommands.size()
                ? work.expectedCommands[index]
                : std::vector<GpuSceneIndexedIndirectCommand>{};
            for (const GpuSceneIndexedIndirectCommand& command : sortedExpected) {
                result.oracleTriangles += command.indexCount / 3u;
                result.oracleReducedCommands += command.indexCount <
                    baseIndexCount(command.firstInstance) ? 1u : 0u;
            }
            std::ranges::sort(actualCommands, commandLess);
            std::ranges::sort(sortedExpected, commandLess);
            result.mismatchedCommandRegions += !std::ranges::equal(
                actualCommands, sortedExpected, commandEqual) ? 1u : 0u;
        }
        work.begun = false;
        work.expectedCommands.clear();
        return result;
    }

    void VulkanIndirectOracle::beginOpaqueWork(uint32_t slot,
        uint32_t primitiveCount, uint32_t candidateCount, bool lod,
        bool occlusion) {
        if (slot >= FramesInFlight)
            throw std::out_of_range("Indirect oracle frame slot");
        OpaqueSlot& work = opaque_[slot];
        work.lod = lod;
        work.occlusion = occlusion;
        if (lod) {
            work.expectedCommandsByPrimitive.assign(primitiveCount, {});
            work.seenPrimitives.assign(primitiveCount, 0u);
        }
        else {
            work.expectedCommandsByPrimitive.clear();
            work.seenPrimitives.clear();
        }
        work.baseTriangles = work.oracleTriangles = work.oracleReducedCommands = 0u;
        work.historyValid = work.historyReset = work.historyChanged = 0u;
        work.deviceTriangles = work.mismatchedCommands = 0u;
        work.candidateCount = candidateCount;
        work.projectedCandidateIndices.clear();
        work.projectionRejected = 0u;
        if (occlusion)
            work.cpuVisibleCandidates.assign(candidateCount, 0u);
        else
            work.cpuVisibleCandidates.clear();
        work.cpuProjectedCandidates.clear();
        work.cpuOccludedCandidates.clear();
    }

    void VulkanIndirectOracle::expectOpaqueVisibleCandidate(uint32_t slot,
        uint32_t candidateIndex) {
        OpaqueSlot& work = opaque_.at(slot);
        if (candidateIndex < work.cpuVisibleCandidates.size())
            work.cpuVisibleCandidates[candidateIndex] = 1u;
    }

    void VulkanIndirectOracle::expectOpaqueOcclusionQuery(uint32_t slot,
        uint32_t candidateIndex) {
        opaque_.at(slot).projectedCandidateIndices.push_back(candidateIndex);
    }

    void VulkanIndirectOracle::expectOpaqueProjectionRejected(uint32_t slot) {
        ++opaque_.at(slot).projectionRejected;
    }

    void VulkanIndirectOracle::expectOpaqueLod(uint32_t slot,
        uint32_t primitiveIndex, const VulkanOpaqueLodExpectation& expectation) {
        OpaqueSlot& work = opaque_.at(slot);
        if (primitiveIndex >= work.expectedCommandsByPrimitive.size())
            throw std::out_of_range("GPU LOD oracle primitive index");
        work.expectedCommandsByPrimitive[primitiveIndex] = expectation.command;
        work.baseTriangles += expectation.baseTriangles;
        work.oracleTriangles += expectation.oracleTriangles;
        work.oracleReducedCommands += expectation.reduced ? 1u : 0u;
        work.historyValid += expectation.historyValid ? 1u : 0u;
        work.historyReset += expectation.historyValid ? 0u : 1u;
        work.historyChanged += expectation.historyChanged ? 1u : 0u;
    }

    void VulkanIndirectOracle::verifyOpaqueLodCommands(uint32_t slot,
        const uint32_t* counts, std::span<const uint32_t> binCapacities,
        const GpuSceneIndexedIndirectCommand* commands) {
        OpaqueSlot& work = opaque_.at(slot);
        if (!work.lod || work.expectedCommandsByPrimitive.empty()) return;
        const uint32_t commandCapacity = std::accumulate(
            binCapacities.begin(), binCapacities.end(), 0u);
        work.commandReadback.resize(commandCapacity);
        // One contiguous readback avoids repeatedly touching uncached mapped
        // memory during field-by-field oracle/duplicate checks.
        std::memcpy(work.commandReadback.data(), commands,
            commandCapacity * sizeof(GpuSceneIndexedIndirectCommand));
        uint32_t commandBase = 0u;
        for (size_t bin = 0; bin < binCapacities.size(); ++bin) {
            const uint32_t capacity = binCapacities[bin];
            const uint32_t deviceCount = counts != nullptr ? counts[bin] : 0u;
            const uint32_t submittedCount = (std::min)(deviceCount, capacity);
            for (uint32_t offset = 0; offset < submittedCount; ++offset) {
                const auto& command = work.commandReadback[commandBase + offset];
                work.deviceTriangles += command.indexCount / 3u;
                if (command.firstInstance >=
                        work.expectedCommandsByPrimitive.size()) {
                    ++work.mismatchedCommands;
                    continue;
                }
                const auto& expected =
                    work.expectedCommandsByPrimitive[command.firstInstance];
                work.mismatchedCommands +=
                    work.seenPrimitives[command.firstInstance] != 0 ||
                    std::memcmp(&command, &expected, sizeof(command)) != 0
                    ? 1u : 0u;
                work.seenPrimitives[command.firstInstance] = 1u;
            }
            commandBase += capacity;
        }
    }

    VulkanOcclusionQueryVerdict VulkanIndirectOracle::verifyOcclusionQueries(
        uint32_t slot, const DepthPyramidDeviceResult* results) {
        OpaqueSlot& work = opaque_.at(slot);
        VulkanOcclusionQueryVerdict verdict{};
        if (!work.occlusion) return verdict;
        verdict.queryCount = static_cast<uint32_t>(
            work.projectedCandidateIndices.size());
        verdict.projectionRejected = work.projectionRejected;
        verdict.active = verdict.queryCount != 0u ||
            verdict.projectionRejected != 0u;
        work.cpuProjectedCandidates.assign(work.candidateCount, 0u);
        work.cpuOccludedCandidates.assign(work.candidateCount, 0u);
        if (verdict.queryCount == 0u) return verdict;
        if (results == nullptr) {
            verdict.invalidResults = verdict.queryCount;
            return verdict;
        }
        for (uint32_t index = 0; index < verdict.queryCount; ++index) {
            const auto& result = results[index];
            const bool valid =
                result.abiVersion == DepthPyramidAbiVersion &&
                result.mipLevel < 32u && result.sampledTexels >= 1u &&
                result.sampledTexels <= 4u && result.tested == 1u &&
                result.occluded <= 1u &&
                std::isfinite(result.farthestOccluderDepth) &&
                result.farthestOccluderDepth >= 0.0f &&
                result.farthestOccluderDepth <= 1.0f;
            if (!valid) {
                ++verdict.invalidResults;
                continue;
            }
            ++verdict.tested;
            verdict.wouldReject += result.occluded;
            const uint32_t candidateIndex = work.projectedCandidateIndices[index];
            if (candidateIndex >= work.cpuProjectedCandidates.size()) {
                ++verdict.invalidResults;
                continue;
            }
            work.cpuProjectedCandidates[candidateIndex] = 1u;
            work.cpuOccludedCandidates[candidateIndex] =
                static_cast<uint8_t>(result.occluded);
        }
        return verdict;
    }

    bool VulkanIndirectOracle::opaqueCandidateCpuVisible(uint32_t slot,
        uint32_t candidateIndex) const noexcept {
        if (slot >= FramesInFlight) return false;
        const OpaqueSlot& work = opaque_[slot];
        return candidateIndex < work.cpuVisibleCandidates.size() &&
            work.cpuVisibleCandidates[candidateIndex] != 0u;
    }

    bool VulkanIndirectOracle::unsafeGpuSceneOcclusion(uint32_t slot,
        uint32_t candidateIndex) const noexcept {
        if (!opaqueCandidateCpuVisible(slot, candidateIndex)) return false;
        const OpaqueSlot& work = opaque_[slot];
        const bool projected = candidateIndex < work.cpuProjectedCandidates.size() &&
            work.cpuProjectedCandidates[candidateIndex] != 0u;
        const bool occluded = candidateIndex < work.cpuOccludedCandidates.size() &&
            work.cpuOccludedCandidates[candidateIndex] != 0u;
        return !projected || !occluded;
    }

    bool VulkanIndirectOracle::rejectOpaqueLodPrimitive(uint32_t slot,
        uint32_t primitiveIndex) {
        OpaqueSlot& work = opaque_.at(slot);
        if (!work.lod || work.expectedCommandsByPrimitive.empty()) return true;
        if (primitiveIndex >= work.expectedCommandsByPrimitive.size())
            return false;
        work.expectedCommandsByPrimitive[primitiveIndex].instanceCount = 0u;
        return true;
    }

    VulkanOpaqueLodVerdict VulkanIndirectOracle::finishOpaqueLod(uint32_t slot) {
        OpaqueSlot& work = opaque_.at(slot);
        VulkanOpaqueLodVerdict verdict{};
        verdict.active = work.lod && !work.expectedCommandsByPrimitive.empty();
        if (!verdict.active) return verdict;
        for (size_t primitive = 0;
                primitive < work.expectedCommandsByPrimitive.size(); ++primitive)
            if (work.expectedCommandsByPrimitive[primitive].instanceCount != 0 &&
                work.seenPrimitives[primitive] == 0)
                ++work.mismatchedCommands;
        verdict.deviceTriangles = work.deviceTriangles;
        verdict.mismatchedCommands = work.mismatchedCommands;
        verdict.baseTriangles = work.baseTriangles;
        verdict.oracleTriangles = work.oracleTriangles;
        verdict.oracleReducedCommands = work.oracleReducedCommands;
        verdict.historyValid = work.historyValid;
        verdict.historyReset = work.historyReset;
        verdict.historyChanged = work.historyChanged;
        return verdict;
    }

    void VulkanIndirectOracle::destroyDeviceResources() noexcept {
        for (auto& view : shadow_)
            for (ShadowSlot& work : view) work = {};
        opaque_ = {};
    }

} // namespace Iridium
