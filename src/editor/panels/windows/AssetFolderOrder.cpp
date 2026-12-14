#include "editor/panels/windows/AssetFolderOrder.h"

#include "core/ProjectAssetRoots.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace AssetFolderOrder {

    std::string key(std::string_view root, std::string_view parent) {
        if (root.empty() || root == Iridium::kProjectAssetRootId) {
            return std::string(parent);
        }
        return std::string(root) + ":" + std::string(parent);
    }

    void apply(
        std::vector<Iridium::AssetBrowserFolder>& folders,
        const Order& order,
        std::string_view root,
        std::string_view parent) {
        const auto found = order.find(key(root, parent));
        if (found != order.end()) {
            const auto rank = [&found](std::string_view path) {
                const auto position = std::ranges::find(found->second, path);
                return position == found->second.end()
                    ? found->second.size()
                    : static_cast<size_t>(std::distance(
                        found->second.begin(), position));
            };
            std::ranges::stable_sort(folders,
                [&rank](const Iridium::AssetBrowserFolder& lhs,
                    const Iridium::AssetBrowserFolder& rhs) {
                    const size_t lhsRank = rank(lhs.path);
                    const size_t rhsRank = rank(rhs.path);
                    return lhsRank != rhsRank ? lhsRank < rhsRank
                        : lhs.name < rhs.name;
                });
        }
        for (auto& folder : folders) {
            apply(folder.children, order, root, folder.path);
        }
    }

    const Iridium::AssetBrowserFolder*
        find(
            std::span<const
                Iridium::AssetBrowserFolder> folders,
            std::string_view path) {
        for (const Iridium::AssetBrowserFolder&
                folder : folders) {
            if (folder.path == path) {
                return &folder;
            }
            if (const auto* nested =
                    find(
                        folder.children, path)) {
                return nested;
            }
        }
        return nullptr;
    }

    Order load(const std::filesystem::path& path) {
        Order order;
        std::ifstream input(path, std::ios::binary);
        if (!input) return order;
        const nlohmann::json document = nlohmann::json::parse(input, nullptr, false);
        if (!document.is_object() || document.value("schemaVersion", 0) != 1 ||
            !document.contains("parents") || !document["parents"].is_object()) {
            return order;
        }
        for (const auto& [parent, children] : document["parents"].items()) {
            if (!children.is_array()) continue;
            std::vector<std::string> paths;
            for (const auto& child : children) {
                if (child.is_string()) paths.push_back(child.get<std::string>());
            }
            order.insert_or_assign(parent, std::move(paths));
        }
        return order;
    }

    void save(const std::filesystem::path& path, const Order& order) {
        std::filesystem::create_directories(path.parent_path());
        nlohmann::json document{
            { "schemaVersion", 1 },
            { "parents", order },
        };
        std::ofstream output(path,
            std::ios::binary | std::ios::trunc);
        if (!output) throw std::runtime_error("Could not open folder order file");
        output << document.dump(2) << '\n';
        if (!output) throw std::runtime_error("Could not write folder order file");
    }

} // namespace AssetFolderOrder
