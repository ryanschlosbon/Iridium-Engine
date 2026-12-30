#pragma once

// M7.9.1c: child-artifact resolution. A parent artifact (schema 8 models)
// references children by CookKey and artifact hash; decoders fetch them
// through a resolver and verify the hash themselves.

#include "assets/cooker/CookedArtifact.h"

#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace Iridium {

    class DerivedDataCache;

    class CookedArtifactResolver {
    public:
        virtual ~CookedArtifactResolver() = default;
        // The stored blob for a CookKey, or nothing when it is not available.
        // Implementations must be safe to call from several threads.
        [[nodiscard]] virtual std::optional<CookedArtifactBlob> resolve(
            std::string_view cookKey) const = 0;
        // M8b.4: the file that holds the artifact, when it is a file on
        // disk, for readers that fetch parts of it (cluster pages).
        [[nodiscard]] virtual std::optional<std::filesystem::path> artifactPath(
            std::string_view cookKey) const {
            (void)cookKey;
            return std::nullopt;
        }
    };

    // Reads through a derived-data cache (validating, quarantining corrupt
    // entries as the cache does).
    class DerivedDataArtifactResolver final : public CookedArtifactResolver {
    public:
        explicit DerivedDataArtifactResolver(DerivedDataCache& cache) : cache_(cache) {}
        [[nodiscard]] std::optional<CookedArtifactBlob> resolve(
            std::string_view cookKey) const override;
        [[nodiscard]] std::optional<std::filesystem::path> artifactPath(
            std::string_view cookKey) const override;

    private:
        DerivedDataCache& cache_;
    };

    // Read-only lookups in a directory with the DDC entry layout
    // (root/kk/rest.irartifact). Never writes or quarantines.
    class DirectoryArtifactResolver final : public CookedArtifactResolver {
    public:
        explicit DirectoryArtifactResolver(std::filesystem::path root) : root_(std::move(root)) {}
        [[nodiscard]] std::optional<CookedArtifactBlob> resolve(
            std::string_view cookKey) const override;
        [[nodiscard]] std::optional<std::filesystem::path> artifactPath(
            std::string_view cookKey) const override;
        [[nodiscard]] const std::filesystem::path& root() const noexcept { return root_; }

    private:
        std::filesystem::path root_;
    };

    // Children held in memory: an uncached build's output, or tests.
    class InMemoryArtifactResolver final : public CookedArtifactResolver {
    public:
        void add(std::string cookKey, CookedArtifactBlob blob);
        [[nodiscard]] std::optional<CookedArtifactBlob> resolve(
            std::string_view cookKey) const override;
        [[nodiscard]] size_t size() const;

    private:
        mutable std::mutex mutex_;
        std::map<std::string, CookedArtifactBlob, std::less<>> blobs_;
    };

    // The DDC root that holds `artifactPath` as the entry for `cookKey`
    // (root/kk/rest.irartifact), or nothing when the path is not laid out
    // that way (for example a copied or renamed artifact).
    [[nodiscard]] std::optional<std::filesystem::path> derivedDataRootForArtifactPath(
        const std::filesystem::path& artifactPath, std::string_view cookKey);

    // A read-only resolver over the DDC that holds `artifactPath`, for
    // resolving that artifact's children; empty when the path is not a DDC
    // entry for `cookKey`.
    [[nodiscard]] std::optional<DirectoryArtifactResolver> siblingArtifactResolver(
        const std::filesystem::path& artifactPath, std::string_view cookKey);

    [[nodiscard]] bool isCookKeyText(std::string_view cookKey) noexcept;

} // namespace Iridium
