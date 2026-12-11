#pragma once

#include "assets/AssetCatalog.h"

#include <string_view>

#include <nlohmann/json.hpp>

namespace Iridium {
    struct CompiledTransparencyPolicy;
}

// Stable per-GUID transparency policy for material and model-primitive
// subassets: class, layer budget, priority and thin-sheet thickness, stored
// under "transparency_policies" in the source asset's import settings. A
// primitive policy overrides its material's. Changes need Apply and reimport.
namespace TransparencyPolicyEditor {

    // True for the asset types that carry an editable transparency policy.
    [[nodiscard]] bool isTarget(std::string_view assetType) noexcept;

    // Draws target's override, or the inherited defaults read-only when it has
    // none. cookedPolicy is target's cooked result when known. Returns true
    // when settings changed.
    bool draw(nlohmann::json& settings,
        const Iridium::AssetCatalogRecord& target,
        const Iridium::CompiledTransparencyPolicy* cookedPolicy);

} // namespace TransparencyPolicyEditor
