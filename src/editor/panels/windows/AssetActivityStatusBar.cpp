#include "editor/panels/windows/AssetActivityStatusBar.h"

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>

namespace AssetActivityStatusBar {

    namespace {

        using Iridium::AssetActivity;
        using Iridium::AssetActivityKind;
        using Iridium::AssetActivitySnapshot;
        using Iridium::AssetActivityState;

        constexpr ImVec4 kSucceededColor{ 0.45f, 0.80f, 0.45f, 1.0f };
        constexpr ImVec4 kFailedColor{ 0.95f, 0.42f, 0.38f, 1.0f };
        constexpr ImVec4 kCancelledColor{ 0.85f, 0.70f, 0.35f, 1.0f };

        int rank(AssetActivityKind kind) {
            switch (kind) {
            case AssetActivityKind::Import: return 0;
            case AssetActivityKind::ImportSettings: return 1;
            case AssetActivityKind::ModelCook: return 2;
            case AssetActivityKind::ModelReload: return 3;
            case AssetActivityKind::EnvironmentCook: return 4;
            case AssetActivityKind::CatalogRefresh: return 5;
            case AssetActivityKind::Thumbnail: return 6;
            }
            return 7;
        }

        bool backgroundKind(AssetActivityKind kind) {
            return kind == AssetActivityKind::Thumbnail ||
                kind == AssetActivityKind::CatalogRefresh;
        }

        double seconds(AssetActivity::Clock::duration duration) {
            return std::chrono::duration<double>(duration).count();
        }

        std::string formatSeconds(double value) {
            char buffer[32];
            if (value < 60.0) std::snprintf(buffer, sizeof(buffer), "%.1f s", value);
            else std::snprintf(buffer, sizeof(buffer), "%d min %02d s",
                static_cast<int>(value) / 60, static_cast<int>(value) % 60);
            return buffer;
        }

        std::string stageText(const AssetActivity& activity) {
            std::string text = activity.stageLabel;
            if (activity.total > 10000) {
                // Fine-grained units (texture blocks) read better as a share.
                text += " " + std::to_string(static_cast<int>(
                    100.0 * static_cast<double>((std::min)(activity.completed,
                        activity.total)) / static_cast<double>(activity.total))) + "%";
            }
            else if (activity.total != 0) {
                text += " " + std::to_string(activity.completed) + "/" +
                    std::to_string(activity.total);
            }
            return text;
        }

        std::string headline(const AssetActivity& activity) {
            return std::string(Iridium::assetActivityVerb(activity.kind)) + " " +
                activity.label;
        }

        std::string resultText(const AssetActivity& activity) {
            const double elapsed = seconds(activity.finishedAt - activity.startedAt);
            switch (activity.state) {
            case AssetActivityState::Succeeded:
                return "Done: " + headline(activity) + " (" + formatSeconds(elapsed) + ")";
            case AssetActivityState::Failed:
                return "Failed: " + headline(activity) +
                    (activity.diagnostic.empty() ? std::string() : " - " + activity.diagnostic);
            case AssetActivityState::Cancelled:
                return "Cancelled: " + headline(activity);
            default:
                return headline(activity);
            }
        }

        ImVec4 resultColor(AssetActivityState state) {
            if (state == AssetActivityState::Succeeded) return kSucceededColor;
            if (state == AssetActivityState::Failed) return kFailedColor;
            return kCancelledColor;
        }

