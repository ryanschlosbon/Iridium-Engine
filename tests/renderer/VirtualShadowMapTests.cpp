#include "renderer/rhi/VirtualShadowMap.h"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>
#include <chrono>
#include <algorithm>

namespace {

    using namespace Iridium;

    #define CHECK(condition) do { if (!(condition)) { \
        std::cerr << "check failed: " #condition " at line " << __LINE__ \
            << '\n'; return false; } } while (false)

    SceneEntityUuid owner(uint32_t ordinal) {
        std::string text = "019fb73d-5a60-7000-8000-000000000000";
        text.back() = static_cast<char>('0' + ordinal);
        return *SceneEntityUuid::parse(text);
    }

    VirtualShadowPageAddress address(uint32_t ordinal, uint32_t x = 0) {
        return {
            .lightOwner = owner(ordinal),
            .projectionRevision = 7,
            .pageX = x,
        };
    }

    VirtualShadowPageRequest request(uint32_t ordinal, uint32_t x = 0,
        int32_t priority = 0, uint32_t receiverSamples = 1) {
        return {
            .address = address(ordinal, x),
            .staticCasterRevision = 11,
            .dynamicCasterRevision = 13,
            .receiverSamples = receiverSamples,
            .priority = priority,
        };
    }

    DirectionalVirtualShadowClipLevel clipLevel(uint8_t level,
        int32_t priority = 0) {
        return {
            .lightOwner = owner(1),
            .projectionRevision = 17,
            .staticCasterRevision = 23,
            .dynamicCasterRevision = 29,
            .virtualResolutionTexels = 1'024,
            .priority = priority,
            .level = level,
        };
    }

    const VirtualShadowPageMapping& mappingFor(
        const VirtualShadowPagePlan& plan,
        const VirtualShadowPageAddress& wanted) {
        for (const VirtualShadowPageMapping& mapping : plan.mappings)
            if (mapping.address == wanted) return mapping;
        throw std::runtime_error("mapping not found");
    }

    bool policyValidationFreezesBoundedPages() {
        CHECK(validateVirtualShadowPagePolicy({}).empty());
        VirtualShadowPagePolicy policy{};
        policy.pageSizeTexels = 96;
        CHECK(!validateVirtualShadowPagePolicy(policy).empty());
        policy.pageSizeTexels = 128;
        policy.borderTexels = 64;
        CHECK(!validateVirtualShadowPagePolicy(policy).empty());
        policy.borderTexels = 4;
        policy.maximumPhysicalPages = 2;
        policy.maximumPageUpdatesPerFrame = 3;
        CHECK(!validateVirtualShadowPagePolicy(policy).empty());
        return true;
    }

    bool receiverMarksDeduplicateAndCommitBeforeSampling() {
        VirtualShadowPagePolicy policy{};
        policy.maximumPhysicalPages = 4;
        policy.maximumPageUpdatesPerFrame = 2;
        auto first = request(1, 3, 2, 5);
        auto duplicate = first;
        duplicate.receiverSamples = 7;
        std::vector<VirtualShadowPageRequest> requests{ duplicate, first };
        VirtualShadowPagePlan plan = buildVirtualShadowPagePlan(
            policy, requests, {}, 20);
        CHECK(plan.uniqueRequests == 1);
        CHECK(plan.pagesAllocated == 1);
        CHECK(plan.pagesToRender == 1);
        CHECK(plan.cacheHits == 0);
        CHECK(plan.mappings.size() == 1);
        CHECK(plan.mappings[0].receiverSamples == 12);
        CHECK(plan.mappings[0].dynamicCasterRevision == 13);
        CHECK(plan.mappings[0].state ==
            VirtualShadowPageState::PendingRaster);
        CHECK(plan.nextResidency[0].validLayers ==
            VirtualShadowPageLayerNone);

        const uint32_t completed[] = { plan.mappings[0].physicalPage };
        commitVirtualShadowPageUpdates(plan, completed, 21);
        CHECK(plan.mappings[0].state ==
            VirtualShadowPageState::CachedSampleable);
        CHECK(plan.nextResidency[0].validLayers ==
            VirtualShadowPageLayerAll);
        CHECK(plan.nextResidency[0].lastRenderedFrame == 21);

        VirtualShadowPageRequest stable = duplicate;
        stable.receiverSamples = 1;
        VirtualShadowPagePlan reused = buildVirtualShadowPagePlan(
            policy, std::span(&stable, 1), plan.nextResidency, 22);
        CHECK(reused.cacheHits == 1);
        CHECK(reused.pagesToRender == 0);
        CHECK(reused.mappings[0].state ==
            VirtualShadowPageState::CachedSampleable);
        return true;
    }

    bool conflictingMarksFailAndStaticCachingCanBeDisabled() {
        VirtualShadowPagePolicy policy{};
        policy.maximumPhysicalPages = 2;
        policy.maximumPageUpdatesPerFrame = 1;
        VirtualShadowPageRequest first = request(1);
        VirtualShadowPageRequest conflict = first;
        conflict.dynamicCasterRevision = 14;
        bool rejected = false;
        try {
            const std::vector<VirtualShadowPageRequest> requests{
                first, conflict
            };
            (void)buildVirtualShadowPagePlan(policy, requests, {}, 1);
        }
        catch (const std::invalid_argument&) { rejected = true; }
        CHECK(rejected);

        VirtualShadowResidentPage resident{
            .address = first.address,
            .staticCasterRevision = first.staticCasterRevision,
            .dynamicCasterRevision = first.dynamicCasterRevision,
            .physicalPage = 0,
            .validLayers = VirtualShadowPageLayerAll,
        };
        policy.cacheStaticCasters = false;
        const VirtualShadowPagePlan plan = buildVirtualShadowPagePlan(
            policy, std::span(&first, 1), std::span(&resident, 1), 2);
        CHECK(plan.cacheHits == 0);
        CHECK(plan.mappings[0].updateLayers ==
            VirtualShadowPageLayerStatic);
        return true;
    }

    bool dynamicRevisionInvalidatesOnlyDynamicLayer() {
        VirtualShadowPagePolicy policy{};
        policy.maximumPhysicalPages = 2;
        policy.maximumPageUpdatesPerFrame = 1;
        const VirtualShadowPageRequest original = request(1);
        VirtualShadowResidentPage resident{
            .address = original.address,
            .staticCasterRevision = original.staticCasterRevision,
            .dynamicCasterRevision = original.dynamicCasterRevision,
            .lastUsedFrame = 9,
            .lastRenderedFrame = 9,
            .physicalPage = 0,
            .validLayers = VirtualShadowPageLayerAll,
        };
        VirtualShadowPageRequest moved = original;
        moved.dynamicCasterRevision = 99;
        VirtualShadowPagePlan plan = buildVirtualShadowPagePlan(
            policy, std::span(&moved, 1), std::span(&resident, 1), 10);
        CHECK(plan.mappings[0].updateLayers ==
            VirtualShadowPageLayerDynamic);
        CHECK(plan.mappings[0].state ==
            VirtualShadowPageState::PendingRaster);
        CHECK(plan.nextResidency[0].validLayers ==
            VirtualShadowPageLayerStatic);
        const uint32_t completed[] = { 0 };
        commitVirtualShadowPageUpdates(plan, completed, 10);
        CHECK(plan.nextResidency[0].validLayers ==
            VirtualShadowPageLayerAll);
        return true;
    }

    bool updateBudgetUsesPriorityAndFailsVisible() {
        VirtualShadowPagePolicy policy{};
        policy.maximumPhysicalPages = 2;
        policy.maximumPageUpdatesPerFrame = 1;
        const std::vector<VirtualShadowPageRequest> requests{
            request(1, 0, 1, 100), request(2, 0, 10, 1)
        };
        const VirtualShadowPagePlan plan = buildVirtualShadowPagePlan(
            policy, requests, {}, 1);
        CHECK(plan.pagesToRender == 1);
        CHECK(plan.missingPages == 1);
        CHECK(plan.updateBudgetOverflow == 1);
        CHECK(mappingFor(plan, address(2)).state ==
            VirtualShadowPageState::PendingRaster);
        const auto& missing = mappingFor(plan, address(1));
        CHECK(missing.state == VirtualShadowPageState::Missing);
        CHECK(missing.physicalPage == InvalidVirtualShadowPhysicalPage);
        CHECK(missing.missingAction ==
            VirtualShadowMissingPageAction::ConventionalShadowFallback);
        return true;
    }

    bool evictionIsDeterministicAndProtectsRequestedPages() {
        VirtualShadowPagePolicy policy{};
        policy.maximumPhysicalPages = 2;
        policy.maximumPageUpdatesPerFrame = 2;
        const VirtualShadowPageRequest a = request(1);
        const VirtualShadowPageRequest b = request(2);
        std::vector<VirtualShadowResidentPage> current{
            { .address = a.address, .staticCasterRevision = 11,
                .dynamicCasterRevision = 13, .lastUsedFrame = 1,
                .lastRenderedFrame = 1, .physicalPage = 0,
                .lastPriority = 1, .validLayers = VirtualShadowPageLayerAll },
            { .address = b.address, .staticCasterRevision = 11,
                .dynamicCasterRevision = 13, .lastUsedFrame = 2,
                .lastRenderedFrame = 2, .physicalPage = 1,
                .lastPriority = 5, .validLayers = VirtualShadowPageLayerAll },
        };
        const VirtualShadowPageRequest c = request(3, 0, 20);
        const std::vector<VirtualShadowPageRequest> requests{ b, c };
        const VirtualShadowPagePlan plan = buildVirtualShadowPagePlan(
            policy, requests, current, 3);
        CHECK(plan.cacheHits == 1);
        CHECK(plan.pagesEvicted == 1);
        CHECK(mappingFor(plan, c.address).physicalPage == 0);
        CHECK(mappingFor(plan, b.address).physicalPage == 1);
        return true;
    }

    bool fullRequestedPoolReportsOverflowWithoutStaleSampling() {
        VirtualShadowPagePolicy policy{};
        policy.maximumPhysicalPages = 2;
        policy.maximumPageUpdatesPerFrame = 2;
        const VirtualShadowPageRequest a = request(1);
        const VirtualShadowPageRequest b = request(2);
        const VirtualShadowPageRequest c = request(3);
        std::vector<VirtualShadowResidentPage> current{
            { .address = a.address, .staticCasterRevision = 11,
                .dynamicCasterRevision = 13, .physicalPage = 0,
                .validLayers = VirtualShadowPageLayerAll },
            { .address = b.address, .staticCasterRevision = 11,
                .dynamicCasterRevision = 13, .physicalPage = 1,
                .validLayers = VirtualShadowPageLayerAll },
        };
        const std::vector<VirtualShadowPageRequest> requests{ a, b, c };
        const VirtualShadowPagePlan plan = buildVirtualShadowPagePlan(
            policy, requests, current, 4);
        CHECK(plan.cacheHits == 2);
        CHECK(plan.physicalPoolOverflow == 1);
        CHECK(plan.missingPages == 1);
        CHECK(mappingFor(plan, c.address).state ==
            VirtualShadowPageState::Missing);
        return true;
    }

    bool cameraDrivenClipsPreserveWorldPages() {
        DirectionalVirtualShadowClipConfig config{};
        config.lightOwner = owner(1); config.projectionRevision = 17;
        config.staticCasterRevision = 23; config.dynamicCasterRevision = 29;
        config.lightForward = {0, 0, 1}; config.focusWorld = {0.125f, 0.125f, 0};
        config.lightDepthMinimum = -10; config.lightDepthMaximum = 10;
        const auto original = buildDirectionalVirtualShadowClips(config);
        CHECK(original.levelCount == 4);
        CHECK(original.clips[0].worldPageOriginX == -64);
        CHECK(original.worldUnitsPerPage[0] == 0.25);
        CHECK(original.worldUnitsPerTexel[0] == 32.0 / 16'384);
        for (uint32_t i = 1; i < 4; ++i)
            CHECK(original.worldUnitsPerTexel[i] == original.worldUnitsPerTexel[i - 1] * 2);
        config.focusWorld.x += 0.05f;
        const auto subpage = buildDirectionalVirtualShadowClips(config);
        CHECK(subpage.clips[0].worldToShadowClip == original.clips[0].worldToShadowClip);
        config.focusWorld = {0.375f, 0.125f, 100};
        const auto scrolled = buildDirectionalVirtualShadowClips(config);
        CHECK(scrolled.clips[0].worldPageOriginX == original.clips[0].worldPageOriginX + 1);
        CHECK(scrolled.clips[0].worldToShadowClip[3][2] == original.clips[0].worldToShadowClip[3][2]);
        config.focusWorld.x = -0.125f;
        CHECK(buildDirectionalVirtualShadowClips(config).clips[0].worldPageOriginX == -65);
        const auto rejects = [](DirectionalVirtualShadowClipConfig bad) {
            try { (void)buildDirectionalVirtualShadowClips(bad); }
            catch (const std::invalid_argument&) { return true; }
            return false;
        };
        auto bad = config; bad.lightForward = {}; CHECK(rejects(bad));
        bad = config; bad.levelCount = 17; CHECK(rejects(bad));
        bad = config; bad.lightDepthMaximum = bad.lightDepthMinimum; CHECK(rejects(bad));
        bad = config; bad.projectionRevision = 0; CHECK(rejects(bad));
        bad = config; bad.focusWorld.x = std::numeric_limits<float>::infinity(); CHECK(rejects(bad));
        bad = config; bad.finestWorldSpan = 1e-100; CHECK(rejects(bad));
        bad = config; bad.finestWorldSpan = 1e100; CHECK(rejects(bad));
        bad = config; bad.virtualResolutionTexels = 384; CHECK(rejects(bad));
        config.lightForward = {0, -1, 0};
        CHECK(buildDirectionalVirtualShadowClips(config).levelCount == 4);
        return true;
    }

    bool livePublisherOwnsConservativeDepthRevisions() {
        DirectionalVirtualShadowClipConfig config{};
        config.lightOwner = owner(1); config.lightForward = {0, 0, 1};
        config.staticCasterRevision = 11; config.dynamicCasterRevision = 13;
        DirectionalVirtualShadowClipPublisher publisher;
        std::array bounds{VirtualShadowCasterBounds{{0, 0, 10}, 5}};
        auto first = publisher.publish(config, bounds);
        CHECK(first && first->clips[0].projectionRevision == 1);
        config.focusWorld.x = 1;
        auto scrolled = publisher.publish(config, bounds);
        CHECK(scrolled && scrolled->clips[0].projectionRevision == 1);
        config.staticCasterRevision = 19; config.dynamicCasterRevision = 23;
        auto changedCaster = publisher.publish(config, bounds);
        CHECK(changedCaster && changedCaster->clips[0].projectionRevision == 1);
        CHECK(changedCaster->clips[0].staticCasterRevision == 19);
        CHECK(changedCaster->clips[0].dynamicCasterRevision == 23);
        bounds[0] = {{0, 0, 2'000}, 50};
        auto expanded = publisher.publish(config, bounds);
        CHECK(expanded && expanded->clips[0].projectionRevision == 2);
        for (float z : {1'950.0f, 2'050.0f}) {
            const auto point = expanded->clips[0].worldToShadowClip * glm::vec4(0, 0, z, 1);
            CHECK(point.z >= 0 && point.z <= 1);
        }
        bounds[0] = {{0, 0, 10}, 5};
        auto shrunk = publisher.publish(config, bounds);
        CHECK(shrunk && shrunk->clips[0].projectionRevision == 2);
        CHECK(shrunk->clips[0].worldToShadowClip[3][2] == expanded->clips[0].worldToShadowClip[3][2]);
        bounds[0].radiusWorld = -1;
        CHECK(!publisher.publish(config, bounds));
        bounds[0].radiusWorld = 5;
        CHECK(publisher.publish(config, bounds)->clips[0].projectionRevision == 2);
        config.lightForward = {0, 1, 0};
        CHECK(publisher.publish(config, bounds)->clips[0].projectionRevision == 3);
        config.lightOwner = owner(2);
        CHECK(publisher.publish(config, bounds)->clips[0].projectionRevision == 4);
        publisher.reset();
        CHECK(publisher.publish(config, bounds)->clips[0].projectionRevision == 5);
        bool rejected = false;
        try { (void)publisher.publish(config, bounds, 0); }
        catch (const std::invalid_argument&) { rejected = true; }
        CHECK(rejected);
        CHECK(publisher.publish(config, bounds)->clips[0].projectionRevision == 5);
        return true;
    }

    bool clipPackingPreservesAbiAndRejectsOverflow() {
        auto source = clipLevel(3, -7);
        source.worldPageOriginX = -123; source.worldPageOriginY = 456;
        source.mip = 65'535; source.requiredLayers = VirtualShadowPageLayerStatic;
        const auto packed = packDirectionalVirtualShadowClipLevel(source);
        CHECK(packed.worldToShadowClip == source.worldToShadowClip);
        CHECK(packed.worldPageOriginX == -123 && packed.worldPageOriginY == 456);
        CHECK(packed.levelAndMip == (3u | (65'535u << 8u)));
        CHECK(packed.priority == -7 && packed.requiredLayers == VirtualShadowPageLayerStatic);
        CHECK(packed.reserved0 == 0 && packed.reserved1 == 0);
        source.worldPageOriginX = int64_t{INT32_MAX} + 1;
        bool rejected = false;
        try { (void)packDirectionalVirtualShadowClipLevel(source); }
        catch (const std::invalid_argument&) { rejected = true; }
        CHECK(rejected);
        return true;
    }

    bool residencyPackingPreservesFullIdentityAndValidity() {
        VirtualShadowResidentPage page{
            .address = {.lightOwner = owner(1), .projectionRevision = 0xfedcba9876543210ull,
                .pageX = std::numeric_limits<int64_t>::min(), .pageY = std::numeric_limits<int64_t>::max(),
                .mip = 0xabcd, .levelOrFace = 5, .projection = VirtualShadowProjection::PointFace},
            .staticCasterRevision = 0x123456789abcdef0ull, .dynamicCasterRevision = 0xfedcba9876543210ull,
            .lastUsedFrame = 0x100000002ull, .lastRenderedFrame = 0x300000004ull,
            .physicalPage = 31, .lastPriority = std::numeric_limits<int32_t>::min(),
            .validLayers = VirtualShadowPageLayerStatic};
        const auto packed = packVirtualShadowResidentPage(page, 32);
        CHECK(packed.key.ownerWords[0] == 0x3db79f01u);
        CHECK(packed.key.signedPageWords[0] == 0 && packed.key.signedPageWords[1] == 0x80000000u);
        CHECK(packed.key.signedPageWords[2] == 0xffffffffu && packed.key.signedPageWords[3] == 0x7fffffffu);
        CHECK(packed.key.projectionDescriptor == 0x0205abcdu);
        const auto restored = unpackVirtualShadowResidentPage(packed, 32);
        CHECK(restored.address == page.address && restored.staticCasterRevision == page.staticCasterRevision);
        CHECK(restored.dynamicCasterRevision == page.dynamicCasterRevision && restored.lastUsedFrame == page.lastUsedFrame);
        CHECK(restored.lastRenderedFrame == page.lastRenderedFrame && restored.physicalPage == page.physicalPage);
        CHECK(restored.lastPriority == page.lastPriority && restored.validLayers == page.validLayers);
        for (int64_t coordinate : {int64_t{-1}, int64_t{0}, int64_t{1}, int64_t{1} << 40}) {
            page.address.pageX = coordinate;
            CHECK(unpackVirtualShadowPageKey(packVirtualShadowPageKey(page.address)) == page.address);
        }
        auto other = page.address; other.lightOwner = owner(2);
        CHECK(packVirtualShadowPageKey(other).ownerWords != packVirtualShadowPageKey(page.address).ownerWords);
        page.validLayers = VirtualShadowPageLayerNone;
        CHECK(unpackVirtualShadowResidentPage(packVirtualShadowResidentPage(page, 32), 32).validLayers == 0);
        return true;
    }

    bool residencyPackingRejectsMalformedAndUnusedRecords() {
        const auto rejectsKey = [](const PackedVirtualShadowPageKey& key) {
            try { (void)unpackVirtualShadowPageKey(key); } catch (const std::invalid_argument&) { return true; }
            return false;
        };
        CHECK(rejectsKey({}));
        auto key = packVirtualShadowPageKey(address(1));
        auto bad = key; ++bad.abiVersion; CHECK(rejectsKey(bad));
        bad = key; bad.ownerWords = {}; CHECK(rejectsKey(bad));
        bad = key; bad.projectionRevisionWords = {}; CHECK(rejectsKey(bad));
        bad = key; bad.projectionDescriptor = 0xff000000u; CHECK(rejectsKey(bad));
        bad = key; bad.projectionDescriptor = 0x02060000u; CHECK(rejectsKey(bad));
        bad = key; bad.projectionDescriptor = 0x01010000u; CHECK(rejectsKey(bad));
        PackedVirtualShadowResidentPage record{}; record.key = key; record.physicalPage = 0;
        const auto rejectsRecord = [](const PackedVirtualShadowResidentPage& candidate) {
            try { (void)unpackVirtualShadowResidentPage(candidate, 2); } catch (const std::invalid_argument&) { return true; }
            return false;
        };
        CHECK(!rejectsRecord(record));
        auto invalid = record; invalid.physicalPage = 2; CHECK(rejectsRecord(invalid));
        invalid = record; invalid.validLayers = 256; CHECK(rejectsRecord(invalid));
        invalid = record; invalid.reserved = 1; CHECK(rejectsRecord(invalid));
        return true;
    }

} // namespace

int main() {
    const struct { const char* name; bool (*run)(); } tests[]{
        { "residency packing preserves full identity and validity", residencyPackingPreservesFullIdentityAndValidity },
        { "residency packing rejects malformed and unused records", residencyPackingRejectsMalformedAndUnusedRecords },
        { "clip packing preserves ABI and rejects overflow", clipPackingPreservesAbiAndRejectsOverflow },
        { "live publisher owns conservative depth revisions", livePublisherOwnsConservativeDepthRevisions },
        { "camera-driven clips preserve world pages", cameraDrivenClipsPreserveWorldPages },
        { "policy validation freezes bounded pages",
            policyValidationFreezesBoundedPages },
        { "receiver marks deduplicate and commit before sampling",
            receiverMarksDeduplicateAndCommitBeforeSampling },
        { "dynamic revision invalidates only dynamic layer",
            dynamicRevisionInvalidatesOnlyDynamicLayer },
        { "conflicting marks fail and static caching can be disabled",
            conflictingMarksFailAndStaticCachingCanBeDisabled },
        { "update budget uses priority and fails visible",
            updateBudgetUsesPriorityAndFailsVisible },
        { "eviction is deterministic and protects requested pages",
            evictionIsDeterministicAndProtectsRequestedPages },
        { "full requested pool reports overflow without stale sampling",
            fullRequestedPoolReportsOverflowWithoutStaleSampling },
    };
    size_t failures = 0;
    for (const auto& test : tests) {
        if (test.run()) std::cout << "[PASS] " << test.name << '\n';
        else { ++failures; std::cerr << "[FAIL] " << test.name << '\n'; }
    }
    std::cout << std::size(tests) - failures << '/' << std::size(tests)
        << " tests passed\n";
    DirectionalVirtualShadowClipConfig benchmarkConfig{};
    benchmarkConfig.lightOwner = owner(1); benchmarkConfig.projectionRevision = 1;
    std::array<double, 5> timings{};
    int64_t checksum = 0;
    constexpr uint32_t iterations = 100'000;
    for (auto& elapsed : timings) {
        const auto start = std::chrono::steady_clock::now();
        for (uint32_t i = 0; i < iterations; ++i) {
            benchmarkConfig.focusWorld.x = float(i % 1'024) * 0.03125f;
            const auto plan = buildDirectionalVirtualShadowClips(benchmarkConfig);
            checksum += plan.clips[0].worldPageOriginX;
        }
        elapsed = std::chrono::duration<double, std::micro>(
            std::chrono::steady_clock::now() - start).count() / iterations;
    }
    std::ranges::sort(timings);
    std::cout << "Four-level clip builder CPU median: " << timings[2]
        << " us/plan (checksum=" << checksum << ")\n";
    return failures == 0 ? 0 : 1;
}
