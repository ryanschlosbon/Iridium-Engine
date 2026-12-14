// M7.9.1b: per-primitive LOD results memoized in the derived-data cache. The
// appended product and the generation statistics must be identical with no
// cache, with a cold cache and with a warm cache; any change to what
// generateModelLods reads must miss; malformed entries must be rejected.
#include "assets/cooker/CookedArtifact.h"
#include "assets/cooker/LocalDerivedDataCache.h"
#include "assets/model/GltfModelLodCache.h"
#include "assets/model/ModelLodGenerator.h"
#include "assets/model/ModelProduct.h"
#include "core/tasks/TaskSystem.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {

    using namespace Iridium;

    int failures = 0;
#define CHECK(condition)                                                              \
    do {                                                                              \
        if (!(condition)) {                                                           \
            std::cerr << "check failed: " #condition " (" << __FILE__ << ":" << __LINE__ \
                      << ")\n";                                                       \
            ++failures;                                                               \
        }                                                                             \
    } while (false)

    struct TemporaryDirectory {
        std::filesystem::path path = std::filesystem::temp_directory_path() /
            ("iridium-lod-cache-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        TemporaryDirectory() { std::filesystem::create_directories(path); }
        ~TemporaryDirectory() {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    };

    AssetGuid guid(const char* value) {
        const auto parsed = AssetGuid::parse(value);
        if (!parsed) std::abort();
        return *parsed;
    }

    // Two flat grids, each its own opaque triangle primitive.
    CookedModelProductData gridProduct(uint32_t side) {
        CookedModelProductData product;
        const char* guids[] = {
            "0198fe3d-8840-7c23-9801-00112233a001",
            "0198fe3d-8840-7c23-9801-00112233a002",
        };
        for (uint32_t grid = 0; grid < 2u; ++grid) {
            const uint64_t firstVertex = product.vertices.size();
            const uint64_t firstIndex = product.indices.size();
            for (uint32_t y = 0; y < side; ++y) {
                for (uint32_t x = 0; x < side; ++x) {
                    product.vertices.push_back({
                        .position = { static_cast<float>(x) + 100.0f * grid,
                            static_cast<float>(y), 0.0f },
                        .normal = { 0.0f, 0.0f, 1.0f },
                        .texCoord0 = { static_cast<float>(x) / (side - 1u),
                            static_cast<float>(y) / (side - 1u) },
                        .tangent = { 1.0f, 0.0f, 0.0f, 1.0f },
                    });
                }
            }
            for (uint32_t y = 0; y + 1u < side; ++y) {
                for (uint32_t x = 0; x + 1u < side; ++x) {
                    const uint32_t a = static_cast<uint32_t>(firstVertex) + y * side + x;
                    const uint32_t b = a + 1u;
                    const uint32_t c = a + side;
                    const uint32_t d = c + 1u;
                    product.indices.insert(product.indices.end(), { a, b, c, b, d, c });
                }
            }
            CookedModelPrimitive primitive;
            primitive.primitiveGuid = guid(guids[grid]);
            primitive.firstVertex = firstVertex;
            primitive.vertexCount = product.vertices.size() - firstVertex;
            primitive.firstIndex = firstIndex;
            primitive.indexCount = product.indices.size() - firstIndex;
            product.manifest.primitives.push_back(primitive);
        }
        product.manifest.vertexCount = product.vertices.size();
        product.manifest.indexCount = product.indices.size();
        return product;
    }

    const ModelLodGenerationSettings kSettings{
        .maximumRelativeErrors = { 0.101f, 0.251f, 0.501f },
        .minimumSourceTriangles = 8,
        .maximumTexCoordDelta = 1.0f,
    };

    size_t countEntries(const std::filesystem::path& root, std::string_view type) {
        size_t count = 0;
        if (!std::filesystem::exists(root)) return 0;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
            if (!entry.is_regular_file() || entry.path().extension() != ".irartifact") continue;
            const CookedArtifactBlob blob = readCookedArtifactBlobFile(entry.path());
            const CookedArtifactReadResult artifact = readCookedArtifact(blob.bytes, blob.artifactHash);
            if (artifact.valid() && artifact.artifact->artifactType == type) ++count;
        }
        return count;
    }

    void testEncodingRoundTripAndRejection() {
        CookedModelProductData product = gridProduct(9);
        const auto& primitive = product.manifest.primitives[0];
        std::vector<uint32_t> local(product.indices.begin(),
            product.indices.begin() + static_cast<std::ptrdiff_t>(primitive.indexCount));
        ModelLodLevelSet set;
        set.levels = generateModelLods(
            std::span(product.vertices).first(static_cast<size_t>(primitive.vertexCount)),
            local, kSettings, {}, &set.statistics);
        CHECK(!set.levels.empty());
        const std::vector<std::byte> bytes = encodeModelLodLevelSet(set);
        const auto decoded = decodeModelLodLevelSet(bytes);
        CHECK(decoded.has_value());
        CHECK(decoded && decoded->levels == set.levels);
        CHECK(decoded && decoded->statistics == set.statistics);

        // Empty level list (no accepted levels) round-trips too.
        ModelLodLevelSet empty;
        empty.statistics.noAcceptedLevelPrimitiveCount = 1;
        const auto decodedEmpty = decodeModelLodLevelSet(encodeModelLodLevelSet(empty));
        CHECK(decodedEmpty && decodedEmpty->levels.empty() &&
            decodedEmpty->statistics == empty.statistics);

        for (size_t cut : { size_t{ 0 }, size_t{ 3 }, bytes.size() / 2, bytes.size() - 1 })
            CHECK(!decodeModelLodLevelSet(std::span(bytes).first(cut)).has_value());
        std::vector<std::byte> trailing = bytes;
        trailing.push_back(std::byte{ 0 });
        CHECK(!decodeModelLodLevelSet(trailing).has_value());
        ModelLodLevelSet outOfRange = set;
        outOfRange.levels[0].indices[0] =
            static_cast<uint32_t>(outOfRange.levels[0].vertices.size());
        CHECK(!decodeModelLodLevelSet(encodeModelLodLevelSet(outOfRange)).has_value());
    }

    void testColdWarmAndUncachedAreIdentical(Tasks::TaskSystem& tasks) {
        const CookedModelProductData source = gridProduct(17);
        CookedModelProductData reference = source;
        ModelLodGenerationStatistics referenceStatistics;
        CHECK(appendGeneratedModelLods(reference, kSettings, {}, &referenceStatistics) == 2u);

        TemporaryDirectory temporary;
        LocalDerivedDataCache ddc(temporary.path / "ddc", tasks);
        const CookTarget target{ .platform = "windows-x64", .profile = "release",
            .qualityPolicy = "reference" };

        CookedModelProductData cold = source;
        ModelLodGenerationStatistics coldStatistics;
        DerivedDataModelLodCache coldCache(ddc, target);
        CHECK(appendGeneratedModelLods(cold, kSettings, {}, &coldStatistics, &coldCache) == 2u);
        CHECK(cold == reference);
        CHECK(coldStatistics == referenceStatistics);
        CHECK(coldCache.hits() == 0u && coldCache.misses() == 2u);
        CHECK(countEntries(temporary.path / "ddc", "iridium.model-lod-levels") == 2u);

        CookedModelProductData warm = source;
        ModelLodGenerationStatistics warmStatistics;
        DerivedDataModelLodCache warmCache(ddc, target);
        CHECK(appendGeneratedModelLods(warm, kSettings, {}, &warmStatistics, &warmCache) == 2u);
        CHECK(warm == reference);
        CHECK(warmStatistics == referenceStatistics);
        CHECK(warmCache.hits() == 2u && warmCache.misses() == 0u);
        CHECK(makeCookedModelProduct(warm).sections ==
            makeCookedModelProduct(reference).sections);

        // One edited primitive: only that primitive misses.
        CookedModelProductData edited = source;
        edited.vertices[5].position[2] = 0.25f;
        CookedModelProductData editedReference = edited;
        ModelLodGenerationStatistics editedReferenceStatistics;
        (void)appendGeneratedModelLods(editedReference, kSettings, {}, &editedReferenceStatistics);
        ModelLodGenerationStatistics editedStatistics;
        DerivedDataModelLodCache editedCache(ddc, target);
        (void)appendGeneratedModelLods(edited, kSettings, {}, &editedStatistics, &editedCache);
        CHECK(edited == editedReference);
        CHECK(editedStatistics == editedReferenceStatistics);
        CHECK(editedCache.hits() == 1u && editedCache.misses() == 1u);

        // Settings, target and primitive identity are all part of the key.
        const auto& primitive = source.manifest.primitives[0];
        const std::span vertices = std::span(source.vertices).first(
            static_cast<size_t>(primitive.vertexCount));
        const std::vector<uint32_t> local(source.indices.begin(),
            source.indices.begin() + static_cast<std::ptrdiff_t>(primitive.indexCount));
        const std::string baseKey = coldCache.key(primitive, vertices, local, kSettings);
        CHECK(baseKey.size() == 64u);
        CHECK(baseKey == warmCache.key(primitive, vertices, local, kSettings));
        ModelLodGenerationSettings boundary = kSettings;
        boundary.allowBoundaryEdgeCollapse = true;
        CHECK(baseKey != coldCache.key(primitive, vertices, local, boundary));
        ModelLodGenerationSettings errors = kSettings;
        errors.maximumRelativeErrors[2] = 0.5f;
        CHECK(baseKey != coldCache.key(primitive, vertices, local, errors));
        DerivedDataModelLodCache otherTarget(ddc,
            CookTarget{ .platform = "windows-x64", .profile = "debug", .qualityPolicy = "reference" });
        CHECK(baseKey != otherTarget.key(primitive, vertices, local, kSettings));
        CookedModelPrimitive renamed = primitive;
        renamed.primitiveGuid = source.manifest.primitives[1].primitiveGuid;
        CHECK(baseKey != coldCache.key(renamed, vertices, local, kSettings));
        // An entry stored under one primitive's key is not accepted for another.
        CHECK(!coldCache.find(baseKey, renamed).has_value());
        std::vector<uint32_t> rotated = local;
        std::rotate(rotated.begin(), rotated.begin() + 3, rotated.end());
        CHECK(baseKey != coldCache.key(primitive, vertices, rotated, kSettings));
    }

    void testCorruptEntryIsRegenerated(Tasks::TaskSystem& tasks) {
        const CookedModelProductData source = gridProduct(9);
        CookedModelProductData reference = source;
        ModelLodGenerationStatistics referenceStatistics;
        (void)appendGeneratedModelLods(reference, kSettings, {}, &referenceStatistics);

        TemporaryDirectory temporary;
        LocalDerivedDataCache ddc(temporary.path / "ddc", tasks);
        const CookTarget target{ .platform = "windows-x64", .profile = "release",
            .qualityPolicy = "reference" };
        {
            CookedModelProductData cold = source;
            DerivedDataModelLodCache cache(ddc, target);
            (void)appendGeneratedModelLods(cold, kSettings, {}, nullptr, &cache);
        }
        for (const auto& entry :
                std::filesystem::recursive_directory_iterator(temporary.path / "ddc")) {
            if (!entry.is_regular_file() || entry.path().extension() != ".irartifact") continue;
            std::filesystem::resize_file(entry.path(), std::filesystem::file_size(entry.path()) - 7u);
        }
        CookedModelProductData rebuilt = source;
        ModelLodGenerationStatistics rebuiltStatistics;
        DerivedDataModelLodCache cache(ddc, target);
        (void)appendGeneratedModelLods(rebuilt, kSettings, {}, &rebuiltStatistics, &cache);
        CHECK(rebuilt == reference);
        CHECK(rebuiltStatistics == referenceStatistics);
        CHECK(cache.hits() == 0u && cache.misses() == 2u);
    }

} // namespace

int main() {
    Tasks::TaskSystem tasks(Tasks::TaskSystemConfig{ .workerThreadCount = 2 });
    testEncodingRoundTripAndRejection();
    testColdWarmAndUncachedAreIdentical(tasks);
    testCorruptEntryIsRegenerated(tasks);
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "GltfModelLodCacheTests passed\n";
    return EXIT_SUCCESS;
}
