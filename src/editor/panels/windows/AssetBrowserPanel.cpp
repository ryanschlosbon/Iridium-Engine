#include "editor/panels/windows/AssetBrowserPanel.h"
#include "editor/panels/windows/AssetActivityStatusBar.h"
#include "editor/panels/windows/AssetDetailsView.h"
#include "editor/panels/windows/AssetFolderOrder.h"
#include "editor/panels/windows/AssetImportSettingsEditor.h"
#include "editor/panels/windows/AssetSettingsControls.h"
#include "editor/panels/windows/TransparencyPolicyEditor.h"
#include "material/TransparencyDiagnostics.h"

#include "assets/AssetCatalogService.h"
#include "core/ProjectAssetRoots.h"
#include "assets/AssetManager.h"
#include "assets/model/AssetModelPreparationService.h"
#include "assets/runtime/AssetRuntimeService.h"
#include "assets/thumbnail/AssetThumbnailService.h"
#include "editor/EditorSceneActions.h"
#include "editor/EditorAssetDocumentService.h"
#include "platform/FileDialog.h"
#include "scene/Components.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cfloat>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <map>
#include <span>
#include <stdexcept>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>

namespace {

    constexpr std::array<float, 5>
        kAssetThumbnailSizes{
            64.0f, 84.0f, 112.0f,
            148.0f, 192.0f,
        };

    using AssetSettingsControls::itemTooltip;

} // namespace

AssetBrowserPanel::AssetBrowserPanel(bool* open, Entity* selectedEntity,
    EditorUIState* uiState,
    const Iridium::AssetCatalog* catalog,
    Iridium::AssetCatalogService* catalogService,
    Iridium::AssetModelPreparationService*
        modelPreparationService,
    Iridium::AssetThumbnailService*
        thumbnailService,
    Iridium::AssetRuntimeService* runtimeService,
    Iridium::EditorAssetDocumentService* assetDocuments,
    Iridium::AssetActivityTracker* activity)
    : open_(open), selectedEntity_(selectedEntity),
      uiState_(uiState), model_(catalog),
      catalog_(catalog),
      catalogService_(catalogService),
      modelPreparationService_(modelPreparationService),
      thumbnailService_(thumbnailService),
      runtimeService_(runtimeService),
      assetDocuments_(assetDocuments),
      activity_(activity),
      settingsTransactions_(
          [catalogService](Iridium::AssetGuid rootGuid,
              nlohmann::json settings) {
              if (!catalogService) {
                  throw std::runtime_error(
                      "Asset catalog service is unavailable");
              }
              return catalogService->requestUpdateSettings(
                  rootGuid, std::move(settings));
          }) {
    folderOrderPath_ = std::filesystem::path(PROJECT_ROOT_DIR) /
        "out" / "editor" / "asset-browser-folder-order.json";
    loadFolderOrder();
}

void AssetBrowserPanel::openInAssetViewer(
    const Iridium::AssetBrowserItem& item) {
    if (!assetDocuments_) {
        actionDiagnostic_ = "Asset Viewer is unavailable.";
        return;
    }
    const Iridium::EditorAssetOpenResult result = assetDocuments_->open({
        .assetGuid = item.record.guid,
        .parentAssetGuid = item.record.parentGuid,
        .assetType = item.record.assetType,
        .displayName = item.record.displayName,
    });
    actionDiagnostic_ = result
        ? (result.reused ? "Asset Viewer tab activated." :
            "Asset opened in an isolated viewer.")
        : result.diagnostic;
}

void AssetBrowserPanel::selectItem(
    const Iridium::AssetBrowserItem& item) {
    if (!inspectedItem_ ||
        inspectedItem_->record.guid !=
            item.record.guid) {
        detailCacheRoot_.reset();
        detailCache_ = {};
    }
    inspectedItem_ = item;
    (void)model_.select(item.record.guid);
    if (uiState_) {
        uiState_->selectedAsset =
            Iridium::AssetDragPayload{
                .guid = item.record.guid,
                .kind =
                    Iridium::assetDragKindForType(
                        item.record.assetType),
            };
    }
}

void AssetBrowserPanel::requestAssetMove(
    Iridium::AssetGuid assetGuid,
    std::string_view destinationRoot,
    const std::filesystem::path&
        destinationDirectory) {
    if (!catalog_ || !catalogService_) {
        actionDiagnostic_ =
            "Project content operations are unavailable.";
        return;
    }
    const auto records =
        catalog_->recordsForGuid(assetGuid);
    const auto root =
        std::ranges::find_if(
            records,
            [](const Iridium::
                    AssetCatalogRecord& record) {
                return !record.parentGuid;
            });
    if (root == records.end()) {
        actionDiagnostic_ =
            "Imported materials and textures stay nested under their source model.";
        return;
    }
    if (root->assetRoot != destinationRoot) {
        // A cross-root move would relocate licensed local content into the
        // repository (or the reverse); import into the other root instead.
        actionDiagnostic_ = "Cannot move '" + root->displayName + "' from " +
            rootLabel(root->assetRoot) + " to " + rootLabel(destinationRoot) +
            ": assets move only within their own root. Import a copy instead.";
        return;
    }
    (void)catalogService_->requestMoveAsset(
        root->guid, destinationDirectory);
    actionDiagnostic_ =
        "Asset move queued.";
}

void AssetBrowserPanel::requestFolderMove(
    std::string_view sourceRoot,
    std::string_view sourceDirectory,
    std::string_view destinationRoot,
    const std::filesystem::path& destinationDirectory) {
    if (!catalogService_ || sourceDirectory.empty() || sourceRoot.empty()) {
        actionDiagnostic_ = "Folder move is unavailable.";
        return;
    }
    if (sourceRoot != destinationRoot) {
        actionDiagnostic_ = "Cannot move folder '" + std::string(sourceDirectory) +
            "' from " + rootLabel(sourceRoot) + " to " + rootLabel(destinationRoot) +
            ": folders move only within their own root.";
        return;
    }
    (void)catalogService_->requestMoveFolder(std::string(sourceRoot),
        std::filesystem::path(sourceDirectory), destinationDirectory);
    actionDiagnostic_ = "Folder move queued.";
}

void AssetBrowserPanel::loadFolderOrder() {
    folderOrder_ = AssetFolderOrder::load(folderOrderPath_);
}

void AssetBrowserPanel::saveFolderOrder() {
    try {
        AssetFolderOrder::save(folderOrderPath_, folderOrder_);
    }
    catch (const std::exception& exception) {
        actionDiagnostic_ = "Folder order could not be saved: " +
            std::string(exception.what());
    }
}

void AssetBrowserPanel::rebuildOrderedFolders() {
    for (RootSection& section : rootSections_) {
        section.orderedFolders = section.folders;
        AssetFolderOrder::apply(section.orderedFolders, folderOrder_, section.id);
    }
}

void AssetBrowserPanel::reorderFolderBefore(std::string_view root,
    std::string_view sourcePath, std::string_view targetPath) {
    if (sourcePath.empty() || targetPath.empty() || sourcePath == targetPath) {
        return;
    }
    const RootSection* section = rootSection(root);
    if (section == nullptr) return;
    const std::string sourceParent = std::filesystem::path(sourcePath)
        .parent_path().generic_string();
    const std::string targetParent = std::filesystem::path(targetPath)
        .parent_path().generic_string();
    if (sourceParent != targetParent) {
        actionDiagnostic_ =
            "Drop onto the folder to move it; reorder slots only accept siblings.";
        return;
    }
    const auto* parentFolder = sourceParent.empty()
        ? nullptr : AssetFolderOrder::find(section->folders, sourceParent);
    const auto siblings = parentFolder
        ? std::span<const Iridium::AssetBrowserFolder>(parentFolder->children)
        : std::span<const Iridium::AssetBrowserFolder>(section->folders);
    std::vector<std::string> order;
    order.reserve(siblings.size());
    for (const auto& sibling : siblings) order.push_back(sibling.path);
    const auto source = std::ranges::find(order, sourcePath);
    const auto target = std::ranges::find(order, targetPath);
    if (source == order.end() || target == order.end()) return;
    const std::string moved = *source;
    order.erase(source);
    const auto targetAfterErase = std::ranges::find(order, targetPath);
    order.insert(targetAfterErase, moved);
    folderOrder_.insert_or_assign(AssetFolderOrder::key(root, sourceParent), std::move(order));
    rebuildOrderedFolders();
    saveFolderOrder();
    actionDiagnostic_ = "Custom folder order saved.";
}

void AssetBrowserPanel::refreshDecorations() {
    std::map<Iridium::AssetGuid,
        Iridium::AssetBrowserDecoration>
        next;
    if (!runtimeService_) {
        if (!runtimeDecorations_.empty()) {
            runtimeDecorations_.clear();
            model_.clearDecorations();
        }
        return;
    }
    for (const Iridium::RuntimeAssetSnapshot& snapshot :
        runtimeService_->snapshots()) {
        next.insert_or_assign(
            snapshot.assetGuid,
            Iridium::AssetBrowserDecoration{
            .runtimeState = snapshot.state,
            .thumbnailState = Iridium::AssetThumbnailState::Unavailable,
            .diagnostic = snapshot.diagnostic,
        });
    }
    if (next == runtimeDecorations_) {
        return;
    }
    runtimeDecorations_ =
        std::move(next);
    model_.clearDecorations();
    for (const auto& [guid, decoration] :
        runtimeDecorations_) {
        model_.setDecoration(
            guid, decoration);
    }
}

