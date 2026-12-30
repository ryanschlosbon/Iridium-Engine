#include "assets/cooker/CookedArtifactResolver.h"

#include "assets/cooker/LocalDerivedDataCache.h"

#include <algorithm>
#include <system_error>

namespace Iridium {

    bool isCookKeyText(std::string_view cookKey) noexcept {
        return cookKey.size() == 64 &&
            std::ranges::all_of(cookKey, [](char character) {
                return (character >= '0' && character <= '9') ||
                    (character >= 'a' && character <= 'f');
            });
    }

    std::optional<CookedArtifactBlob> DerivedDataArtifactResolver::resolve(
        std::string_view cookKey) const {
        if (!isCookKeyText(cookKey)) return std::nullopt;
        DdcReadResult read = cache_.read(cookKey);
        if (read.status != DdcLookupStatus::Hit || !read.blob) return std::nullopt;
        return std::move(*read.blob);
    }

    std::optional<CookedArtifactBlob> DirectoryArtifactResolver::resolve(
        std::string_view cookKey) const {
        if (!isCookKeyText(cookKey)) return std::nullopt;
        const std::filesystem::path path = root_ / std::string(cookKey.substr(0, 2)) /
            (std::string(cookKey.substr(2)) + ".irartifact");
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error)) return std::nullopt;
        try {
            return readCookedArtifactBlobFile(path);
        }
        catch (const std::exception&) {
            return std::nullopt;
        }
    }

    std::optional<std::filesystem::path> DirectoryArtifactResolver::artifactPath(
        std::string_view cookKey) const {
        if (!isCookKeyText(cookKey)) return std::nullopt;
        std::filesystem::path path = root_ / std::string(cookKey.substr(0, 2)) /
            (std::string(cookKey.substr(2)) + ".irartifact");
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error)) return std::nullopt;
        return path;
    }

    std::optional<std::filesystem::path> DerivedDataArtifactResolver::artifactPath(
        std::string_view cookKey) const {
        // Only a local cache keeps its entries as files.
        const auto* const local = dynamic_cast<const LocalDerivedDataCache*>(&cache_);
        if (local == nullptr || !isCookKeyText(cookKey)) return std::nullopt;
        std::filesystem::path path = local->entryPath(cookKey);
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error)) return std::nullopt;
        return path;
    }

    void InMemoryArtifactResolver::add(std::string cookKey, CookedArtifactBlob blob) {
        std::lock_guard lock(mutex_);
        blobs_.insert_or_assign(std::move(cookKey), std::move(blob));
    }

    std::optional<CookedArtifactBlob> InMemoryArtifactResolver::resolve(
        std::string_view cookKey) const {
        std::lock_guard lock(mutex_);
        const auto found = blobs_.find(cookKey);
        if (found == blobs_.end()) return std::nullopt;
        return found->second;
    }

    size_t InMemoryArtifactResolver::size() const {
        std::lock_guard lock(mutex_);
        return blobs_.size();
    }

    std::optional<std::filesystem::path> derivedDataRootForArtifactPath(
        const std::filesystem::path& artifactPath, std::string_view cookKey) {
        if (!isCookKeyText(cookKey)) return std::nullopt;
        const std::filesystem::path directory = artifactPath.parent_path();
        if (artifactPath.filename().string() != std::string(cookKey.substr(2)) + ".irartifact" ||
            directory.filename().string() != cookKey.substr(0, 2)) {
            return std::nullopt;
        }
        return directory.parent_path();
    }

    std::optional<DirectoryArtifactResolver> siblingArtifactResolver(
        const std::filesystem::path& artifactPath, std::string_view cookKey) {
        std::optional<std::filesystem::path> root =
            derivedDataRootForArtifactPath(artifactPath, cookKey);
        if (!root) return std::nullopt;
        return DirectoryArtifactResolver(std::move(*root));
    }

} // namespace Iridium
