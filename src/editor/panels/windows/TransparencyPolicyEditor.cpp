#include "editor/panels/windows/TransparencyPolicyEditor.h"
#include "editor/panels/windows/AssetSettingsControls.h"
#include "editor/TransparencyAuthoringPresentation.h"

#include "material/TransparencyPolicy.h"

#include <array>
#include <cstdint>
#include <string>

#include <imgui.h>

namespace TransparencyPolicyEditor {

    namespace {

        using AssetSettingsControls::itemTooltip;
        using AssetSettingsControls::jsonStringControl;

        struct TransparencyLayerBudgetPresentation {
            const char* label;
            const char* value;
            const char* guidance;
            const char* tooltip;
            uint32_t interfaceCount;
            bool runtimeAvailable;
        };

        constexpr std::array kTransparencyLayerBudgets{
            TransparencyLayerBudgetPresentation{
                "Ordinary - 2 interfaces (one shell)",
                "ordinary2",
                "Use for normal closed glass: windows, lenses, bottles, and body panels with one entry and one exit.",
                "Default production tier. Stores one closed shell (entry + exit), has the lowest layered-glass cost, and is the right choice unless diagnostics show more interfaces are needed.",
                2u,
                true,
            },
            TransparencyLayerBudgetPresentation{
                "Hero - 4 interfaces (nested glass)",
                "hero4",
                "Use for important assets with two nested shells, such as a thick windshield assembly or glass inside glass.",
                "Hero tier. Stores up to two closed shells and has roughly twice Ordinary2 peel storage. Its nested capture, local composition, and scene resolve are active; use it only where Ordinary2 visibly loses an interface.",
                4u,
                true,
            },
            TransparencyLayerBudgetPresentation{
                "Cinematic - 8 interfaces (explicit)",
                "cinematic8",
                "Reserve for complex close-up glass where four interfaces demonstrably overflow and the shot justifies the cost.",
                "Cinematic tier. Stores up to four closed shells and can cost roughly four times Ordinary2 peel storage. Its bounded capture, local composition, and scene resolve are active, but it is never selected automatically; use it only after a Hero4 overflow is measured.",
                8u,
                true,
            },
        };

        size_t layerBudgetIndex(
            const nlohmann::json& policy) noexcept {
            const std::string quality = policy.value(
                "quality", std::string("ordinary2"));
            for (size_t index = 0;
                index < kTransparencyLayerBudgets.size(); ++index) {
                if (quality == kTransparencyLayerBudgets[index].value)
                    return index;
            }
            return 0u;
        }

    } // namespace

    bool isTarget(std::string_view assetType) noexcept {
        return assetType == "iridium.material" ||
            assetType == "iridium.model-primitive";
    }

    bool draw(
        nlohmann::json& settings,
        const Iridium::AssetCatalogRecord& target,
        const Iridium::CompiledTransparencyPolicy*
            cookedPolicy) {
        if (!settings.contains("transparency_policies") ||
            !settings["transparency_policies"].is_object()) {
            settings["transparency_policies"] = nlohmann::json::object();
        }
        nlohmann::json& policies = settings["transparency_policies"];
        const std::string targetGuid = target.guid.toString();
        bool overrideEnabled = policies.contains(targetGuid) &&
            policies[targetGuid].is_object();
        const Iridium::TransparencyAuthoringPresentation presentation =
            Iridium::describeTransparencyAuthoring(
                target.assetType == "iridium.model-primitive",
                cookedPolicy, overrideEnabled);
        bool changed = false;

        ImGui::SeparatorText("Transparency policy");
        ImGui::TextWrapped("Target: %s", target.displayName.c_str());
        ImGui::TextWrapped("Source locator: %s", target.sourceKey.c_str());
        ImGui::TextDisabled("%s policy | stable GUID %s",
            target.assetType == "iridium.model-primitive"
                ? "Primitive override" : "Material",
            targetGuid.c_str());
        if (target.assetType == "iridium.model-primitive") {
            ImGui::TextDisabled(
                "Primitive policy takes precedence over its material policy.");
            ImGui::TextWrapped(
                "Primitive locators identify geometry, not optical material. "
                "A Thin Glass override changes routing but cannot create missing "
                "transmission or repair metallic source values.");
        }
        else {
            ImGui::TextDisabled(
                "Material policy applies to its primitives unless a primitive override exists.");
        }

        if (presentation.cookedOpaquePrimitive) {
            ImGui::TextDisabled(
                "Cooked result: Opaque (transparency options collapsed).");
            ImGui::TextDisabled(
                "This primitive has no detected transparent material behavior.");
        }

        const char* overrideLabel = presentation.cookedOpaquePrimitive
            ? "Override opaque primitive transparency"
            : "Override inherited transparency policy";
        if (ImGui::Checkbox(overrideLabel,
                &overrideEnabled)) {
            if (overrideEnabled) {
                policies[targetGuid] = {
                    { "class", "auto" },
                    { "priority", 0 },
                    { "quality", "ordinary2" },
                    { "schema_version", 1 },
                    { "thin_sheet_thickness_m", 0.0 },
                };
            }
            else {
                policies.erase(targetGuid);
            }
            changed = true;
        }
        if (presentation.cookedOpaquePrimitive) {
            itemTooltip(
                "Advanced escape hatch for intentional art direction. Enabling it reveals the full policy editor, but routing alone cannot add alpha, transmission, or repair the source material.");
            if (!overrideEnabled) return changed;
            ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                "Opaque override active: choose an explicit class below to force transparent routing.");
        }
        else {
            itemTooltip(
                "Leave this off for the safe inherited defaults: Auto classification, Ordinary2 layered quality, priority zero, and zero fabricated thin-sheet thickness.");
        }