void AssetBrowserPanel::drawItem(Registry& registry,
    Iridium::AssetManager* assetManager,
    const Iridium::AssetBrowserItem& item, bool grid) {
    using namespace Iridium;
    ImGui::PushID(item.record.guid.toString().c_str());
    const AssetDragKind kind = assetDragKindForType(item.record.assetType);
    const ImVec4 color = kind == AssetDragKind::Model
        ? ImVec4(0.18f, 0.34f, 0.52f, 1.0f)
        : kind == AssetDragKind::Material
            ? ImVec4(0.45f, 0.28f, 0.16f, 1.0f)
            : kind == AssetDragKind::Texture
                ? ImVec4(0.20f, 0.42f, 0.30f, 1.0f)
                : ImVec4(0.28f, 0.28f, 0.28f, 1.0f);
    void* thumbnail = assetManager
        ? assetManager->getEditorThumbnail(
            item.record.guid)
        : nullptr;
    const float thumbnailSize =
        kAssetThumbnailSizes[
            static_cast<size_t>(
                thumbnailSizeIndex_)];
    bool clicked = false;
    if (thumbnail) {
        clicked = ImGui::ImageButton(
            "##asset-thumbnail",
            ImTextureRef(static_cast<ImTextureID>(
                reinterpret_cast<uintptr_t>(
                    thumbnail))),
            grid
                ? ImVec2(thumbnailSize,
                    thumbnailSize)
                : ImVec2(44.0f, 44.0f));
    }
    else {
        ImGui::PushStyleColor(
            ImGuiCol_Button, color);
        clicked = ImGui::Button(
            grid ? item.record.assetType.c_str()
                 : item.record.displayName.c_str(),
            grid ? ImVec2(thumbnailSize,
                    thumbnailSize)
                 : ImVec2(180.0f, 0.0f));
        ImGui::PopStyleColor();
    }
    if (clicked) {
        selectItem(item);
    }
    if (ImGui::IsItemHovered() &&
        ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
        (kind == AssetDragKind::Model ||
            kind == AssetDragKind::Material)) {
        selectItem(item);
        openInAssetViewer(item);
    }
    if (ImGui::BeginPopupContextItem(
            "asset-context")) {
        if ((kind == AssetDragKind::Model ||
                kind == AssetDragKind::Material) &&
            ImGui::MenuItem("Open in Asset Viewer")) {
            openInAssetViewer(item);
        }
        ImGui::Separator();
        if (!item.record.parentGuid && item.record.status ==
                AssetCatalogStatus::Ready &&
            ImGui::MenuItem("Reimport")) {
            try {
                if (requestCurrentReimport(
                        item)) {
                    actionDiagnostic_ =
                        "Reimport queued.";
                    if (thumbnailService_) {
                        thumbnailService_
                            ->invalidate(
                                item.record.guid);
                    }
                }
                else {
                    actionDiagnostic_ =
                        "Reimport is already pending or unavailable.";
                }
            }
            catch (const std::exception&
                exception) {
                actionDiagnostic_ =
                    "Reimport failed: " +
                    std::string(
                        exception.what());
            }
        }
        if (!item.record.parentGuid && ImGui::MenuItem("Rename")) {
            openContentDialog(
                ContentDialogMode::RenameAsset,
                item.record.sourcePath,
                item.record.guid,
                std::filesystem::path(
                    item.record.sourcePath)
                    .stem().string());
        }
        if (!item.record.parentGuid && ImGui::MenuItem("Delete")) {
            openContentDialog(
                ContentDialogMode::DeleteAsset,
                item.record.sourcePath,
                item.record.guid);
        }
        ImGui::EndPopup();
    }

    if (item.assignable() && ImGui::BeginDragDropSource()) {
        const AssetDragPayloadBytes payload = encodeAssetDragPayload({
            .guid = item.record.guid,
            .kind = kind,
        });
        ImGui::SetDragDropPayload(kAssetBrowserDragPayloadType.data(),
            &payload, sizeof(payload));
        ImGui::TextUnformatted(item.record.displayName.c_str());
        ImGui::TextDisabled("%s", item.record.assetType.c_str());
        ImGui::EndDragDropSource();
    }
    if (kind == AssetDragKind::Model &&
        !item.record.parentGuid) {
        ImGui::SameLine();
        const bool expanded = drawerItem_ &&
            drawerItem_->record.guid == item.record.guid;
        if (ImGui::ArrowButton(
            "asset-drawer-toggle",
                expanded ? ImGuiDir_Down : ImGuiDir_Right)) {
            if (expanded) {
                drawerItem_.reset();
                invalidateDrawerCache();
            }
            else drawerItem_ = item;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Expand model materials and primitives in the horizontal strip.");
        }
    }
    if (grid) {
        ImGui::TextWrapped(
            "%s",
            item.record.displayName.c_str());
    }
    else if (thumbnail) {
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::TextUnformatted(
            item.record.displayName.c_str());
        ImGui::TextDisabled(
            "%s",
            item.record.assetType.c_str());
        ImGui::EndGroup();
    }
    if (item.decoration.thumbnailState ==
        Iridium::AssetThumbnailState::Queued) {
        ImGui::TextDisabled("Thumbnail...");
    }
    else if (item.decoration.thumbnailState ==
        Iridium::AssetThumbnailState::Failed) {
        ImGui::TextColored(
            ImVec4(0.95f, 0.45f, 0.35f, 1.0f),
            "Thumbnail failed");
    }
    const std::string diagnostic = item.diagnosticSummary();
    if (!diagnostic.empty() &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", diagnostic.c_str());
    }
    ImGui::PopID();
}

void AssetBrowserPanel::rebuildFolders() {
    foldersInitialized_ = true;
    const std::vector<Iridium::AssetRoot> roots = catalogService_
        ? catalogService_->roots()
        : std::vector<Iridium::AssetRoot>{
            Iridium::AssetRoot{ std::string(Iridium::kProjectAssetRootId), {} },
        };
    const std::vector<Iridium::AssetSourceDirectory> directories = catalog_
        ? catalog_->sourceDirectories()
        : std::vector<Iridium::AssetSourceDirectory>{};
    rootSections_.clear();
    for (const Iridium::AssetRoot& root : roots) {
        rootSections_.push_back({
            .id = root.id,
            .label = rootLabel(root.id),
            .path = root.path,
            .folders = Iridium::buildAssetBrowserFolders(directories, root.id),
        });
    }
    // A root that disappeared from the service leaves no stale selection.
    if (model_.assetRoot() && !rootSection(*model_.assetRoot())) {
        browse(std::nullopt, std::nullopt);
    }
    rebuildOrderedFolders();
}

const AssetBrowserPanel::RootSection* AssetBrowserPanel::rootSection(
    std::string_view id) const noexcept {
    for (const RootSection& section : rootSections_) {
        if (section.id == id) return &section;
    }
    return nullptr;
}

std::string AssetBrowserPanel::rootLabel(std::string_view id) const {
    if (id == Iridium::kProjectAssetRootId) return "Project";
    if (id == Iridium::kLocalAssetRootId) return "Local library";
    return std::string(id);
}

std::optional<std::string> AssetBrowserPanel::browseRoot() const {
    if (model_.assetRoot()) return model_.assetRoot();
    if (rootSections_.size() == 1) return rootSections_.front().id;
    return std::nullopt;
}

std::string AssetBrowserPanel::contentRoot() const {
    if (const auto root = browseRoot()) return *root;
    if (rootSection(Iridium::kLocalAssetRootId)) {
        return std::string(Iridium::kLocalAssetRootId);
    }
    return rootSections_.empty()
        ? std::string(Iridium::kProjectAssetRootId)
        : rootSections_.front().id;
}

std::string AssetBrowserPanel::contentDirectory() const {
    return browseRoot() ? model_.directory().value_or("") : std::string{};
}

void AssetBrowserPanel::browse(std::optional<std::string> root,
    std::optional<std::string> directory) {
    // With a single root the query keeps no root filter (today's behaviour).
    model_.setAssetRoot(rootSections_.size() > 1 ? std::move(root) : std::nullopt);
    model_.setDirectory(std::move(directory));
}

void AssetBrowserPanel::drawRootActions(const std::string& root) {
    if (ImGui::BeginPopupContextItem(
            ("asset-root-context##" + root).c_str())) {
        if (ImGui::MenuItem(
                "Import...")) {
            queueImportFromDialog(root);
        }
        if (ImGui::MenuItem(
                "New folder")) {
            openContentDialog(
                ContentDialogMode::
                    CreateFolder,
                {}, {}, {}, root);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Refresh") &&
            catalogService_) {
            (void)catalogService_
                ->requestRefresh();
            actionDiagnostic_ =
                "Catalog refresh queued.";
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload =
                ImGui::AcceptDragDropPayload(
                    Iridium::kAssetBrowserFolderDragPayloadType.data())) {
            const auto source = Iridium::decodeAssetFolderDragPayload(
                payload->DataType,
                std::span(static_cast<const std::byte*>(payload->Data),
                    static_cast<size_t>(payload->DataSize)));
            if (source) requestFolderMove(draggedFolderRoot_, *source, root, {});
        }
        if (const ImGuiPayload* payload =
                ImGui::AcceptDragDropPayload(
                    Iridium::
                        kAssetBrowserDragPayloadType
                            .data())) {
            const auto decoded =
                Iridium::
                    decodeAssetDragPayload(
                        payload->DataType,
                        std::span(
                            static_cast<
                                const std::byte*>(
                                payload->Data),
                            static_cast<size_t>(
                                payload->DataSize)));
            if (decoded &&
                catalogService_) {
                requestAssetMove(
                    decoded->guid, root, {});
            }
        }
        ImGui::EndDragDropTarget();
    }
}

void AssetBrowserPanel::drawAssetDrawer(
    const Iridium::AssetBrowserItem& root,
    Iridium::AssetManager* assetManager) {
    if (!catalog_) {
        ImGui::TextDisabled(
            "Catalog unavailable.");
        return;
    }
    ensureDrawerCache(root.record.guid, assetManager);
    ImGui::TextUnformatted(
        root.record.displayName.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Close subcar")) {
        drawerItem_.reset();
        invalidateDrawerCache();
        return;
    }
    ImGui::TextDisabled(
        "Selectable materials and model primitives - Shift+wheel or drag the scrollbar to browse");
    ImGui::Separator();
    drawerVisibleDemandGuids_.clear();
    if (drawerCacheContents_.empty()) {
        ImGui::TextDisabled("No imported materials or model primitives.");
        return;
    }
    const AssetDrawerView::Interaction interaction = AssetDrawerView::draw(
        drawerCacheContents_, assetManager, drawerVisibleDemandGuids_);
    if (interaction.selected) {
        selectItem({
            .record = *interaction.selected,
        });
    }
    if (interaction.opened)
        openInAssetViewer({.record = *interaction.opened});
}

