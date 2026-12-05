#include "assets/model/GltfModelLodCache.h"

#include "assets/cooker/CookKey.h"
#include "assets/cooker/CookedArtifact.h"
#include "assets/cooker/LocalDerivedDataCache.h"
#include "utils/Sha256.h"

#include <cstring>
#include <type_traits>

namespace Iridium {

    namespace {

        // Raw bytes are hashed and stored, so the layouts must have no padding.
        static_assert(sizeof(CookedModelVertex) == 18 * sizeof(float));
        static_assert(std::is_trivially_copyable_v<CookedModelVertex>);
        static_assert(std::is_trivially_copyable_v<ModelLodGenerationStatistics>);
        static_assert(std::has_unique_object_representations_v<ModelLodGenerationStatistics>);

        constexpr uint32_t kLodLevelsSection = 0x4d4c4331; // MLC1
        constexpr uint32_t kLodLevelsSchemaVersion = 1;
        constexpr const char* kLodLevelsArtifactType = "iridium.model-lod-levels";
        constexpr const char* kLodLevelsImporterId = "iridium.model-lod-generator";

        // Every field of ModelLodGenerationSettings, in declaration order.
        std::vector<std::byte> canonicalSettings(const ModelLodGenerationSettings& settings) {
            std::vector<std::byte> bytes;
            const auto put = [&bytes](const auto& value) {
                const auto* begin = reinterpret_cast<const std::byte*>(&value);
                bytes.insert(bytes.end(), begin, begin + sizeof(value));
            };
            for (const float error : settings.maximumRelativeErrors) put(error);
            put(settings.minimumSourceTriangles);
            put(settings.minimumNormalCosine);
            put(settings.maximumTexCoordDelta);
            put(settings.maximumColorDelta);
            put(static_cast<uint8_t>(settings.allowBoundaryEdgeCollapse));
            put(static_cast<uint8_t>(settings.splitNonManifoldBoundaryFans));
            put(static_cast<uint8_t>(settings.preventOrientationChangingMerges));
            put(static_cast<uint8_t>(settings.preventTopologyChangingMerges));
            return bytes;
        }

        // The settings struct is hashed field by field above; a new field must
        // be added there (and ModelLodGeneratorAbiVersion bumped).
        static_assert(sizeof(ModelLodGenerationSettings) == 32,
            "ModelLodGenerationSettings changed: update canonicalSettings()");

        class Writer {
        public:
            template <class T>
            void put(const T& value) {
                const auto* begin = reinterpret_cast<const std::byte*>(&value);
                bytes.insert(bytes.end(), begin, begin + sizeof(T));
            }
            void putBytes(const void* data, size_t size) {
                const auto* begin = static_cast<const std::byte*>(data);
                bytes.insert(bytes.end(), begin, begin + size);
            }
            std::vector<std::byte> bytes;
        };

        class Reader {
        public:
            explicit Reader(std::span<const std::byte> bytes) : bytes_(bytes) {}
            template <class T>
            bool get(T& value) {
                return getBytes(&value, sizeof(T));
            }
            bool getBytes(void* out, size_t size) {
                if (size > bytes_.size() - offset_) return false;
                if (size != 0) std::memcpy(out, bytes_.data() + offset_, size);
                offset_ += size;
                return true;
            }
            [[nodiscard]] size_t remaining() const noexcept { return bytes_.size() - offset_; }

        private:
            std::span<const std::byte> bytes_;
            size_t offset_ = 0;
        };

    } // namespace

    std::vector<std::byte> encodeModelLodLevelSet(const ModelLodLevelSet& set) {
        Writer writer;
        writer.put(static_cast<uint32_t>(sizeof(ModelLodGenerationStatistics)));
        writer.put(set.statistics);
        writer.put(static_cast<uint32_t>(set.levels.size()));
        for (const GeneratedModelLod& level : set.levels) {
            writer.put(level.geometricError);
            writer.put(static_cast<uint64_t>(level.vertices.size()));
            writer.put(static_cast<uint64_t>(level.indices.size()));
            writer.putBytes(level.vertices.data(), level.vertices.size() * sizeof(CookedModelVertex));
            writer.putBytes(level.indices.data(), level.indices.size() * sizeof(uint32_t));
        }
        return std::move(writer.bytes);
    }