        if (target.assetType == "iridium.model-primitive" && overrideEnabled) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.2f, 1.0f));
            ImGui::TextWrapped("This primitive's transparency policy overrides its material's policy. "
                "Disable the override above to inherit the material policy.");
            ImGui::PopStyleColor();
        }

        nlohmann::json inheritedPolicy{
            { "class", "auto" },
            { "priority", 0 },
            { "quality", "ordinary2" },
            { "schema_version", 1 },
            { "thin_sheet_thickness_m", 0.0 },
        };
        nlohmann::json& policy = overrideEnabled
            ? policies[targetGuid] : inheritedPolicy;
        policy["schema_version"] = 1;

        static constexpr const char* classLabels[]{
            "Auto (recommended)",
            "Alpha Clip - binary cutout",
            "Sorted Surface - simple blend",
            "Thin Glass - sheet/window",
            "Layered Glass - closed volume",
            "Weighted OIT - dense approximate effect",
        };
        static constexpr const char* classValues[]{
            "auto", "alpha_clip", "sorted_surface", "thin_glass",
            "layered_glass", "weighted_oit",
        };
        ImGui::BeginDisabled(!overrideEnabled);
        changed |= jsonStringControl("Transparency class", policy, "class",
            classLabels, classValues);
        itemTooltip(
            "Auto inspects coverage, transmission, volume features, and validated mesh topology. Use explicit classes only to express intentional art direction; incompatible choices diagnose and fall back safely.");

        const std::string requestedClass = policy.value(
            "class", std::string("auto"));
        if (requestedClass == "auto") {
            ImGui::TextDisabled(
                "Auto: closed volume -> Layered Glass; transmission -> Thin Glass; ordinary blend -> Sorted Surface.");
        }
        else if (requestedClass == "layered_glass") {
            ImGui::TextDisabled(
                "Requires a consistently oriented closed manifold; invalid topology falls back to Thin Glass.");
        }
        else if (requestedClass == "thin_glass") {
            ImGui::TextDisabled(
                "Thin Glass requires the linked source material to carry "
                "transmission; this class does not synthesize an optical closure.");
        }
        else if (requestedClass == "weighted_oit") {
            ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                "Weighted OIT is approximate, non-refractive, and arrives in M6.7.");
        }

        size_t budgetIndex = layerBudgetIndex(policy);
        int selectedBudget = static_cast<int>(budgetIndex);
        std::array<const char*, kTransparencyLayerBudgets.size()> budgetLabels{};
        for (size_t index = 0; index < budgetLabels.size(); ++index)
            budgetLabels[index] = kTransparencyLayerBudgets[index].label;
        if (ImGui::Combo("Layer budget", &selectedBudget,
                budgetLabels.data(), static_cast<int>(budgetLabels.size()))) {
            budgetIndex = static_cast<size_t>(selectedBudget);
            policy["quality"] = kTransparencyLayerBudgets[budgetIndex].value;
            changed = true;
        }
        itemTooltip(kTransparencyLayerBudgets[budgetIndex].tooltip);
        const TransparencyLayerBudgetPresentation& budget =
            kTransparencyLayerBudgets[budgetIndex];
        ImGui::TextWrapped("%s", budget.guidance);
        ImGui::TextDisabled("Maximum stored interfaces: %u",
            budget.interfaceCount);
        if (!budget.runtimeAvailable) {
            ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                "This quality tier is authorable but not available in the active runtime.");
        }

        int priority = policy.value("priority", 0);
        if (ImGui::InputInt("Layer priority", &priority)) {
            policy["priority"] = priority;
            changed = true;
        }
        itemTooltip(
            "Higher signed priority wins when multiple layered-glass islands compete for the bounded atlas. Keep zero unless an important asset needs deterministic preference.");

        float thickness = policy.value("thin_sheet_thickness_m", 0.0f);
        if (ImGui::DragFloat("Thin-sheet thickness (m)", &thickness,
                0.001f, 0.0f, 1.0e6f, "%.4g m",
                ImGuiSliderFlags_Logarithmic |
                    ImGuiSliderFlags_AlwaysClamp)) {
            policy["thin_sheet_thickness_m"] = thickness;
            changed = true;
        }
        itemTooltip(
            "Only affects Thin Glass. Zero means an infinitesimal sheet with no fabricated absorption distance or lateral screen offset. Layered Glass measures thickness from paired geometry instead.");
        ImGui::EndDisabled();

        if (overrideEnabled) {
            if (ImGui::Button("Reset to inherited Auto")) {
                policies.erase(targetGuid);
                changed = true;
            }
            itemTooltip(
                "Removes this GUID override. The asset returns to Auto classification and Ordinary2 when layered glass is selected.");
        }
        return changed;
    }

} // namespace TransparencyPolicyEditor