void AssetBrowserPanel::invalidateDrawerCache() {
    drawerCacheRoot_.reset();
    drawerCacheRecords_.clear();
    drawerCacheContents_.clear();
    drawerCacheDetail_ = {};
    drawerVisibleDemandGuids_.clear();
    drawerCacheClassified_ = false;
    drawerCacheNextDetailProbeFrame_ = 0;
}

void AssetBrowserPanel::ensureDrawerCache(
    Iridium::AssetGuid rootGuid,
    Iridium::AssetManager* assetManager) {
    using namespace Iridium;
    bool sortNeeded = false;
    if (drawerCacheRoot_ != std::optional(rootGuid)) {
        invalidateDrawerCache();
        drawerCacheRoot_ = rootGuid;
        drawerCacheRecords_ = catalog_
            ? catalog_->recordsForSourceRoot(rootGuid)
            : std::vector<AssetCatalogRecord>{};
        drawerCacheContents_ = AssetDrawerView::collect(drawerCacheRecords_);
        sortNeeded = true;
    }

    if (thumbnailService_ &&
        ImGui::GetFrameCount() >= drawerCacheNextDetailProbeFrame_) {
        drawerCacheNextDetailProbeFrame_ = ImGui::GetFrameCount() + 30;
        AssetThumbnailSourceDetail detail =
            thumbnailService_->sourceDetail(rootGuid);
        if ((detail.available || !detail.diagnostic.empty()) &&
            (detail.sourceCookKey != drawerCacheDetail_.sourceCookKey ||
                detail.transparencyDetails !=
                    drawerCacheDetail_.transparencyDetails ||
                detail.diagnostic != drawerCacheDetail_.diagnostic)) {
            drawerCacheDetail_ = std::move(detail);
            drawerCacheClassified_ = false;
        }
    }
    if (!drawerCacheClassified_) {
        const std::shared_ptr<ModelAsset> runtimeModel = assetManager
            ? assetManager->findCookedModel(rootGuid) : nullptr;
        if (drawerCacheDetail_.available ||
            !drawerCacheDetail_.diagnostic.empty() || runtimeModel) {
            AssetDrawerView::classify(drawerCacheContents_, drawerCacheDetail_,
                runtimeModel.get());
            drawerCacheClassified_ = true;
            sortNeeded = true;
        }
    }
    if (sortNeeded) {
        AssetDrawerView::sort(drawerCacheContents_);
    }
}