    std::optional<ModelLodLevelSet> decodeModelLodLevelSet(std::span<const std::byte> bytes) {
        Reader reader(bytes);
        ModelLodLevelSet set;
        uint32_t statisticsBytes = 0;
        uint32_t levelCount = 0;
        if (!reader.get(statisticsBytes) || statisticsBytes != sizeof(ModelLodGenerationStatistics) ||
            !reader.get(set.statistics) || !reader.get(levelCount))
            return std::nullopt;
        for (uint32_t index = 0; index < levelCount; ++index) {
            GeneratedModelLod level;
            uint64_t vertexCount = 0;
            uint64_t indexCount = 0;
            if (!reader.get(level.geometricError) || !reader.get(vertexCount) ||
                !reader.get(indexCount))
                return std::nullopt;
            if (vertexCount > reader.remaining() / sizeof(CookedModelVertex))
                return std::nullopt;
            level.vertices.resize(static_cast<size_t>(vertexCount));
            if (!reader.getBytes(level.vertices.data(), level.vertices.size() * sizeof(CookedModelVertex)))
                return std::nullopt;
            if (indexCount > reader.remaining() / sizeof(uint32_t)) return std::nullopt;
            level.indices.resize(static_cast<size_t>(indexCount));
            if (!reader.getBytes(level.indices.data(), level.indices.size() * sizeof(uint32_t)))
                return std::nullopt;
            for (const uint32_t vertexIndex : level.indices) {
                if (vertexIndex >= level.vertices.size()) return std::nullopt;
            }
            set.levels.push_back(std::move(level));
        }
        if (reader.remaining() != 0) return std::nullopt;
        return set;
    }

    DerivedDataModelLodCache::DerivedDataModelLodCache(DerivedDataCache& cache, CookTarget target)
        : cache_(cache), target_(std::move(target)) {}

    std::string DerivedDataModelLodCache::key(const CookedModelPrimitive& base,
        std::span<const CookedModelVertex> vertices,
        std::span<const uint32_t> localTriangleIndices,
        const ModelLodGenerationSettings& settings) {
        const std::vector<std::byte> settingsBytes = canonicalSettings(settings);
        const std::string sourceHash =
            sha256(std::as_bytes(vertices)) + ":" + sha256(std::as_bytes(localTriangleIndices));
        return calculateCookKey({
            .assetGuid = base.primitiveGuid,
            .importerId = kLodLevelsImporterId,
            .importerImplementationVersion = ModelLodGeneratorAbiVersion,
            .settingsSchemaVersion = 1,
            .canonicalSettings = settingsBytes,
            .sourceContentHash = sourceHash,
            .dependencies = {},
            .target = target_,
            .cookerFeatureVersion = "model-lod-levels-v1",
        });
    }

    std::optional<ModelLodLevelSet> DerivedDataModelLodCache::find(std::string_view key,
        const CookedModelPrimitive& base) {
        const auto miss = [this] {
            misses_.fetch_add(1, std::memory_order_relaxed);
            return std::optional<ModelLodLevelSet>{};
        };
        DdcReadResult cached = cache_.read(key);
        if (cached.status != DdcLookupStatus::Hit || !cached.blob) return miss();
        const CookedArtifactReadResult artifact =
            readCookedArtifact(cached.blob->bytes, cached.blob->artifactHash);
        if (!artifact.valid() || artifact.artifact->assetGuid != base.primitiveGuid ||
            artifact.artifact->artifactType != kLodLevelsArtifactType ||
            artifact.artifact->artifactSchemaVersion != kLodLevelsSchemaVersion ||
            artifact.artifact->cookKey != key || artifact.artifact->sections.size() != 1 ||
            artifact.artifact->sections.front().id != kLodLevelsSection)
            return miss();
        std::optional<ModelLodLevelSet> set =
            decodeModelLodLevelSet(artifact.artifact->sections.front().bytes);
        if (!set) return miss();
        hits_.fetch_add(1, std::memory_order_relaxed);
        return set;
    }

    void DerivedDataModelLodCache::store(std::string_view key, const CookedModelPrimitive& base,
        const ModelLodLevelSet& levels) {
        const CookedArtifactBlob blob = serializeCookedArtifact({
            .assetGuid = base.primitiveGuid,
            .artifactType = kLodLevelsArtifactType,
            .artifactSchemaVersion = kLodLevelsSchemaVersion,
            .target = target_,
            .cookKey = std::string(key),
            .dependencies = {},
            .sections = { CookSection{
                .id = kLodLevelsSection,
                .schemaVersion = kLodLevelsSchemaVersion,
                .alignment = 4,
                .bytes = encodeModelLodLevelSet(levels),
            } },
        });
        // Reuse is optional: a failed store must not affect the parent product.
        (void)cache_.storeAtomic(key, blob);
    }

} // namespace Iridium
