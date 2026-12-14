#include "editor/panels/windows/AssetDrawerView.h"

#include "assets/AssetManager.h"
#include "assets/thumbnail/AssetThumbnailService.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <string>

#include <imgui.h>

namespace AssetDrawerView {

    namespace {

        // One subasset card; records clicks and double-clicks in interaction.
        void drawCard(
            const Iridium::AssetCatalogRecord& record,
            Iridium::AssetManager* assetManager,
            Iridium::AssetBrowserDrawerSection section,
            Interaction& interaction) {
            using namespace Iridium;
            ImGui::PushID(
                record.guid.toString().c_str());
            void* thumbnail = assetManager
                ? assetManager->getEditorThumbnail(
                    record.guid)
                : nullptr;
            ImGui::BeginChild("model-content-card", ImVec2(132.0f, 154.0f),
                ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
            bool selected = false;
            if (thumbnail) {
                selected = ImGui::ImageButton("##content-thumbnail",
                    ImTextureRef(
                        reinterpret_cast<ImTextureID>(
                            thumbnail)),
                    ImVec2(104.0f, 96.0f));
            }
            else {
                selected = ImGui::Button(record.assetType.c_str(),
                    ImVec2(104.0f, 96.0f));
            }
            const std::string label =
                record.sourceKey.empty()
                ? record.displayName
                : std::filesystem::path(
                    record.sourceKey)
                    .filename().string();
            if (selected) {
                interaction.selected = &record;
            }
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                interaction.opened = &record;
            ImGui::TextWrapped("%s", label.c_str());
            ImGui::TextDisabled("%s", section ==
                    AssetBrowserDrawerSection::TransparentPrimitive
                ? "Transparent Primitive"
                : record.assetType == "iridium.model-primitive"
                    ? "Primitive" : "Material");
            const AssetDragKind kind =
                assetDragKindForType(
                    record.assetType);
            const AssetBrowserItem item{
                .record = record,
            };
            if (item.assignable() &&
                ImGui::BeginDragDropSource()) {
                const AssetDragPayloadBytes payload =
                    encodeAssetDragPayload({
                        .guid = record.guid,
                        .kind = kind,
                    });
                ImGui::SetDragDropPayload(
                    kAssetBrowserDragPayloadType.data(),
                    &payload, sizeof(payload));
                ImGui::TextUnformatted(
                    label.c_str());
                ImGui::TextDisabled(
                    "%s",
                    record.assetType.c_str());
                ImGui::EndDragDropSource();
            }
            ImGui::EndChild();
            ImGui::PopID();
        }

    } // namespace

    std::vector<Entry> collect(
        std::span<const Iridium::AssetCatalogRecord> records) {
        using namespace Iridium;
        std::vector<Entry> entries;
        for (const AssetCatalogRecord& record : records) {
            if (record.assetType == "iridium.material" ||
                record.assetType == "iridium.model-primitive") {
                entries.push_back({
                    .record = record,
                    .section = assetBrowserDrawerSection(record, false),
                });
            }
        }
        return entries;
    }

    void classify(std::vector<Entry>& entries,
        const Iridium::AssetThumbnailSourceDetail& detail,
        const Iridium::ModelAsset* runtimeModel) {
        using namespace Iridium;
        const auto transparentPolicy = [](const CompiledTransparencyPolicy& policy) {
            return policy.resolvedClass != TransparencyClass::None &&
                policy.resolvedClass != TransparencyClass::AlphaClip;
        };
        for (Entry& content : entries) {
            bool transparent = false;
            if (content.record.assetType == "iridium.model-primitive") {
                const auto found = std::ranges::find_if(
                    detail.transparencyDetails,
                    [&](const AssetThumbnailTransparencyDetail& value) {
                        return value.assetGuid == content.record.guid;
                    });
                if (found != detail.transparencyDetails.end()) {
                    transparent = transparentPolicy(found->policy);
                }
                else if (runtimeModel) {
                    transparent = std::ranges::any_of(runtimeModel->subMeshes,
                        [&](const SubMesh& primitive) {
                            return primitive.sourcePrimitiveGuid == content.record.guid &&
                                transparentPolicy(primitive.transparency);
                        });
                }
            }
            content.section = assetBrowserDrawerSection(content.record, transparent);
        }
    }

    void sort(std::vector<Entry>& entries) {
        std::ranges::sort(entries,
            [](const Entry& lhs, const Entry& rhs) {
                if (lhs.section != rhs.section) return lhs.section < rhs.section;
                return lhs.record.sourceKey < rhs.record.sourceKey;
            });
    }

    Interaction draw(std::span<const Entry> entries,
        Iridium::AssetManager* assetManager,
        std::vector<Iridium::AssetGuid>& visibleGuids) {
        Interaction interaction;
        if (ImGui::BeginChild("model-contents-horizontal",
                ImVec2(0.0f, 174.0f), ImGuiChildFlags_None,
                ImGuiWindowFlags_HorizontalScrollbar)) {
            static constexpr std::array sections{
                Iridium::AssetBrowserDrawerSection::Material,
                Iridium::AssetBrowserDrawerSection::ModelPrimitive,
                Iridium::AssetBrowserDrawerSection::TransparentPrimitive,
            };
            bool drewSection = false;
            const float visibleMinX = ImGui::GetWindowPos().x;
            const float visibleMaxX = visibleMinX + ImGui::GetWindowSize().x;
            for (const Iridium::AssetBrowserDrawerSection section : sections) {
                const bool sectionPresent = std::ranges::any_of(entries,
                    [section](const Entry& content) {
                        return content.section == section;
                    });
                if (!sectionPresent) continue;
                if (drewSection) {
                    ImGui::SameLine();
                    ImGui::Dummy(ImVec2(8.0f, 0.0f));
                    ImGui::SameLine();
                }
                ImGui::BeginGroup();
                ImGui::TextDisabled("%s",
                    Iridium::assetBrowserDrawerSectionLabel(section).data());
                bool drewRecord = false;
                for (const Entry& content : entries) {
                    if (content.section != section) continue;
                    if (drewRecord) ImGui::SameLine();
                    const float cardMinX = ImGui::GetCursorScreenPos().x;
                    const float cardMaxX = cardMinX + 132.0f;
                    if (cardMaxX >= visibleMinX && cardMinX <= visibleMaxX) {
                        visibleGuids.push_back(content.record.guid);
                        drawCard(content.record, assetManager, section, interaction);
                    }
                    else {
                        // Retain horizontal layout while avoiding child windows,
                        // image commands and thumbnail lookups for clipped cards.
                        ImGui::Dummy(ImVec2(132.0f, 154.0f));
                    }
                    drewRecord = true;
                }
                ImGui::EndGroup();
                drewSection = true;
            }
        }
        ImGui::EndChild();
        return interaction;
    }

} // namespace AssetDrawerView
