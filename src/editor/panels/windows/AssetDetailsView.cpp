#include "editor/panels/windows/AssetDetailsView.h"
#include "editor/panels/windows/AssetSettingsControls.h"

#include "assets/AssetManager.h"
#include "assets/thumbnail/AssetThumbnailService.h"
#include "material/TransparencyDiagnostics.h"

#include <algorithm>
#include <string>

#include <imgui.h>

namespace AssetDetailsView {

    namespace {

        using AssetSettingsControls::itemTooltip;

        const char* runtimeStateName(
            Iridium::RuntimeAssetState state) noexcept {
            using Iridium::RuntimeAssetState;
            switch (state) {
            case RuntimeAssetState::Missing: return "Missing";
            case RuntimeAssetState::Queued: return "Queued";
            case RuntimeAssetState::Ready: return "Ready";
            case RuntimeAssetState::ReadyWithError: return "Ready with error";
            case RuntimeAssetState::Failed: return "Failed";
            case RuntimeAssetState::Evicted: return "Evicted";
            }
            return "Unknown";
        }

        const char* dependencyTypeName(
            Iridium::AssetDependencyType type) noexcept {
            using Iridium::AssetDependencyType;
            switch (type) {
            case AssetDependencyType::SourceFile:
                return "Source";
            case AssetDependencyType::Asset:
                return "Asset";
            case AssetDependencyType::Tool:
                return "Tool";
            case AssetDependencyType::OptionalAsset:
                return "Optional asset";
            }
            return "Unknown";
        }

    } // namespace

    void drawSummary(const Iridium::AssetBrowserItem& item,
        Iridium::AssetManager* assetManager) {
        void* thumbnail = assetManager
            ? assetManager->
                getEditorDetailThumbnail(
                    item.record.guid)
            : nullptr;
        if (!thumbnail && assetManager) {
            thumbnail =
                assetManager->getEditorThumbnail(
                    item.record.guid);
        }
        const float previewSize =
            std::clamp(
                ImGui::GetContentRegionAvail().x,
                96.0f, 240.0f);
        if (thumbnail) {
            const float offset =
                (ImGui::GetContentRegionAvail().x -
                    previewSize) * 0.5f;
            if (offset > 0.0f) {
                ImGui::SetCursorPosX(
                    ImGui::GetCursorPosX() +
                    offset);
            }
            ImGui::Image(
                ImTextureRef(
                    reinterpret_cast<
                        ImTextureID>(thumbnail)),
                ImVec2(previewSize,
                    previewSize));
        }
        else {
            ImGui::TextDisabled(
                "Thumbnail is being prepared...");
        }
        ImGui::Separator();
        ImGui::TextWrapped(
            "%s",
            item.record.displayName.c_str());
        ImGui::TextDisabled(
            "%s",
            item.record.guid
                .toString().c_str());
        ImGui::TextWrapped(
            "%s",
            item.record.sourcePath.c_str());
        ImGui::Separator();
        ImGui::Text(
            "Importer: %s @ %u",
            item.record.importerId.c_str(),
            item.record.importerVersion);
        if (!item.record.sourceKey.empty()) {
            ImGui::TextWrapped(
                "Source key: %s",
                item.record.sourceKey.c_str());
        }
        if (!item.record.tags.empty()) {
            std::string tags;
            for (const std::string& tag :
                item.record.tags) {
                if (!tags.empty()) tags += ", ";
                tags += tag;
            }
            ImGui::TextWrapped(
                "Tags: %s", tags.c_str());
        }
        if (item.decoration.runtimeState) {
            ImGui::Text(
                "Runtime: %s",
                runtimeStateName(
                    *item.decoration
                        .runtimeState));
        }
        const std::string diagnostic =
            item.diagnosticSummary();
        if (!diagnostic.empty()) {
            ImGui::TextWrapped(
                "%s", diagnostic.c_str());
        }
    }

    void drawRuntime(const Iridium::RuntimeAssetSnapshot& runtime) {
        ImGui::SeparatorText("Live imported model");
        ImGui::Text("State: %s | revision %llu",
            runtimeStateName(runtime.state),
            static_cast<unsigned long long>(runtime.revision));
        if (!runtime.cookKey.empty()) {
            ImGui::TextWrapped("Active cook: %s",
                runtime.cookKey.c_str());
        }
        if (!runtime.pendingCookKey.empty()) {
            ImGui::TextWrapped("Pending cook: %s",
                runtime.pendingCookKey.c_str());
            ImGui::TextColored(
                ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                "The viewport is still showing the previous revision.");
        }
        else if (runtime.state ==
                Iridium::RuntimeAssetState::Ready) {
            ImGui::TextDisabled(
                "This cook is published in the viewport.");
        }
    }

    void drawCookedTransparency(
        const Iridium::AssetThumbnailTransparencyDetail& transparency) {
        const Iridium::TransparencyDiagnosticSummary
            transparencyDiagnostics =
                Iridium::describeTransparencyPolicy(
                    transparency.policy);
        ImGui::SeparatorText("Cooked transparency result");
        ImGui::Text("Requested: %s",
            Iridium::transparencyClassName(
                transparency.policy.requestedClass).data());
        ImGui::Text("Resolved: %s | quality: %s",
            Iridium::transparencyClassName(
                transparency.policy.resolvedClass).data(),
            Iridium::transparencyQualityName(
                transparency.policy.quality).data());
        ImGui::Text("Runtime pieces: %u",
            transparency.runtimePrimitiveCount);
        ImGui::Text("Route: %s",
            Iridium::transparencyExecutionRouteName(
                transparency.policy.resolvedClass).data());
        ImGui::Text("Topology: %s",
            Iridium::transparencyTopologyDiagnosticName(
                transparencyDiagnostics.topology).data());
        itemTooltip(
            Iridium::transparencyTopologyDiagnosticDescription(
                transparencyDiagnostics.topology).data());
        if (!transparency.uniformPolicy) {
            ImGui::TextColored(
                ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                "Connected runtime pieces resolved differently.");
        }
        if ((transparency.policy.flags &
                Iridium::CompiledTransparencyFallbackApplied) != 0u) {
            ImGui::TextColored(
                ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                "Requested class was incompatible; the safe resolved class is active.");
            ImGui::TextWrapped("Reason: %s",
                Iridium::transparencyFallbackReasonDescription(
                    transparencyDiagnostics.fallback).data());
        }
        else {
            ImGui::TextDisabled(
                "No compatibility fallback is active.");
        }
        if (transparencyDiagnostics.policySanitized) {
            ImGui::TextColored(
                ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                "Authored policy values were sanitized during cook.");
        }
    }

    void drawDependencies(const Iridium::AssetThumbnailSourceDetail& detail) {
        if (detail
                .dependencies.empty()) {
            ImGui::TextDisabled(
                "%s",
                detail.diagnostic.empty()
                ? "No cooked dependencies."
                : detail.diagnostic.c_str());
        }
        for (const Iridium::
                AssetDependency& dependency :
            detail
                .dependencies) {
            std::string identity =
                dependency.location;
            if (identity.empty() &&
                dependency.assetGuid) {
                identity =
                    dependency.assetGuid
                        ->toString();
            }
            ImGui::BulletText(
                "%s: %s",
                dependencyTypeName(
                    dependency.type),
                identity.c_str());
        }
    }

} // namespace AssetDetailsView