void AssetBrowserPanel::drawFolders(
    const std::string& root,
    std::span<const
        Iridium::AssetBrowserFolder> folders) {
    for (const Iridium::AssetBrowserFolder&
        folder : folders) {
        ImGui::PushID(folder.path.c_str());
        ImGui::InvisibleButton("folder-order-before",
            ImVec2(-FLT_MIN, 4.0f));
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(
                    Iridium::kAssetBrowserFolderDragPayloadType.data())) {
                const auto source = Iridium::decodeAssetFolderDragPayload(
                    payload->DataType,
                    std::span(static_cast<const std::byte*>(payload->Data),
                        static_cast<size_t>(payload->DataSize)));
                if (source && draggedFolderRoot_ == root) {
                    pendingFolderReorder_ =
                        PendingFolderReorder{ root, *source, folder.path };
                }
                else if (source) {
                    actionDiagnostic_ =
                        "Folders reorder only among siblings in the same root.";
                }
            }
            ImGui::EndDragDropTarget();
        }
        ImGuiTreeNodeFlags flags =
            ImGuiTreeNodeFlags_OpenOnArrow |
            ImGuiTreeNodeFlags_SpanAvailWidth;
        if (model_.directory() ==
                std::optional(folder.path) &&
            browseRoot() == std::optional(root)) {
            flags |=
                ImGuiTreeNodeFlags_Selected;
        }
        if (folder.children.empty()) {
            flags |=
                ImGuiTreeNodeFlags_Leaf |
                ImGuiTreeNodeFlags_NoTreePushOnOpen;
        }
        const bool open =
            ImGui::TreeNodeEx(
                folder.path.c_str(),
                flags, "%s",
                folder.name.c_str());
        if (ImGui::IsItemClicked() &&
            !ImGui::IsItemToggledOpen()) {
            browse(root, folder.path);
        }
        if (ImGui::BeginDragDropSource()) {
            draggedFolderRoot_ = root;
            ImGui::SetDragDropPayload(
                Iridium::kAssetBrowserFolderDragPayloadType.data(),
                folder.path.c_str(), folder.path.size() + 1);
            ImGui::Text("Move folder: %s", folder.name.c_str());
            ImGui::TextDisabled("Drop onto a folder to nest it, or between siblings to reorder the tree.");
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginPopupContextItem(
                ("folder-context##" +
                    folder.path).c_str())) {
            if (ImGui::MenuItem(
                    "Import...")) {
                queueImportFromDialog(root, folder.path);
            }
            if (ImGui::MenuItem(
                    "New subfolder")) {
                openContentDialog(
                    ContentDialogMode::
                        CreateFolder,
                    folder.path, {}, {}, root);
            }
            if (ImGui::MenuItem("Rename")) {
                openContentDialog(
                    ContentDialogMode::
                        RenameFolder,
                    folder.path, {},
                    folder.name, root);
            }
            if (ImGui::MenuItem("Delete")) {
                openContentDialog(
                    ContentDialogMode::
                        DeleteFolder,
                    folder.path, {}, {}, root);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Refresh") &&
                catalogService_) {
                (void)catalogService_
                    ->requestRefresh();
                actionDiagnostic_ =
                    "Catalog refresh queued.";
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload =
                    ImGui::AcceptDragDropPayload(
                        Iridium::kAssetBrowserFolderDragPayloadType.data())) {
                const auto source = Iridium::decodeAssetFolderDragPayload(
                    payload->DataType,
                    std::span(static_cast<const std::byte*>(payload->Data),
                        static_cast<size_t>(payload->DataSize)));
                if (source) {
                    requestFolderMove(draggedFolderRoot_, *source,
                        root, folder.path);
                }
            }
            if (const ImGuiPayload* payload =
                    ImGui::AcceptDragDropPayload(
                        Iridium::
                            kAssetBrowserDragPayloadType
                                .data())) {
                const auto decoded =
                    Iridium::
                        decodeAssetDragPayload(
                            payload->DataType,
                            std::span(
                                static_cast<
                                    const std::byte*>(
                                    payload->Data),
                                static_cast<size_t>(
                                    payload->DataSize)));
                if (decoded &&
                    catalogService_) {
                    requestAssetMove(
                        decoded->guid, root,
                        folder.path);
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (open &&
            !folder.children.empty()) {
            drawFolders(root, folder.children);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
}

std::span<const Iridium::AssetBrowserFolder>
    AssetBrowserPanel::currentFolders() const {
    // The "All Assets" view of several roots shows no folder cards; the folder
    // pane lists each root's tree.
    const std::optional<std::string> root = browseRoot();
    const RootSection* section = root ? rootSection(*root) : nullptr;
    if (section == nullptr) return {};
    if (!model_.directory()) {
        return section->folders;
    }
    const auto* folder =
        AssetFolderOrder::find(
            section->folders,
            *model_.directory());
    return folder
        ? std::span<const
            Iridium::AssetBrowserFolder>(
                folder->children)
        : std::span<const
            Iridium::AssetBrowserFolder>{};
}

void AssetBrowserPanel::drawFolderItem(
    const Iridium::AssetBrowserFolder& folder,
    bool grid) {
    ImGui::PushID(
        folder.path.c_str());
    ImGui::PushStyleColor(
        ImGuiCol_Button,
        ImVec4(0.56f, 0.40f,
            0.12f, 1.0f));
    const float thumbnailSize =
        kAssetThumbnailSizes[
            static_cast<size_t>(
                thumbnailSizeIndex_)];
    const bool open =
        ImGui::Button(
            grid ? "Folder"
                 : folder.name.c_str(),
            grid
                ? ImVec2(thumbnailSize,
                    thumbnailSize)
                : ImVec2(180.0f, 0.0f));
    ImGui::PopStyleColor();
    // Folder cards belong to the browsed root (currentFolders()).
    const std::string root = contentRoot();
    if (open) {
        browse(root, folder.path);
    }
    if (ImGui::BeginDragDropSource()) {
        draggedFolderRoot_ = root;
        ImGui::SetDragDropPayload(
            Iridium::kAssetBrowserFolderDragPayloadType.data(),
            folder.path.c_str(), folder.path.size() + 1);
        ImGui::Text("Move folder: %s", folder.name.c_str());
        ImGui::EndDragDropSource();
    }
    if (ImGui::BeginPopupContextItem(
            "folder-item-context")) {
        if (ImGui::MenuItem("Open")) {
            browse(root, folder.path);
        }
        if (ImGui::MenuItem(
                "New subfolder")) {
            openContentDialog(
                ContentDialogMode::
                    CreateFolder,
                folder.path, {}, {}, root);
        }
        if (ImGui::MenuItem("Rename")) {
            openContentDialog(
                ContentDialogMode::
                    RenameFolder,
                folder.path, {},
                folder.name, root);
        }
        if (ImGui::MenuItem("Delete")) {
            openContentDialog(
                ContentDialogMode::
                    DeleteFolder,
                folder.path, {}, {}, root);
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload =
                ImGui::AcceptDragDropPayload(
                    Iridium::kAssetBrowserFolderDragPayloadType.data())) {
            const auto source = Iridium::decodeAssetFolderDragPayload(
                payload->DataType,
                std::span(static_cast<const std::byte*>(payload->Data),
                    static_cast<size_t>(payload->DataSize)));
            if (source) {
                requestFolderMove(draggedFolderRoot_, *source,
                    root, folder.path);
            }
        }
        if (const ImGuiPayload* payload =
                ImGui::AcceptDragDropPayload(
                    Iridium::
                        kAssetBrowserDragPayloadType
                            .data())) {
            const auto decoded =
                Iridium::
                    decodeAssetDragPayload(
                        payload->DataType,
                        std::span(
                            static_cast<
                                const std::byte*>(
                                payload->Data),
                            static_cast<size_t>(
                                payload->DataSize)));
            if (decoded) {
                requestAssetMove(
                    decoded->guid, root,
                    folder.path);
            }
        }
        ImGui::EndDragDropTarget();
    }
    if (grid) {
        ImGui::TextWrapped(
            "%s", folder.name.c_str());
    }
    ImGui::PopID();
}

void AssetBrowserPanel::queueImportFromDialog(
    std::optional<std::string> explicitRoot, std::string explicitDirectory) {
    if (!catalogService_ ||
        catalogService_->busy()) {
        return;
    }
    // An explicit target (a folder's or root's context menu), else the browsed
    // root and folder, else the local asset library when configured.
    const std::string root = explicitRoot ? *explicitRoot : contentRoot();
    const std::string directory = explicitRoot
        ? std::move(explicitDirectory) : contentDirectory();
    const RootSection* section = rootSection(root);
    const std::filesystem::path dialogDirectory =
        section && !section->path.empty()
        ? section->path
        : std::filesystem::path(PROJECT_ROOT_DIR) / "assets";
    constexpr std::array filters = {
        Iridium::FileDialogFilter{
            "Supported assets",
            "*.gltf;*.glb;*.png;*.jpg;*.jpeg;*.tga;*.bmp;*.hdr;*.irtest"
        },
        Iridium::FileDialogFilter{
            "All files", "*.*" },
    };
    if (const auto path =
            Iridium::openFileDialog(
                filters,
                dialogDirectory)) {
        (void)catalogService_
            ->requestImport(
                *path,
                root,
                directory);
        actionDiagnostic_ =
            (rootSections_.size() > 1
                ? "Import into " + rootLabel(root) + " queued."
                : std::string("Import queued.")) +
            " Open Window > Console for progress and errors.";
    }
}

void AssetBrowserPanel::
    drawAssetViewContextMenu() {
    if (!ImGui::BeginPopupContextWindow(
            "asset-view-context",
            ImGuiPopupFlags_MouseButtonRight |
            ImGuiPopupFlags_NoOpenOverItems)) {
        return;
    }
    ImGui::BeginDisabled(
        !catalogService_ ||
        catalogService_->busy());
    if (ImGui::MenuItem("Import...")) {
        queueImportFromDialog();
    }
    if (ImGui::MenuItem("New Folder")) {
        openContentDialog(
            ContentDialogMode::CreateFolder,
            contentDirectory(), {}, {}, contentRoot());
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Refresh")) {
        (void)catalogService_
            ->requestRefresh();
        actionDiagnostic_ =
            "Catalog refresh queued.";
    }
    ImGui::EndDisabled();
    ImGui::EndPopup();
}

void AssetBrowserPanel::openContentDialog(
    ContentDialogMode mode,
    std::filesystem::path path,
    Iridium::AssetGuid assetGuid,
    std::string_view initialName,
    std::string root) {
    contentDialogMode_ = mode;
    contentDialogPending_ = true;
    contentDialogPath_ =
        std::move(path);
    contentDialogRoot_ = root.empty() ? contentRoot() : std::move(root);
    contentDialogAssetGuid_ =
        assetGuid;
    contentDialogName_.fill('\0');
    std::memcpy(
        contentDialogName_.data(),
        initialName.data(),
        (std::min)(
            initialName.size(),
            contentDialogName_.size() - 1));
}

void AssetBrowserPanel::drawContentDialog() {
    if (contentDialogMode_ ==
        ContentDialogMode::None) {
        return;
    }
    const char* title = "";
    switch (contentDialogMode_) {
    case ContentDialogMode::CreateFolder:
        title = "Create Asset Folder";
        break;
    case ContentDialogMode::RenameFolder:
        title = "Rename Asset Folder";
        break;
    case ContentDialogMode::RenameAsset:
        title = "Rename Asset";
        break;
    case ContentDialogMode::DeleteFolder:
        title = "Delete Asset Folder";
        break;
    case ContentDialogMode::DeleteAsset:
        title = "Delete Asset";
        break;
    case ContentDialogMode::None:
        return;
    }
    if (contentDialogPending_) {
        ImGui::OpenPopup(title);
        contentDialogPending_ = false;
    }
    ImGui::SetNextWindowSize(
        ImVec2(470.0f, 0.0f),
        ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal(
            title, nullptr,
            ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    const bool deleting =
        contentDialogMode_ ==
            ContentDialogMode::DeleteFolder ||
        contentDialogMode_ ==
            ContentDialogMode::DeleteAsset;
    if (deleting) {
        if (contentDialogMode_ ==
            ContentDialogMode::DeleteFolder &&
            rootSections_.size() > 1) {
            ImGui::TextWrapped(
                "Delete '%s' from the physical %s folder?",
                contentDialogPath_
                    .generic_string().c_str(),
                rootLabel(contentDialogRoot_).c_str());
        }
        else {
            ImGui::TextWrapped(
                "Delete '%s' from the physical project assets folder?",
                contentDialogPath_
                    .generic_string().c_str());
        }
        ImGui::TextColored(
            ImVec4(1.0f, 0.55f,
                0.25f, 1.0f),
            "This removes project files and cannot be undone by the editor.");
        if (contentDialogMode_ ==
            ContentDialogMode::DeleteAsset) {
            ImGui::TextWrapped(
                "External imports are project-owned copies. "
                "The original file outside this project is never deleted.");
        }
    }
    else {
        const std::string location =
            (rootSections_.size() > 1 &&
                    contentDialogMode_ !=
                        ContentDialogMode::RenameAsset
                ? rootLabel(contentDialogRoot_) + " / "
                : std::string{}) +
            (contentDialogPath_.empty()
                ? std::string("Assets")
                : contentDialogPath_.generic_string());
        ImGui::TextWrapped(
            "%s", location.c_str());
        ImGui::InputText(
            contentDialogMode_ ==
                ContentDialogMode::CreateFolder
                ? "Folder name"
                : "New name",
            contentDialogName_.data(),
            contentDialogName_.size());
    }
    ImGui::Separator();
    ImGui::BeginDisabled(
        !catalogService_ ||
        catalogService_->busy() ||
        (!deleting &&
            contentDialogName_[0] == '\0'));
    if (ImGui::Button(
            deleting ? "Delete" : "Apply",
            ImVec2(110.0f, 0.0f))) {
        try {
            switch (contentDialogMode_) {
            case ContentDialogMode::CreateFolder:
                (void)catalogService_
                    ->requestCreateFolder(
                        contentDialogRoot_,
                        contentDialogPath_,
                        contentDialogName_.data());
                break;
            case ContentDialogMode::RenameFolder:
                (void)catalogService_
                    ->requestRenameFolder(
                        contentDialogRoot_,
                        contentDialogPath_,
                        contentDialogName_.data());
                break;
            case ContentDialogMode::RenameAsset:
                (void)catalogService_
                    ->requestRenameAsset(
                        contentDialogAssetGuid_,
                        contentDialogName_.data());
                break;
            case ContentDialogMode::DeleteFolder:
                (void)catalogService_
                    ->requestDeleteFolder(
                        contentDialogRoot_,
                        contentDialogPath_);
                break;
            case ContentDialogMode::DeleteAsset:
                (void)catalogService_
                    ->requestDeleteAsset(
                        contentDialogAssetGuid_);
                break;
            case ContentDialogMode::None:
                break;
            }
            actionDiagnostic_ =
                "Project content operation queued.";
            contentDialogMode_ =
                ContentDialogMode::None;
            ImGui::CloseCurrentPopup();
        }
        catch (const std::exception&
            exception) {
            actionDiagnostic_ =
                "Project content operation failed: " +
                std::string(
                    exception.what());
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(
            "Cancel",
            ImVec2(110.0f, 0.0f))) {
        contentDialogMode_ =
            ContentDialogMode::None;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void AssetBrowserPanel::drawResults(
    Registry& registry,
    Iridium::AssetManager* assetManager,
    Iridium::AssetBrowserPage& page,
    bool grid) {
    const ImGuiWindowFlags childFlags =
        ImGuiWindowFlags_HorizontalScrollbar;
    if (!ImGui::BeginChild(
            "asset-results",
            ImVec2(0.0f, -34.0f),
            ImGuiChildFlags_Borders,
            childFlags)) {
        ImGui::EndChild();
        return;
    }
    const auto visibleFolders =
        currentFolders();
    if (page.items.empty() &&
        visibleFolders.empty()) {
        ImGui::TextDisabled(
            "No assets match this folder and filter.");
        drawAssetViewContextMenu();
        ImGui::EndChild();
        return;
    }

    if (grid) {
        const float thumbnailSize =
            kAssetThumbnailSizes[
                static_cast<size_t>(
                    thumbnailSizeIndex_)];
        const float cardWidth =
            thumbnailSize + 52.0f;
        const float cardHeight =
            thumbnailSize + 70.0f;
        const int columns = std::max(
            1, static_cast<int>(
                ImGui::GetContentRegionAvail().x /
                cardWidth));
        if (ImGui::BeginTable(
                "asset-grid", columns,
                ImGuiTableFlags_SizingFixedFit)) {
            const int folderCount =
                static_cast<int>(
                    visibleFolders.size());
            const int totalItems =
                folderCount +
                static_cast<int>(
                    page.items.size());
            const int rowCount =
                (totalItems + columns - 1) /
                columns;
            ImGuiListClipper clipper;
            clipper.Begin(
                rowCount, cardHeight);
            while (clipper.Step()) {
                for (int row =
                        clipper.DisplayStart;
                    row <
                        clipper.DisplayEnd;
                    ++row) {
                    ImGui::TableNextRow(
                        ImGuiTableRowFlags_None,
                        cardHeight);
                    for (int column = 0;
                        column < columns;
                        ++column) {
                        const int index =
                            row * columns +
                            column;
                        if (index >=
                                totalItems) {
                            break;
                        }
                        ImGui::TableSetColumnIndex(
                            column);
                        if (index <
                                folderCount) {
                            const auto& folder =
                                visibleFolders[
                                    static_cast<
                                        size_t>(
                                        index)];
                            ImGui::PushID(
                                folder.path.c_str());
                            ImGui::BeginChild(
                                "folder-card",
                                ImVec2(
                                    cardWidth - 8.0f,
                                    cardHeight - 6.0f),
                                ImGuiChildFlags_Borders,
                                ImGuiWindowFlags_NoScrollbar);
                            drawFolderItem(
                                folder, true);
                            ImGui::EndChild();
                            ImGui::PopID();
                        }
                        else {
                            const auto& item =
                                page.items[
                                    static_cast<
                                        size_t>(
                                        index -
                                        folderCount)];
                            ImGui::PushID(
                                item.record.guid
                                    .toString()
                                    .c_str());
                            ImGui::BeginChild(
                                "asset-card",
                                ImVec2(
                                    cardWidth - 8.0f,
                                    cardHeight - 6.0f),
                                ImGuiChildFlags_Borders,
                                ImGuiWindowFlags_NoScrollbar);
                            drawItem(
                                registry,
                                assetManager,
                                item, true);
                            ImGui::EndChild();
                            ImGui::PopID();
                        }
                    }
                }
            }
            ImGui::EndTable();
        }
    }
    else {
        for (const auto& folder :
            visibleFolders) {
            drawFolderItem(
                folder, false);
            ImGui::Separator();
        }
        ImGuiListClipper clipper;
        clipper.Begin(
            static_cast<int>(
                page.items.size()),
            56.0f);
        while (clipper.Step()) {
            for (int index =
                    clipper.DisplayStart;
                index <
                    clipper.DisplayEnd;
                ++index) {
                drawItem(
                    registry,
                    assetManager,
                    page.items[
                        static_cast<
                            size_t>(index)],
                    false);
                ImGui::Separator();
            }
        }
    }
    drawAssetViewContextMenu();
    ImGui::EndChild();

    const uint64_t total =
        page.totalMatches.value_or(
            page.items.size());
    const uint64_t first = page.items.empty()
        ? 0 : page.offset + 1;
    const uint64_t last = std::min<uint64_t>(
        total,
        static_cast<uint64_t>(
            page.offset) +
            page.items.size());
    ImGui::BeginDisabled(
        page.offset == 0);
    if (ImGui::Button("Previous")) {
        model_.setOffset(
            page.offset >= page.limit
                ? page.offset - page.limit
                : 0);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(
        last >= total);
    if (ImGui::Button("Next")) {
        model_.setOffset(
            page.offset + page.limit);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled(
        "%llu-%llu of %llu",
        static_cast<unsigned long long>(
            first),
        static_cast<unsigned long long>(
            last),
        static_cast<unsigned long long>(
            total));
}

void AssetBrowserPanel::renderAssetParameters(Iridium::AssetGuid guid,
    Iridium::AssetManager* assetManager) {
    if (!catalog_) return;
    const auto records = catalog_->recordsForGuid(guid);
    if (records.empty()) return;
    const Iridium::AssetBrowserItem item{.record = records.front()};
    const auto* document = assetDocuments_ ? assetDocuments_->active() : nullptr;
    if (!document) return;
    if (thumbnailService_ && detailDemandAsset_ != std::optional(guid)) {
        thumbnailService_->setDetailDemand(catalog_->recordsForSourceRoot(document->presentationAssetGuid), guid);
        detailDemandAsset_ = guid;
    }
    std::erase_if(viewerDrafts_, [&](const auto& entry) { return !assetDocuments_->find(entry.first); });
    auto& draft = viewerDrafts_[document->assetGuid];
    if (draft.sessionSerial != document->sessionSerial) {
        draft = {};
        draft.sessionSerial = document->sessionSerial;
    }
    const auto swapDraft = [&] {
        std::swap(settingsGuid_, draft.guid);
        std::swap(settingsSource_, draft.source);
        std::swap(settingsDraft_, draft.settings);
        std::swap(settingsDirty_, draft.dirty);
        std::swap(actionDiagnostic_, draft.diagnostic);
    };
    swapDraft();
    drawDetails(&item, assetManager);
    if (settingsGuid_ && assetManager && !detailCache_.materialSources.empty()) {
        if (draft.historySource != settingsSource_) {
            const auto published = nlohmann::json::parse(settingsSource_, nullptr, false);
            if (published.is_object()) draft.history.reset(published);
            draft.historySource = settingsSource_;
        }
        draft.history.observe(settingsDraft_, ImGui::GetActiveID(),
            ImGui::GetCurrentContext()->ActiveIdIsJustActivated);
        ImGui::SeparatorText("Unapplied edit history");
        ImGui::BeginDisabled(!draft.history.canUndo() || settingsTransactions_.pending());
        if (ImGui::Button("Undo draft edit")) {
            if (auto value = draft.history.undo()) {
                settingsDraft_ = std::move(*value);
                settingsDirty_ = settingsDraft_ != nlohmann::json::parse(settingsSource_);
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!draft.history.canRedo() || settingsTransactions_.pending());
        if (ImGui::Button("Redo draft edit")) {
            if (auto value = draft.history.redo()) {
                settingsDraft_ = std::move(*value);
                settingsDirty_ = settingsDraft_ != nlohmann::json::parse(settingsSource_);
            }
        }
        ImGui::EndDisabled();
        if (ImGui::Button("Revert unapplied viewer edits")) {
            settingsSource_ = detailCache_.settingsJson;
            settingsDraft_ = nlohmann::json::parse(settingsSource_, nullptr, false);
            settingsDirty_ = false;
            draft.history.reset(settingsDraft_);
            draft.historySource = settingsSource_;
        }
        ImGui::TextWrapped("Parameters and route-preserving policy values preview privately. Changing coverage or transparency class requires Apply. Closing this document discards unapplied edits.");
        if (settingsDraft_.is_object())
            assetManager->requestMaterialPreview(document->assetGuid, *settingsGuid_,
                detailCache_.materialSources, settingsDraft_, detailCache_.sourceCookKey,
                nlohmann::json::parse(detailCache_.settingsJson));
        const auto diagnostic = assetManager->materialPreviewDiagnostic(document->assetGuid);
        if (!diagnostic.empty()) ImGui::TextWrapped("%s", diagnostic.c_str());
        if (const auto preview = assetManager->findMaterialPreview(document->assetGuid)) {
            std::optional<Iridium::CompiledTransparencyPolicy> displayed;
            bool mixed = false;
            for (const auto& part : preview->subMeshes) {
                const auto partGuid = item.record.assetType == "iridium.material"
                    ? part.materialGuid : part.sourcePrimitiveGuid;
                if (partGuid != guid) continue;
                if (!displayed) displayed = part.transparency;
                else mixed |= *displayed != part.transparency;
            }
            if (displayed) {
                ImGui::SeparatorText("Live preview policy");
                if (mixed) ImGui::TextWrapped("Rendered pieces use different policies; showing the first piece below.");
                ImGui::Text("Class: %s | quality: %s",
                    Iridium::transparencyClassName(displayed->resolvedClass).data(),
                    Iridium::transparencyQualityName(displayed->quality).data());
                ImGui::Text("Priority: %d | thin-sheet thickness: %.4g m",
                    displayed->priority, displayed->thinSheetThicknessMeters);
            }
        }
    }
    swapDraft();
}

void AssetBrowserPanel::syncSettingsDraft(
    Iridium::AssetGuid rootGuid,
    std::string_view settingsJson) {
    if (settingsGuid_ == std::optional(rootGuid) && settingsDirty_ && settingsSource_ != settingsJson) {
        actionDiagnostic_ = "Published settings changed while this draft was edited. Draft retained; Revert to reload published settings before applying.";
        return;
    }
    if (settingsGuid_ ==
            std::optional(rootGuid) &&
        settingsSource_ == settingsJson) {
        return;
    }
    const nlohmann::json parsed =
        nlohmann::json::parse(
            settingsJson.begin(),
            settingsJson.end(),
            nullptr, false);
    settingsGuid_ = rootGuid;
    settingsSource_ = settingsJson;
    settingsDraft_ =
        parsed.is_object()
        ? parsed
        : nlohmann::json::object();
    settingsDirty_ = false;
}

void AssetBrowserPanel::drawSettingsEditor(
    const Iridium::AssetBrowserItem& selected,
    Iridium::AssetGuid rootGuid,
    const Iridium::CompiledTransparencyPolicy*
        cookedTransparencyPolicy) {
    const bool changed = AssetImportSettingsEditor::draw(settingsDraft_,
        selected.record, detailCache_, cookedTransparencyPolicy);
    settingsDirty_ =
        settingsDirty_ || changed;

    const nlohmann::json publishedSettings =
        nlohmann::json::parse(settingsSource_, nullptr, false);
    const bool publishedSettingsAvailable = publishedSettings.is_object();
    const bool settingsJobBlocked = !catalogService_ ||
        catalogService_->busy() || settingsTransactions_.pending();

    if (AssetImportSettingsEditor::drawImporterUpgrade(selected.record,
            !settingsDirty_ && publishedSettingsAvailable &&
            !settingsJobBlocked)) {
        // An unchanged settings update reimports the source, which moves the
        // sidecar to the current importer and queues the recook (M8.0).
        try {
            (void)catalogService_->requestUpdateSettings(
                rootGuid, publishedSettings);
            actionDiagnostic_ = "Importer upgrade queued.";
        }
        catch (const std::exception& exception) {
            actionDiagnostic_ = std::string("Importer upgrade failed: ") +
                exception.what();
        }
    }

    ImGui::SeparatorText("Asset settings history");
    const bool canUndoSettings = !settingsDirty_ &&
        publishedSettingsAvailable && !settingsJobBlocked &&
        settingsTransactions_.canUndo(rootGuid);
    const bool canRedoSettings = !settingsDirty_ &&
        publishedSettingsAvailable && !settingsJobBlocked &&
        settingsTransactions_.canRedo(rootGuid);
    ImGui::BeginDisabled(!canUndoSettings);
    if (ImGui::Button("Undo settings")) {
        const auto result = settingsTransactions_.requestUndo(
            rootGuid, publishedSettings);
        actionDiagnostic_ = result
            ? "Settings undo queued; the previous cook will be restored."
            : "Settings undo failed: " + result.diagnostic;
    }
    ImGui::EndDisabled();
    itemTooltip(
        "Restores the previous successfully cooked settings document and reimports the asset. History advances only after that cook succeeds.");
    ImGui::SameLine();
    ImGui::BeginDisabled(!canRedoSettings);
    if (ImGui::Button("Redo settings")) {
        const auto result = settingsTransactions_.requestRedo(
            rootGuid, publishedSettings);
        actionDiagnostic_ = result
            ? "Settings redo queued; the later cook will be restored."
            : "Settings redo failed: " + result.diagnostic;
    }
    ImGui::EndDisabled();
    itemTooltip(
        "Reapplies the next successfully cooked settings document. External settings changes invalidate divergent history instead of being overwritten.");
    ImGui::TextDisabled(
        "Undo/redo is scoped to this source asset and never dirties scene history.");

    ImGui::BeginDisabled(
        !settingsDirty_ || !publishedSettingsAvailable ||
        settingsJobBlocked);
    if (ImGui::Button(
            "Apply and reimport")) {
        const auto result = settingsTransactions_.requestApply(
            rootGuid,
            selected.record.assetType == "iridium.material"
                ? "Edit material parameters and policy"
                : TransparencyPolicyEditor::isTarget(selected.record.assetType)
                ? "Edit transparency policy"
                : "Edit import settings",
            publishedSettings,
            settingsDraft_);
        if (result) {
            actionDiagnostic_ = result.outcome == Iridium::
                    EditorAssetSettingsTransactionOutcome::NoChange
                ? "Settings already match the published cook."
                : "Settings update queued.";
            settingsDirty_ = false;
        }
        else {
            actionDiagnostic_ =
                "Settings update failed: " +
                result.diagnostic;
        }
    }
    ImGui::EndDisabled();
}

bool AssetBrowserPanel::requestCurrentReimport(
    const Iridium::AssetBrowserItem& selected) {
    const Iridium::AssetGuid rootGuid =
        selected.record.parentGuid.value_or(
            selected.record.guid);
    if (modelPreparationService_ &&
        catalog_) {
        const std::vector<
            Iridium::AssetCatalogRecord>
            records =
                catalog_->recordsForGuid(
                    rootGuid);
        const auto root =
            std::ranges::find_if(
                records,
                [](const Iridium::
                    AssetCatalogRecord&
                    record) {
                    return !record.parentGuid &&
                        record.assetType ==
                            "iridium.model" &&
                        record.status ==
                            Iridium::
                            AssetCatalogStatus::
                                Ready;
                });
        if (root != records.end()) {
            return modelPreparationService_
                ->request(*root);
        }
    }
    return runtimeService_ &&
        runtimeService_->requestReimport(
            rootGuid);
}

void AssetBrowserPanel::drawDetails(
    const Iridium::AssetBrowserItem*
        selected,
    Iridium::AssetManager* assetManager) {
    if (!selected) {
        ImGui::TextDisabled(
            "Select an asset to inspect it.");
        return;
    }
    AssetDetailsView::drawSummary(*selected, assetManager);

    const Iridium::AssetGuid rootGuid =
        selected->record.parentGuid
            .value_or(
                selected->record.guid);
    if (runtimeService_) {
        const std::optional<Iridium::RuntimeAssetSnapshot>
            runtime = runtimeService_->snapshot(rootGuid);
        if (runtime) AssetDetailsView::drawRuntime(*runtime);
    }
    if (thumbnailService_) {
        if (detailCacheRoot_ !=
                std::optional(rootGuid)) {
            detailCacheRoot_ =
                rootGuid;
            detailCache_ = {};
        }
        if (!detailCache_.available &&
            detailCache_.diagnostic.empty()) {
            detailCache_ =
                thumbnailService_
                    ->sourceDetail(rootGuid);
        }
        if (detailCache_.available) {
            const Iridium::CompiledTransparencyPolicy*
                cookedTransparencyPolicy = nullptr;
            const auto transparency =
                std::ranges::find_if(
                    detailCache_.transparencyDetails,
                    [&selected](const Iridium::
                            AssetThumbnailTransparencyDetail& detail) {
                        return detail.assetGuid ==
                            selected->record.guid;
                    });
            if (transparency !=
                    detailCache_.transparencyDetails.end()) {
                cookedTransparencyPolicy = &transparency->policy;
                AssetDetailsView::drawCookedTransparency(*transparency);
            }
            syncSettingsDraft(
                rootGuid,
                detailCache_.settingsJson);
            if (ImGui::CollapsingHeader(
                    "Import settings",
                    ImGuiTreeNodeFlags_DefaultOpen)) {
                drawSettingsEditor(
                    *selected, rootGuid,
                    cookedTransparencyPolicy);
            }
            if (!selected->record.parentGuid && ImGui::CollapsingHeader(
                    "Dependencies")) {
                AssetDetailsView::drawDependencies(detailCache_);
            }
        }
        else {
            ImGui::TextDisabled(
                "Loading import settings and dependencies...");
        }
    }

    const bool canReimport =
        (runtimeService_ ||
            modelPreparationService_) &&
        selected->record.status ==
            Iridium::AssetCatalogStatus::Ready;
    ImGui::BeginDisabled(!canReimport);
    if (ImGui::Button("Reimport")) {
        try {
            const bool queued =
                requestCurrentReimport(
                    *selected);
            if (queued) {
                actionDiagnostic_ =
                    "Reimport queued.";
                if (thumbnailService_) {
                    thumbnailService_
                        ->invalidate(
                            rootGuid);
                }
                detailCacheRoot_.reset();
                detailCache_ = {};
            }
            else {
                actionDiagnostic_ =
                    "Reimport is already pending or unavailable.";
            }
        }
        catch (const std::exception&
            exception) {
            actionDiagnostic_ =
                "Reimport failed: " +
                std::string(exception.what());
        }
    }
    ImGui::EndDisabled();
    ImGui::TextWrapped(
        "Drag models into the Scene Viewport, Scene Hierarchy, or Mesh component. "
        "The Create menu adds the currently selected model.");
}

void AssetBrowserPanel::clearThumbnailDemand() {
    if (!thumbnailService_ ||
        thumbnailDemandCleared_) {
        return;
    }
    thumbnailService_->setDemand(
        std::span<const
            Iridium::AssetCatalogRecord>{});
    thumbnailService_->setDetailDemand(
        std::span<const
            Iridium::AssetCatalogRecord>{},
        std::nullopt);
    detailDemandAsset_.reset();
    detailCacheRoot_.reset();
    detailCache_ = {};
    thumbnailDemandAssets_.clear();
    thumbnailDemandCleared_ = true;
}

void AssetBrowserPanel::OnImGuiRender(Registry& registry,
    Iridium::AssetManager* assetManager) {
    if (!open_ || !*open_) {
        clearThumbnailDemand();
        return;
    }
    if (!ImGui::Begin(
            "Asset Browser", open_,
            ImGuiWindowFlags_NoScrollbar |
                ImGuiWindowFlags_NoScrollWithMouse)) {
        ImGui::End();
        clearThumbnailDemand();
        return;
    }
    thumbnailDemandCleared_ = false;

    if (catalogService_) {
        for (const Iridium::AssetCatalogJobResult& result :
            catalogService_->takeResults()) {
            const Iridium::EditorAssetSettingsTransactionResult
                settingsTransaction = settingsTransactions_.complete(
                    result.serial, result.succeeded,
                    result.diagnostic);
            const bool matchedSettingsTransaction =
                settingsTransaction.outcome != Iridium::
                    EditorAssetSettingsTransactionOutcome::
                        IgnoredCompletion;
            if (result.succeeded) {
                foldersInitialized_ = false;
                thumbnailDemandAssets_.clear();
                inspectedItem_.reset();
                if (thumbnailService_) {
                    thumbnailService_->
                        setDetailDemand(
                            std::span<const
                                Iridium::
                                    AssetCatalogRecord>{},
                            std::nullopt);
                }
                detailDemandAsset_.reset();
                detailCacheRoot_.reset();
                detailCache_ = {};
                invalidateDrawerCache();
                model_.invalidate();
                if (result.kind ==
                    Iridium::AssetCatalogJobKind::Import) {
                    actionDiagnostic_ =
                        "Imported " +
                        result.sourcePath
                            .filename().string() +
                        (result.assetGuid
                            ? " as " +
                                result.assetGuid
                                    ->toString() +
                                "."
                            : ".");
                }
                else if (result.kind ==
                    Iridium::AssetCatalogJobKind::
                        UpdateSettings) {
                    if (matchedSettingsTransaction &&
                        settingsTransaction.action == Iridium::
                            EditorAssetSettingsTransactionAction::Undo) {
                        actionDiagnostic_ =
                            "Asset settings undo cooked successfully; live publication queued.";
                    }
                    else if (matchedSettingsTransaction &&
                        settingsTransaction.action == Iridium::
                            EditorAssetSettingsTransactionAction::Redo) {
                        actionDiagnostic_ =
                            "Asset settings redo cooked successfully; live publication queued.";
                    }
                    else {
                        actionDiagnostic_ =
                            "Import settings applied; model recook and live publication queued.";
                    }
                    if (result.assetGuid &&
                        thumbnailService_) {
                        thumbnailService_->invalidate(
                            *result.assetGuid);
                    }
                    if (result.assetGuid &&
                        modelPreparationService_ &&
                        catalog_) {
                        try {
                            const auto records =
                                catalog_->recordsForGuid(
                                    *result.assetGuid);
                            const auto model =
                                std::ranges::find_if(
                                    records,
                                    [](const Iridium::
                                        AssetCatalogRecord&
                                        record) {
                                        return !record.parentGuid &&
                                            record.assetType ==
                                                "iridium.model" &&
                                            record.status ==
                                                Iridium::
                                                AssetCatalogStatus::
                                                    Ready;
                                    });
                            if (model != records.end() &&
                                !modelPreparationService_
                                    ->pending(
                                        model->guid)) {
                                (void)modelPreparationService_
                                    ->request(*model);
                            }
                        }
                        catch (const std::exception&
                            exception) {
                            actionDiagnostic_ +=
                                " Runtime preparation could not be queued: " +
                                std::string(
                                    exception.what());
                        }
                    }
                    settingsSource_.clear();
                }
                else {
                    actionDiagnostic_ =
                        result.kind ==
                            Iridium::AssetCatalogJobKind::
                                Refresh
                        ? "Catalog refreshed."
                        : "Project content updated.";
                    model_.setDirectory(
                        std::nullopt);
                }
            }
            else {
                if (matchedSettingsTransaction &&
                    settingsTransaction.action == Iridium::
                        EditorAssetSettingsTransactionAction::Apply &&
                    settingsGuid_ == std::optional(
                        settingsTransaction.rootGuid)) {
                    settingsDirty_ = true;
                }
                actionDiagnostic_ =
                    result.cancelled
                    ? "Asset catalog operation cancelled."
                    : "Asset catalog operation failed: " +
                        result.diagnostic +
                        " See Window > Console for details.";
            }
        }
    }
    const bool catalogBusy =
        catalogService_ && catalogService_->busy();
    ImGui::BeginDisabled(!catalogService_ || catalogBusy);
    if (ImGui::Button("Import...")) {
        queueImportFromDialog();
    }
    ImGui::SameLine();
    if (ImGui::Button("New Folder")) {
        openContentDialog(
            ContentDialogMode::CreateFolder,
            contentDirectory(), {}, {}, contentRoot());
    }
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) {
        (void)catalogService_->requestRefresh();
        actionDiagnostic_ = "Catalog refresh queued.";
    }
    ImGui::EndDisabled();
    if (catalogBusy) {
        ImGui::SameLine();
        ImGui::TextDisabled("Working...");
    }
    ImGui::SameLine();
    if (ImGui::Button("Folders")) {
        if (ImGui::GetWindowWidth() <
            760.0f) {
            ImGui::OpenPopup(
                "asset-folders-popup");
        }
        else {
            showFolderPanel_ =
                !showFolderPanel_;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Details")) {
        if (ImGui::GetWindowWidth() <
            1120.0f) {
            ImGui::OpenPopup(
                "asset-details-popup");
        }
        else {
            showDetailsPanel_ =
                !showDetailsPanel_;
        }
    }

    ImGui::Separator();
    bool grid =
        model_.layout() ==
        Iridium::AssetBrowserLayout::Grid;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint(
            "##asset-search",
            "Search names, paths, tags, and GUIDs",
            search_.data(),
            search_.size())) {
        model_.setText(
            search_.data());
    }
    if (ImGui::BeginTable(
            "asset-toolbar", 4,
            ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableSetupColumn(
            "Type");
        ImGui::TableSetupColumn(
            "Status");
        ImGui::TableSetupColumn(
            "Zoom");
        ImGui::TableSetupColumn(
            "Layout");
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::SetNextItemWidth(-FLT_MIN);
    constexpr const char* typeNames[] = {
        "All types", "Meshes / Models", "Materials", "Model primitives",
        "Textures", "HDRI environments", "Look LUTs",
    };
    if (ImGui::Combo("##asset-type", &typeFilter_, typeNames,
        static_cast<int>(std::size(typeNames)))) {
        constexpr const char* types[] = {
            "", "iridium.model", "iridium.material",
            "iridium.model-primitive", "iridium.texture",
            "iridium.environment", "iridium.color-lut",   // M9c C5c
        };
        model_.setAssetType(typeFilter_ == 0 ? std::nullopt
            : std::optional<std::string>(types[typeFilter_]));
    }
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-FLT_MIN);
    constexpr const char* statusNames[] = {
        "All status", "Ready", "Missing source", "Duplicate GUID",
    };
    if (ImGui::Combo("##asset-status", &statusFilter_, statusNames,
        static_cast<int>(std::size(statusNames)))) {
        model_.setStatus(statusFilter_ == 0 ? std::nullopt
            : std::optional(static_cast<Iridium::AssetCatalogStatus>(
                statusFilter_ - 1)));
    }
        ImGui::TableSetColumnIndex(2);
        ImGui::BeginDisabled(
            !grid ||
            thumbnailSizeIndex_ == 0);
        if (ImGui::Button("-")) {
            --thumbnailSizeIndex_;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled(
            "Zoom %d",
            thumbnailSizeIndex_ + 1);
        ImGui::SameLine();
        ImGui::BeginDisabled(
            !grid ||
            thumbnailSizeIndex_ ==
                static_cast<int>(
                    kAssetThumbnailSizes.size()) -
                    1);
        if (ImGui::Button("+")) {
            ++thumbnailSizeIndex_;
        }
        ImGui::EndDisabled();
        ImGui::TableSetColumnIndex(3);
    if (ImGui::Button(grid ? "List" : "Grid")) {
        model_.setLayout(grid ? Iridium::AssetBrowserLayout::List
                              : Iridium::AssetBrowserLayout::Grid);
        grid = !grid;
    }
        ImGui::EndTable();
    }

    if (!foldersInitialized_) {
        rebuildFolders();
    }
    refreshDecorations();
    Iridium::AssetBrowserPage& page =
        model_.refresh();
    if (thumbnailService_) {
        std::vector<Iridium::AssetGuid> demandedAssets;
        demandedAssets.reserve(page.items.size() +
            drawerVisibleDemandGuids_.size() + 1u);
        for (const Iridium::AssetBrowserItem&
            item : page.items) {
            demandedAssets.push_back(item.record.guid);
        }
        if (inspectedItem_) {
            demandedAssets.push_back(inspectedItem_->record.guid);
        }
        const bool drawerVisible = drawerItem_.has_value();
        if (drawerVisible && catalog_) {
            ensureDrawerCache(drawerItem_->record.guid, assetManager);
            demandedAssets.insert(demandedAssets.end(),
                drawerVisibleDemandGuids_.begin(),
                drawerVisibleDemandGuids_.end());
        }
        std::ranges::sort(demandedAssets);
        const auto uniqueEnd = std::ranges::unique(demandedAssets).begin();
        demandedAssets.erase(uniqueEnd, demandedAssets.end());
        if (demandedAssets !=
            thumbnailDemandAssets_) {
            std::map<Iridium::AssetGuid, Iridium::AssetCatalogRecord> demandByGuid;
            for (const Iridium::AssetBrowserItem& item : page.items)
                demandByGuid.insert_or_assign(item.record.guid, item.record);
            if (inspectedItem_)
                demandByGuid.insert_or_assign(inspectedItem_->record.guid,
                    inspectedItem_->record);
            if (drawerVisible) {
                for (const auto& record : drawerCacheRecords_) {
                    if (std::ranges::binary_search(demandedAssets, record.guid))
                        demandByGuid.insert_or_assign(record.guid, record);
                }
            }
            std::vector<Iridium::AssetCatalogRecord> visibleRecords;
            visibleRecords.reserve(demandByGuid.size());
            for (const auto& [guid, record] : demandByGuid) {
                (void)guid;
                visibleRecords.push_back(record);
            }
            thumbnailService_->setDemand(
                visibleRecords);
            thumbnailDemandAssets_ =
                std::move(demandedAssets);
        }
        std::vector<Iridium::AssetGuid>
            visibleGuids;
        visibleGuids.reserve(
            page.items.size());
        for (const auto& item :
            page.items) {
            visibleGuids.push_back(
                item.record.guid);
        }
        const auto thumbnailInfo =
            thumbnailService_->info(
                visibleGuids);
        for (size_t itemIndex = 0;
            itemIndex < page.items.size();
            ++itemIndex) {
            Iridium::AssetBrowserItem& item =
                page.items[itemIndex];
            const Iridium::AssetThumbnailInfo&
                info =
                    thumbnailInfo[itemIndex];
            switch (info.status) {
            case Iridium::AssetThumbnailStatus::
                    Pending:
            case Iridium::AssetThumbnailStatus::
                    Prepared:
                item.decoration.thumbnailState =
                    Iridium::AssetThumbnailState::
                        Queued;
                break;
            case Iridium::AssetThumbnailStatus::
                    Ready:
                item.decoration.thumbnailState =
                    Iridium::AssetThumbnailState::
                        Ready;
                break;
            case Iridium::AssetThumbnailStatus::
                    Failed:
                item.decoration.thumbnailState =
                    Iridium::AssetThumbnailState::
                        Failed;
                if (!info.diagnostic.empty() &&
                    item.decoration.diagnostic.find(
                        info.diagnostic) ==
                        std::string::npos) {
                    if (!item.decoration
                            .diagnostic.empty()) {
                        item.decoration
                            .diagnostic += '\n';
                    }
                    item.decoration.diagnostic +=
                        info.diagnostic;
                }
                break;
            case Iridium::AssetThumbnailStatus::
                    Unavailable:
                break;
            }
            model_.setDecoration(
                item.record.guid,
                item.decoration);
        }
    }
    const Iridium::AssetBrowserItem*
        selected = inspectedItem_
        ? &*inspectedItem_
        : nullptr;
    if (thumbnailService_) {
        if (assetDocuments_ && assetDocuments_->active()) {
            // The floating viewer owns the detail worker's demand while open;
            // keep browser selection independent without cancelling that work.
        }
        else if (selected && catalog_) {
            if (detailDemandAsset_ !=
                    std::optional(
                        selected->record.guid)) {
                const Iridium::AssetGuid root =
                    selected->record.parentGuid
                        .value_or(
                            selected->record.guid);
                const auto records =
                    catalog_
                        ->recordsForSourceRoot(
                            root);
                thumbnailService_->
                    setDetailDemand(
                        records,
                        selected->record.guid);
                detailDemandAsset_ =
                    selected->record.guid;
            }
        }
        else if (detailDemandAsset_) {
            thumbnailService_->
                setDetailDemand(
                    std::span<const
                        Iridium::AssetCatalogRecord>{},
                    std::nullopt);
            detailDemandAsset_.reset();
        }
    }

    const auto drawFolderPane = [this]() {
            ImGui::TextUnformatted("Folders");
            ImGui::Separator();
            const float statusReserve =
                actionDiagnostic_.empty()
                ? 0.0f : 58.0f;
            if (ImGui::BeginChild(
                    "folder-tree",
                    ImVec2(0.0f,
                        statusReserve > 0.0f
                        ? -statusReserve
                        : 0.0f))) {
            const bool allSelected =
                !model_.directory() && !model_.assetRoot();
            if (ImGui::Selectable(
                    "All Assets",
                    allSelected)) {
                browse(std::nullopt, std::nullopt);
            }
            if (rootSections_.size() <= 1) {
                // One root (no local library configured): the tree as before.
                const std::string root = contentRoot();
                drawRootActions(root);
                if (!rootSections_.empty()) {
                    drawFolders(root, rootSections_.front().orderedFolders);
                }
            }
            else {
                // One top-level section per root ("Project", "Local library").
                for (const RootSection& section : rootSections_) {
                    ImGuiTreeNodeFlags flags =
                        ImGuiTreeNodeFlags_OpenOnArrow |
                        ImGuiTreeNodeFlags_SpanAvailWidth |
                        ImGuiTreeNodeFlags_DefaultOpen;
                    if (model_.assetRoot() == std::optional(section.id) &&
                        !model_.directory()) {
                        flags |= ImGuiTreeNodeFlags_Selected;
                    }
                    const bool open = ImGui::TreeNodeEx(
                        ("asset-root##" + section.id).c_str(), flags,
                        "%s", section.label.c_str());
                    if (ImGui::IsItemClicked() &&
                        !ImGui::IsItemToggledOpen()) {
                        browse(section.id, std::nullopt);
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                        ImGui::SetTooltip("%s",
                            section.path.generic_string().c_str());
                    }
                    drawRootActions(section.id);
                    if (open) {
                        drawFolders(section.id, section.orderedFolders);
                        ImGui::TreePop();
                    }
                }
            }
            }
            ImGui::EndChild();
            if (!actionDiagnostic_.empty()) {
                ImGui::Separator();
                ImGui::TextWrapped(
                    "%s",
                    actionDiagnostic_.c_str());
            }
    };

    ImGui::Separator();
    const float availableWidth =
        ImGui::GetContentRegionAvail().x;
    const bool inlineFolders =
        showFolderPanel_ &&
        availableWidth >= 760.0f;
    const bool inlineDetails =
        showDetailsPanel_ &&
        availableWidth >=
            (inlineFolders
                ? 1120.0f : 840.0f);
    const int layoutColumns =
        1 + (inlineFolders ? 1 : 0) +
        (inlineDetails ? 1 : 0);
    constexpr ImGuiTableFlags layoutFlags =
        ImGuiTableFlags_Resizable |
        ImGuiTableFlags_BordersInnerV |
        ImGuiTableFlags_SizingStretchProp;
    // Panes inside a non-scrolling table cannot size themselves with
    // ImVec2(0, 0): that fills to the window bottom, not the table bottom,
    // which grows the table and pushes the status bar out of view. Size the
    // table and its panes explicitly so the status bar always keeps its row.
    const float statusBarHeight = activity_
        ? AssetActivityStatusBar::reservedHeight() : 1.0f;
    const float layoutHeight = std::max(
        ImGui::GetContentRegionAvail().y - statusBarHeight, 1.0f);
    const float paneHeight = std::max(
        layoutHeight - ImGui::GetStyle().CellPadding.y * 2.0f, 1.0f);
    if (ImGui::BeginTable(
            "asset-browser-layout",
            layoutColumns,
            layoutFlags | ImGuiTableFlags_NoHostExtendY,
            ImVec2(0.0f, layoutHeight))) {
        if (inlineFolders) {
            ImGui::TableSetupColumn(
                "Folders",
                ImGuiTableColumnFlags_WidthFixed,
                std::min(210.0f,
                    availableWidth * 0.22f));
        }
        ImGui::TableSetupColumn(
            "Assets",
            ImGuiTableColumnFlags_WidthStretch,
            1.0f);
        if (inlineDetails) {
            ImGui::TableSetupColumn(
                "Details",
                ImGuiTableColumnFlags_WidthFixed,
                std::min(330.0f,
                    availableWidth * 0.30f));
        }
        ImGui::TableNextRow();

        int layoutColumn = 0;
        if (inlineFolders) {
            ImGui::TableSetColumnIndex(
                layoutColumn++);
            if (ImGui::BeginChild(
                    "asset-folders",
                    ImVec2(0.0f, paneHeight),
                    ImGuiChildFlags_None)) {
                drawFolderPane();
            }
            ImGui::EndChild();
        }

        ImGui::TableSetColumnIndex(
            layoutColumn++);
        if (ImGui::BeginChild(
                "asset-content",
                ImVec2(0.0f, paneHeight),
                ImGuiChildFlags_None)) {
            const bool severalRoots = rootSections_.size() > 1;
            const std::string rootName = severalRoots && model_.assetRoot()
                ? rootLabel(*model_.assetRoot())
                : std::string("Assets");
            const std::string location =
                model_.directory()
                ? rootName + " / " +
                    *model_.directory()
                : (severalRoots && model_.assetRoot()
                    ? rootName
                    : std::string("All Assets"));
            if (model_.directory() ||
                (severalRoots && model_.assetRoot())) {
                if (ImGui::Button("Up", ImVec2(72.0f, 0.0f))) {
                    if (model_.directory()) {
                        const std::string parent =
                            std::filesystem::path(
                                *model_.directory())
                                .parent_path()
                                .generic_string();
                        browse(model_.assetRoot(),
                            parent.empty()
                                ? std::nullopt
                                : std::optional(
                                    parent));
                    }
                    else {
                        browse(std::nullopt, std::nullopt);
                    }
                }
                if (severalRoots && model_.assetRoot() &&
                    ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    if (const RootSection* section =
                            rootSection(*model_.assetRoot())) {
                        ImGui::SetTooltip("%s",
                            section->path.generic_string().c_str());
                    }
                }
                ImGui::SameLine();
            }
            ImGui::TextUnformatted(
                location.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled(
                "(%llu records)",
                static_cast<
                    unsigned long long>(
                    page.totalMatches.value_or(
                        page.items.size())));
            if (!inlineFolders &&
                !actionDiagnostic_.empty()) {
                ImGui::SameLine();
                ImGui::TextDisabled(
                    "  |  %s",
                    actionDiagnostic_.c_str());
            }
            if (drawerItem_) {
                ImGui::Separator();
                drawAssetDrawer(*drawerItem_, assetManager);
                ImGui::Separator();
            }
            drawResults(
                registry, assetManager,
                page, grid);
        }
        ImGui::EndChild();

        if (inlineDetails) {
            ImGui::TableSetColumnIndex(
                layoutColumn);
            if (ImGui::BeginChild(
                    "asset-details",
                    ImVec2(0.0f, paneHeight),
                    ImGuiChildFlags_None)) {
                ImGui::TextUnformatted(
                    "Asset Details");
                ImGui::Separator();
                drawDetails(
                    selected,
                    assetManager);
            }
            ImGui::EndChild();
        }
        ImGui::EndTable();
    }
    if (activity_) {
        const auto now = Iridium::AssetActivity::Clock::now();
        const AssetActivityStatusBar::Action action =
            AssetActivityStatusBar::draw(activity_->snapshot(now), now);
        if (action.kind == AssetActivityStatusBar::Action::Kind::Cancel) {
            (void)activity_->requestCancel(action.activityId);
        }
        else if (action.kind == AssetActivityStatusBar::Action::Kind::Retry) {
            (void)activity_->requestRetry(action.activityId);
        }
    }
    ImGui::SetNextWindowSize(
        ImVec2(360.0f, 520.0f),
        ImGuiCond_Appearing);
    if (ImGui::BeginPopup(
            "asset-folders-popup")) {
        drawFolderPane();
        ImGui::EndPopup();
    }
    ImGui::SetNextWindowSize(
        ImVec2(390.0f, 620.0f),
        ImGuiCond_Appearing);
    if (ImGui::BeginPopup(
            "asset-details-popup")) {
        ImGui::TextUnformatted(
            "Asset Details");
        ImGui::Separator();
        drawDetails(
            selected, assetManager);
        ImGui::EndPopup();
    }
    if (pendingFolderReorder_) {
        const PendingFolderReorder reorder = std::move(*pendingFolderReorder_);
        pendingFolderReorder_.reset();
        reorderFolderBefore(reorder.root, reorder.source, reorder.target);
    }
    drawContentDialog();
    ImGui::End();
}
