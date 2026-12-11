#pragma once

#include "assets/AssetBrowserModel.h"

#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The asset browser's custom sibling order for folders and the folder-tree
// lookups it needs. The order persists as a small JSON document (schema 1).
namespace AssetFolderOrder {

    // Sibling folder paths in display order, keyed by key(root, parent).
    using Order = std::map<std::string, std::vector<std::string>>;

    // The parent path for the project root (the original file format),
    // "<root>:<parent>" for other roots.
    [[nodiscard]] std::string key(std::string_view root, std::string_view parent);

    // Sorts folders, recursively, by saved rank and then by name; folders
    // without a rank follow the ranked ones.
    void apply(
        std::vector<Iridium::AssetBrowserFolder>& folders,
        const Order& order,
        std::string_view root,
        std::string_view parent = {});

    // The folder at path anywhere in the tree, or null.
    [[nodiscard]] const Iridium::AssetBrowserFolder* find(
        std::span<const Iridium::AssetBrowserFolder> folders,
        std::string_view path);

    // The saved order; empty when the file is missing or not schema 1.
    [[nodiscard]] Order load(const std::filesystem::path& path);

    // Writes the order, creating its directory; throws on failure.
    void save(const std::filesystem::path& path, const Order& order);

} // namespace AssetFolderOrder
