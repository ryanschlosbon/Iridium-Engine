// M9c C5d: the "Look" preset row above the Post: Grading fields (an InspectorPanel
// member kept out of InspectorPanel.cpp, which is near the file-size cap). Applying a
// look sets every override group to the look's values, as one undoable transaction
// across the selection; the fields below stay editable.
#include "InspectorPanel.h"

#include "editor/ColorLutPicker.h"
#include "editor/EditorSelectionState.h"
#include "editor/EditorTransactionService.h"
#include "imgui.h"
#include "renderer/color/ColorLooks.h"
#include "scene/components/PostProcessComponents.h"
#include "scene/runtime/PostProcessComponentFields.h"

#include <string>

void InspectorPanel::drawGradingLook(Iridium::EditorComponentDrawContext& context) {
    const auto looks = Iridium::Color::builtInLooks();
    int chosen = -1;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
    if (ImGui::BeginCombo("Look", "Apply a look...")) {
        for (int i = 0; i < static_cast<int>(looks.size()); ++i) {
            if (ImGui::Selectable(std::string(looks[i].name).c_str())) chosen = i;
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip("%s", std::string(looks[i].description).c_str());
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("Replaces every grading value below with a preset (undoable).\n"
            "Every control stays editable afterward.");
    // M9c C5c: the look LUT (the fields below hold its switch and strength).
    const auto* current = static_cast<const Iridium::PostGradingComponent*>(context.component);
    Iridium::AssetGuid lut = current->lut;
    const bool lutChanged = Iridium::drawColorLutPicker("Look LUT##grading", lut, assetCatalog_);
    ImGui::Separator();
    if ((chosen < 0 && !lutChanged) || !transactionService_) return;

    const Iridium::Color::ColorGrade look = chosen >= 0 ? looks[chosen].grade
        : Iridium::Color::ColorGrade{};
    const auto equal = [](const Iridium::PostGradingComponent& lhs,
        const Iridium::PostGradingComponent& rhs) {
        return Iridium::componentFieldsEqual(Iridium::postGradingFields(), &lhs, &rhs);
    };
    Iridium::EditorTransaction edit;
    edit.label = chosen >= 0 ? "Apply Look: " + std::string(looks[chosen].name)
        : std::string("Set Look LUT");
    const auto appendTarget = [&](Entity target) {
        auto* pool = context.registry.findPool<Iridium::PostGradingComponent>();
        if (!pool || !pool->has(target)) return;
        const Iridium::PostGradingComponent before = pool->get(target);
        Iridium::PostGradingComponent after = before;
        if (chosen >= 0) {
            // A look sets the controls; the component's LUT choice stays.
            Iridium::setPostGradingFromGrade(after, look);
            after.overrideLut = before.overrideLut;
            after.lut = before.lut;
            after.lutStrength = before.lutStrength;
        }
        if (lutChanged) {
            after.lut = lut;
            after.overrideLut = !lut.isNil();
        }
        if (!Iridium::postGradingValid(after) || equal(before, after)) return;
        edit.operations.push_back(Iridium::makeEditorValueOperation<
            Iridium::PostGradingComponent>("entity/post-grading",
                [&registry = context.registry, target]() -> Iridium::PostGradingComponent* {
                    auto* targetPool = registry.findPool<Iridium::PostGradingComponent>();
                    return targetPool && targetPool->has(target)
                        ? &targetPool->get(target) : nullptr;
                }, before, after, equal));
    };
    if (selection_->selected().empty()) appendTarget(context.entity);
    else for (Entity target : selection_->selected()) appendTarget(target);
    if (!edit.operations.empty()) (void)transactionService_->execute(std::move(edit));
}