        void drawTooltip(const AssetActivitySnapshot& snapshot,
            AssetActivity::Clock::time_point now) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 36.0f);
            if (snapshot.running.empty() && snapshot.queued.empty() &&
                snapshot.recent.empty()) {
                ImGui::TextDisabled("No asset work recorded yet.");
            }
            if (!snapshot.running.empty()) {
                ImGui::TextUnformatted("Running");
                ImGui::Separator();
                for (const AssetActivity& activity : snapshot.running) {
                    ImGui::Text("%s", headline(activity).c_str());
                    ImGui::Indent();
                    if (activity.stepCount != 0) {
                        ImGui::TextDisabled("Step %u of %u: %s  (%s)",
                            activity.step, activity.stepCount,
                            stageText(activity).c_str(),
                            formatSeconds(seconds(now - activity.startedAt)).c_str());
                    }
                    else {
                        ImGui::TextDisabled("%s  (%s)", stageText(activity).c_str(),
                            formatSeconds(seconds(now - activity.startedAt)).c_str());
                    }
                    if (!activity.detail.empty()) ImGui::TextDisabled("%s", activity.detail.c_str());
                    if (!activity.sourcePath.empty() &&
                        activity.sourcePath != activity.label) {
                        ImGui::TextDisabled("%s", activity.sourcePath.c_str());
                    }
                    ImGui::Unindent();
                }
            }
            if (!snapshot.queued.empty()) {
                ImGui::Spacing();
                ImGui::TextUnformatted("Queued");
                ImGui::Separator();
                for (const AssetActivity& activity : snapshot.queued) {
                    ImGui::TextDisabled("%s", headline(activity).c_str());
                }
            }
            if (!snapshot.recent.empty()) {
                ImGui::Spacing();
                ImGui::TextUnformatted("Recent");
                ImGui::Separator();
                for (const AssetActivity& activity : snapshot.recent) {
                    ImGui::TextColored(resultColor(activity.state), "%s",
                        resultText(activity).c_str());
                }
            }
            if (std::ranges::any_of(snapshot.running, &AssetActivity::cancellable) ||
                std::ranges::any_of(snapshot.queued, &AssetActivity::cancellable) ||
                std::ranges::any_of(snapshot.recent, &AssetActivity::retryable)) {
                ImGui::Spacing();
                ImGui::TextDisabled("Right-click the bar to cancel or retry.");
            }
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }

        // Every activity that can be cancelled or retried, as menu items.
        void drawMenu(const AssetActivitySnapshot& snapshot, Action& action) {
            bool any = false;
            const auto cancelItems = [&](const std::vector<AssetActivity>& activities) {
                for (const AssetActivity& activity : activities) {
                    if (!activity.cancellable) continue;
                    any = true;
                    ImGui::PushID(static_cast<int>(activity.id));
                    if (ImGui::MenuItem(("Cancel: " + headline(activity)).c_str(),
                            nullptr, false, !activity.cancelRequested)) {
                        action = { Action::Kind::Cancel, activity.id };
                    }
                    ImGui::PopID();
                }
            };
            cancelItems(snapshot.running);
            cancelItems(snapshot.queued);
            for (const AssetActivity& activity : snapshot.recent) {
                if (!activity.retryable) continue;
                any = true;
                ImGui::PushID(static_cast<int>(activity.id));
                if (ImGui::MenuItem(("Retry: " + headline(activity)).c_str())) {
                    action = { Action::Kind::Retry, activity.id };
                }
                ImGui::PopID();
            }
            if (!any) ImGui::TextDisabled("Nothing to cancel or retry");
        }

    } // namespace

    float reservedHeight() {
        const ImGuiStyle& style = ImGui::GetStyle();
        return ImGui::GetFrameHeight() + style.ItemSpacing.y * 2.0f + 1.0f;
    }

    const AssetActivity* primary(const AssetActivitySnapshot& snapshot) {
        const AssetActivity* best = nullptr;
        for (const AssetActivity& activity : snapshot.running) {
            if (!best || rank(activity.kind) < rank(best->kind) ||
                (rank(activity.kind) == rank(best->kind) &&
                    activity.startedAt < best->startedAt)) {
                best = &activity;
            }
        }
        return best;
    }

    const AssetActivity* lastResult(const AssetActivitySnapshot& snapshot) {
        for (const AssetActivity& activity : snapshot.recent) {
            if (activity.state != AssetActivityState::Succeeded ||
                !backgroundKind(activity.kind)) {
                return &activity;
            }
        }
        return nullptr;
    }

    Action draw(const AssetActivitySnapshot& snapshot, AssetActivity::Clock::time_point now) {
        Action action;
        ImGui::Separator();
        constexpr ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
        if (ImGui::BeginChild("asset-activity-status", ImVec2(0.0f, ImGui::GetFrameHeight()),
                ImGuiChildFlags_None, flags)) {
            const float rightEdge = ImGui::GetContentRegionMax().x;
            const AssetActivity* current = primary(snapshot);
            const size_t others = snapshot.running.size() - (current ? 1u : 0u);
            std::string trailing;
            if (others != 0) trailing += "+" + std::to_string(others) + " running";
            if (!snapshot.queued.empty()) {
                if (!trailing.empty()) trailing += ", ";
                trailing += std::to_string(snapshot.queued.size()) + " queued";
            }
            const float trailingWidth = trailing.empty()
                ? 0.0f : ImGui::CalcTextSize(trailing.c_str()).x + ImGui::GetStyle().ItemSpacing.x;

            ImGui::AlignTextToFramePadding();
            if (current) {
                ImGui::TextUnformatted(headline(*current).c_str());
                ImGui::SameLine();
                const std::string overlay = stageText(*current);
                ImGui::ProgressBar(current->fraction,
                    ImVec2(std::clamp(ImGui::GetFontSize() * 16.0f, 160.0f, 280.0f), 0.0f),
                    overlay.c_str());
                ImGui::SameLine();
                char summary[96];
                if (current->stepCount != 0) {
                    std::snprintf(summary, sizeof(summary), "Step %u/%u  %d%%  %s",
                        std::max(current->step, 1u), current->stepCount,
                        static_cast<int>(current->fraction * 100.0f + 0.5f),
                        formatSeconds(seconds(now - current->startedAt)).c_str());
                }
                else {
                    std::snprintf(summary, sizeof(summary), "%s",
                        formatSeconds(seconds(now - current->startedAt)).c_str());
                }
                ImGui::TextDisabled("%s", summary);
                if (current->cancellable) {
                    ImGui::SameLine();
                    if (current->cancelRequested) {
                        ImGui::TextDisabled("Cancelling...");
                    }
                    else {
                        ImGui::PushID(static_cast<int>(current->id));
                        if (ImGui::Button("Cancel")) {
                            action = { Action::Kind::Cancel, current->id };
                        }
                        ImGui::PopID();
                    }
                }
                if (!current->detail.empty()) {
                    ImGui::SameLine();
                    const float space = rightEdge - trailingWidth - ImGui::GetCursorPosX();
                    if (space > ImGui::GetFontSize() * 4.0f) {
                        ImGui::PushClipRect(ImGui::GetCursorScreenPos(),
                            ImVec2(ImGui::GetCursorScreenPos().x + space,
                                ImGui::GetCursorScreenPos().y + ImGui::GetFrameHeight()),
                            true);
                        ImGui::TextDisabled("|  %s", current->detail.c_str());
                        ImGui::PopClipRect();
                    }
                }
            }
            else if (const AssetActivity* result = lastResult(snapshot)) {
                ImGui::TextColored(resultColor(result->state), "%s",
                    resultText(*result).c_str());
                if (result->retryable) {
                    ImGui::SameLine();
                    ImGui::PushID(static_cast<int>(result->id));
                    if (ImGui::Button("Retry")) {
                        action = { Action::Kind::Retry, result->id };
                    }
                    ImGui::PopID();
                }
            }
            else {
                ImGui::TextDisabled("No imports or cooks running");
            }
            if (!trailing.empty()) {
                ImGui::SameLine(std::max(ImGui::GetCursorPosX(), rightEdge - trailingWidth +
                    ImGui::GetStyle().ItemSpacing.x));
                ImGui::TextDisabled("%s", trailing.c_str());
            }
            if (ImGui::BeginPopupContextWindow("asset-activity-menu")) {
                drawMenu(snapshot, action);
                ImGui::EndPopup();
            }
            else if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
                drawTooltip(snapshot, now);
            }
        }
        ImGui::EndChild();
        return action;
    }

} // namespace AssetActivityStatusBar
