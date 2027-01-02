#include "editor/panels/windows/AssetImportSettingsEditor.h"
#include "editor/panels/windows/AssetSettingsControls.h"
#include "editor/panels/windows/SpecularAntialiasingEditor.h"
#include "editor/panels/windows/TextureColorSpaceEditor.h"
#include "editor/panels/windows/TransparencyPolicyEditor.h"
#include "editor/MaterialParameterEditor.h"

#include "assets/AssetImport.h"
#include "assets/environment/EnvironmentConvolution.h"
#include "assets/environment/EnvironmentProduct.h"
#include "assets/thumbnail/AssetThumbnailService.h"
#include "core/tasks/TaskSystem.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <span>
#include <string>

#include <imgui.h>

namespace AssetImportSettingsEditor {

    namespace {

        using AssetSettingsControls::itemTooltip;
        using AssetSettingsControls::jsonBoolControl;
        using AssetSettingsControls::jsonStringControl;

        uint32_t fullMipCount(uint32_t size) noexcept {
            uint32_t result = 0;
            do {
                ++result;
                size = (std::max)(size >> 1u, 1u);
            } while (size != 1u);
            return result;
        }

        uint64_t estimatedEnvironmentBytes(const nlohmann::json& settings) {
            const uint32_t radiance = settings.value("radiance_size", 1024u);
            const uint32_t irradiance = settings.value("irradiance_size", 32u);
            const uint32_t prefiltered = settings.value("prefiltered_size", 1024u);
            const uint32_t brdf = settings.value("brdf_lut_size", 256u);
            using Iridium::EnvironmentImageProductDesc;
            using Iridium::TextureFormat;
            return Iridium::environmentProductByteSize({ radiance, radiance,
                       fullMipCount(radiance), 6, TextureFormat::RGBA16_SFloat }) +
                Iridium::environmentProductByteSize({ irradiance, irradiance,
                    1, 6, TextureFormat::RGBA16_SFloat }) +
                Iridium::environmentProductByteSize({ prefiltered, prefiltered,
                    fullMipCount(prefiltered), 6, TextureFormat::RGBA16_SFloat }) +
                Iridium::environmentProductByteSize({ brdf, brdf,
                    1, 1, TextureFormat::RG16_SFloat });
        }

        // GGX samples the reflection prefilter evaluates: every texel of
        // every mip below the first takes `prefiltered_samples` (mip zero
        // takes one). This is nearly all of an environment cook.
        double estimatedEnvironmentFilterSamples(const nlohmann::json& settings) {
            const uint32_t prefiltered = settings.value("prefiltered_size", 1024u);
            const double samples = settings.value("prefiltered_samples", 1024u);
            double texels = 0.0;
            for (uint32_t size = prefiltered >> 1u; size != 0u; size >>= 1u)
                texels += 6.0 * static_cast<double>(size) * size;
            return texels * samples;
        }

        // Rough wall time of that work on this machine's background threads.
        // 0.35 microseconds of thread time per sample was measured on the
        // reference system (Core i9-14900K, 2026-12-19, Cinematic recipe on
        // 20 threads); it is an order-of-magnitude guide, not a promise.
        double estimatedEnvironmentCookSeconds(double filterSamples) {
            const Iridium::Tasks::TaskSystem* const tasks =
                Iridium::Tasks::TaskSystem::current();
            const double threads = tasks ? tasks->backgroundSlotLimit() : 1u;
            return filterSamples * 0.35e-6 / (std::max)(threads, 1.0);
        }

        struct EnvironmentQualityRecipe {
            uint32_t radiance = 1024;
            uint32_t prefiltered = 1024;
            uint32_t samples = 1024;
        };

        constexpr std::array kEnvironmentQualityRecipes{
            EnvironmentQualityRecipe{ 512, 256, 128 },
            EnvironmentQualityRecipe{ 1024, 512, 512 },
            EnvironmentQualityRecipe{ 1024, 1024, 1024 },
            EnvironmentQualityRecipe{ 2048, 2048, 4096 },
        };

        int environmentQualityIndex(const nlohmann::json& settings) {
            for (size_t index = 0; index < kEnvironmentQualityRecipes.size(); ++index) {
                const EnvironmentQualityRecipe recipe =
                    kEnvironmentQualityRecipes[index];
                if (settings.value("radiance_size", 1024u) == recipe.radiance &&
                    settings.value("prefiltered_size", 1024u) == recipe.prefiltered &&
                    settings.value("prefiltered_samples", 1024u) == recipe.samples &&
                    settings.value("brdf_samples", 1024u) == recipe.samples)
                    return static_cast<int>(index);
            }
            return static_cast<int>(kEnvironmentQualityRecipes.size());
        }

        void applyEnvironmentQuality(nlohmann::json& settings, size_t index) {
            const EnvironmentQualityRecipe recipe =
                kEnvironmentQualityRecipes.at(index);
            settings["radiance_size"] = recipe.radiance;
            settings["irradiance_size"] = 32u;
            settings["prefiltered_size"] = recipe.prefiltered;
            settings["brdf_lut_size"] = 256u;
            settings["prefiltered_samples"] = recipe.samples;
            settings["brdf_samples"] = recipe.samples;
        }

        bool powerOfTwoSetting(const char* label, nlohmann::json& settings,
            const char* key, std::span<const int> choices, int fallback) {
            const int value = settings.value(key, fallback);
            int selected = 0;
            for (size_t index = 0; index < choices.size(); ++index)
                if (choices[index] == value) selected = static_cast<int>(index);
            std::array<const char*, 8> labels{};
            std::array<std::string, 8> storage{};
            if (choices.size() > labels.size()) return false;
            for (size_t index = 0; index < choices.size(); ++index) {
                storage[index] = std::to_string(choices[index]);
                labels[index] = storage[index].c_str();
            }
            if (!ImGui::Combo(label, &selected, labels.data(),
                    static_cast<int>(choices.size()))) return false;
            settings[key] = choices[static_cast<size_t>(selected)];
            return true;
        }

        bool drawModelSettings(nlohmann::json& settings,
            const Iridium::AssetCatalogRecord& record,
            const Iridium::AssetThumbnailSourceDetail& detail,
            const Iridium::CompiledTransparencyPolicy* cookedTransparencyPolicy) {
            bool changed = false;
            if (record.assetType == "iridium.material") {
                ImGui::BeginDisabled(record.importerVersion < 8);
                if (record.importerVersion < 8)
                    ImGui::TextWrapped("Material authoring requires importer 8. This asset uses the frozen legacy importer; use Upgrade importer below.");
                const auto source = detail.materialSourceValues.find(record.guid);
                if (source != detail.materialSourceValues.end())
                    changed |= Iridium::drawMaterialParameterEditor(settings,
                        record.guid.toString(), source->second);
                else ImGui::TextDisabled("Preparing source material parameters...");
                ImGui::EndDisabled();
            }
            if (!record.parentGuid) {
                changed |= jsonBoolControl(
                    "Generate missing tangents",
                    settings,
                    "generate_missing_tangents",
                    true);
                changed |= jsonBoolControl(
                    "Recalculate normals",
                    settings,
                    "recalculate_normals",
                    false);
                changed |= jsonBoolControl(
                    "Recalculate tangents",
                    settings,
                    "recalculate_tangents",
                    false);
                changed |= jsonBoolControl(
                    "Reverse winding",
                    settings,
                    "reverse_winding",
                    false);
                ImGui::TextDisabled(
                    "glTF winding is converted automatically. Reverse winding is a repair override for malformed exports.");
                float importScale =
                    settings.value(
                        "import_scale", 1.0f);
                if (ImGui::DragFloat(
                        "Import scale",
                        &importScale,
                        0.01f,
                        1.0e-6f,
                        1.0e6f,
                        "%.6g",
                        ImGuiSliderFlags_Logarithmic |
                        ImGuiSliderFlags_AlwaysClamp)) {
                    settings[
                        "import_scale"] =
                            importScale;
                    changed = true;
                }
                ImGui::TextDisabled(
                    "Uniformly bakes source units into render, bounds, and RT geometry.");
                // M8b.6: virtualized geometry is cooked per model. Importer 8
                // and later (the frozen legacy importer has no such settings).
                ImGui::BeginDisabled(record.importerVersion < 8);
                ImGui::SeparatorText("Geometry detail");
                changed |= jsonBoolControl(
                    "Generate cluster hierarchy",
                    settings,
                    "generate_clusters",
                    false);
                itemTooltip(
                    "Cooks opaque and alpha-masked geometry into a hierarchy of small clusters, so the renderer draws only as much detail as each pixel can show and streams the rest from disk. Models without it draw as whole meshes. Turning it on recooks the model; dense scans take minutes.");
                const bool clusters = settings.value("generate_clusters", false);
                ImGui::BeginDisabled(!clusters);
                changed |= jsonBoolControl(
                    "Preserve coverage of double-sided geometry",
                    settings,
                    "cluster_thin_coverage",
                    true);
                itemTooltip(
                    "For foliage, grass and cards (double-sided materials): coarse levels keep the area the geometry covers (fewer, wider pieces) instead of thinning out with distance.");
                changed |= jsonBoolControl(
                    "Preserve coverage of all geometry",
                    settings,
                    "cluster_preserve_coverage",
                    false);
                itemTooltip(
                    "The same for every primitive of the model, for thin, disconnected geometry with one-sided materials (wires, rods). Off matches the source shape more closely where the geometry is connected.");
                ImGui::EndDisabled();
                changed |= jsonBoolControl(
                    "Generate indexed levels of detail",
                    settings,
                    "generate_lods",
                    false);
                itemTooltip(
                    "Cooks a chain of simplified meshes for the indexed geometry path (used where clusters cannot be drawn, and by models without a cluster hierarchy). With a cluster hierarchy the chain is cut from it.");
                ImGui::EndDisabled();
                ImGui::TextUnformatted("Transparency renderer");
                ImGui::SameLine();
                ImGui::TextDisabled("Classified hybrid (production)");
                itemTooltip(
                    "Classified hybrid uses Alpha Clip, Sorted Surface, Thin Glass, Layered Glass, and Weighted OIT according to each stable material/primitive policy. Runtime architecture is no longer an artist import setting.");
                if (settings.value("transparency_execution_mode",
                        std::string("classified")) == "legacy_two_bucket") {
                    ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                        "Historical legacy metadata is ignored by production runtime.");
                }
                bool required = true;
                ImGui::BeginDisabled();
                ImGui::Checkbox(
                    "Bake node transforms",
                    &required);
                ImGui::Checkbox(
                    "Preserve ray-tracing geometry",
                    &required);
                ImGui::EndDisabled();
                ImGui::TextDisabled(
                    "The disabled settings are required by the M3 geometry contract.");
            }
            // M9d D3: an image of the model: the colour space it is read in.
            if (TextureColorSpaceEditor::isTarget(record.assetType))
                changed |= TextureColorSpaceEditor::draw(settings, record);
            if (TransparencyPolicyEditor::isTarget(record.assetType)) {
                ImGui::TextWrapped(record.assetType == "iridium.material"
                    ? "Material transport defaults are inherited by primitives unless a primitive has its own policy override."
                    : "Primitive transport override: topology and layer budget apply to this geometry. Edit its material for color, metallic, roughness or transmission.");
                changed |= TransparencyPolicyEditor::draw(
                    settings, record,
                    cookedTransparencyPolicy);
            }
            else {
                ImGui::SeparatorText("Transparency policy");
                ImGui::TextWrapped(
                    "Select a material or model-primitive subasset to edit its stable transparency class and Layered Glass budget.");
                ImGui::TextDisabled(
                    "Material policies are inherited by primitives; primitive policies are precise overrides.");
            }
            changed |= SpecularAntialiasingEditor::draw(settings, &record);
            return changed;
        }

        bool drawTextureSettings(nlohmann::json& settings) {
            bool changed = false;
            static constexpr const char*
                semanticLabels[] = {
                    "Color", "Normal", "Scalar",
                    "HDR color", "Data",
                };
            static constexpr const char*
                semanticValues[] = {
                    "color", "normal", "scalar",
                    "hdr_color", "data",
                };
            static constexpr const char*
                qualityLabels[] = {
                    "Iteration", "Production",
                };
            static constexpr const char*
                qualityValues[] = {
                    "iteration", "production",
                };
            static constexpr const char*
                mipLabels[] = {
                    "Full chain",
                    "Preserve source", "None",
                };
            static constexpr const char*
                mipValues[] = {
                    "full_chain",
                    "preserve_source", "none",
                };
            static constexpr const char*
                alphaLabels[] = {
                    "Opaque", "Straight",
                    "Coverage preserving",
                };
            static constexpr const char*
                alphaValues[] = {
                    "opaque", "straight",
                    "coverage",
                };
            static constexpr const char*
                colorLabels[] = {
                    "sRGB", "Linear",
                };
            static constexpr const char*
                colorValues[] = {
                    "srgb", "linear",
                };
            changed |= jsonStringControl(
                "Semantic", settings,
                "semantic", semanticLabels,
                semanticValues);
            changed |= jsonStringControl(
                "Compression", settings,
                "quality", qualityLabels,
                qualityValues);
            changed |= jsonStringControl(
                "Mip policy", settings,
                "mip_policy", mipLabels,
                mipValues);
            changed |= jsonStringControl(
                "Alpha", settings,
                "alpha_mode", alphaLabels,
                alphaValues);
            changed |= jsonStringControl(
                "Texture view", settings,
                "view_color_space",
                colorLabels, colorValues);
            changed |= TextureColorSpaceEditor::drawStandalone(settings);   // M9d D3
            changed |= jsonBoolControl(
                "Flip normal green",
                settings,
                "flip_green", false);
            changed |= jsonBoolControl(
                "Reconstruct normal Z",
                settings,
                "reconstruct_normal_z",
                true);
            float threshold =
                settings.value(
                    "alpha_coverage_threshold",
                    0.5f);
            if (ImGui::SliderFloat(
                    "Coverage threshold",
                    &threshold, 0.01f, 0.99f,
                    "%.2f")) {
                settings[
                    "alpha_coverage_threshold"] =
                        threshold;
                changed = true;
            }
            return changed;
        }

        bool drawEnvironmentSettings(nlohmann::json& settings) {
            bool changed = false;
            static constexpr const char* qualityLabels[]{
                "Iteration", "High", "Ultra", "Cinematic", "Custom",
            };
            int quality = environmentQualityIndex(settings);
            if (ImGui::Combo("Reflection quality", &quality, qualityLabels,
                    static_cast<int>(std::size(qualityLabels)))) {
                if (quality >= 0 && quality <
                    static_cast<int>(kEnvironmentQualityRecipes.size()))
                    applyEnvironmentQuality(settings,
                        static_cast<size_t>(quality));
                changed = true;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Controls the cooked sky and GGX reflection product. "
                    "Ultra is the high-end project default; Cinematic is intended "
                    "for a small number of hero environments.");
            }

            static constexpr std::array skySizes{ 256, 512, 1024, 2048, 4096 };
            static constexpr std::array reflectionSizes{ 128, 256, 512, 1024, 2048 };
            static constexpr std::array sampleCounts{
                64, 128, 256, 512, 1024, 2048, 4096, 8192,
            };
            if (ImGui::CollapsingHeader("Custom quality settings")) {
                changed |= powerOfTwoSetting("Sky resolution", settings,
                    "radiance_size", skySizes, 1024);
                changed |= powerOfTwoSetting("Reflection resolution", settings,
                    "prefiltered_size", reflectionSizes, 1024);
                changed |= powerOfTwoSetting("GGX filter samples", settings,
                    "prefiltered_samples", sampleCounts, 1024);
                changed |= powerOfTwoSetting("BRDF integration samples", settings,
                    "brdf_samples", sampleCounts, 1024);
                ImGui::TextDisabled("Changing any value makes this a Custom recipe.");
            }
            if (settings.value("prefiltered_size", 1024u) < 1024u) {
                if (ImGui::Button("Upgrade to Ultra")) {
                    applyEnvironmentQuality(settings, 2u);
                    changed = true;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Stages the 1024-face high-end recipe. Apply and "
                        "reimport below to replace the current cooked product.");
            }
            const double mebibytes = static_cast<double>(
                estimatedEnvironmentBytes(settings)) / (1024.0 * 1024.0);
            ImGui::Text("Estimated resident memory: %.1f MiB", mebibytes);
            const double filterSamples = estimatedEnvironmentFilterSamples(settings);
            const double cookSeconds = estimatedEnvironmentCookSeconds(filterSamples);
            if (cookSeconds < 90.0)
                ImGui::Text("Estimated cook: %.1f billion filter samples, roughly %.0f s here",
                    filterSamples * 1.0e-9, (std::max)(cookSeconds, 1.0));
            else
                ImGui::Text("Estimated cook: %.1f billion filter samples, roughly %.0f min here",
                    filterSamples * 1.0e-9, cookSeconds / 60.0);
            if (cookSeconds >= 120.0)
                ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                    "Long cook. It runs in the background and can be cancelled "
                    "from the asset browser's status bar.");
            ImGui::TextDisabled("Smooth materials use the full reflection resolution; "
                "rough materials automatically use filtered lower mips.");
            if (mebibytes > 640.0)
                ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.25f, 1.0f),
                    "Exceeds the editor's 640 MiB per-environment publication limit.");
            else if (mebibytes > 256.0)
                ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                    "Hero setting: hot replacement temporarily needs both products.");
            return changed;
        }

        bool drawFixtureTextSettings(nlohmann::json& settings) {
            bool changed = false;
            static constexpr const char*
                transformLabels[] = {
                    "Identity", "Uppercase",
                };
            static constexpr const char*
                transformValues[] = {
                    "identity", "uppercase",
                };
            changed |= jsonStringControl(
                "Transform", settings,
                "transform",
                transformLabels,
                transformValues);
            int repeat = settings.value(
                "repeat", 1);
            if (ImGui::SliderInt(
                    "Repeat", &repeat, 1, 16)) {
                settings["repeat"] =
                    repeat;
                changed = true;
            }
            return changed;
        }

    } // namespace

    bool draw(nlohmann::json& settings,
        const Iridium::AssetCatalogRecord& record,
        const Iridium::AssetThumbnailSourceDetail& detail,
        const Iridium::CompiledTransparencyPolicy* cookedTransparencyPolicy) {
        if (record.parentGuid) {
            ImGui::TextDisabled(
                "Edits are stored on the source asset under this stable subasset GUID.");
        }
        if (record.importerId == "iridium.gltf-model")
            return drawModelSettings(settings, record, detail,
                cookedTransparencyPolicy);
        if (record.importerId == "iridium.texture.directxtex")
            return drawTextureSettings(settings);
        if (record.importerId == "iridium.environment.hdri")
            return drawEnvironmentSettings(settings);
        if (record.importerId == "iridium.fixture-text")
            return drawFixtureTextSettings(settings);
        ImGui::TextDisabled(
            "This importer has no editable settings UI.");
        return false;
    }

    bool drawImporterUpgrade(const Iridium::AssetCatalogRecord& record,
        bool enabled) {
        // The standard registry is fixed for the process; build it once.
        static const Iridium::ImporterRegistry registry =
            Iridium::createStandardAssetImporterRegistry();
        const std::optional<uint32_t> latest =
            Iridium::latestImporterVersion(registry, record.importerId);
        if (!latest || record.importerVersion >= *latest) return false;
        ImGui::SeparatorText("Importer");
        ImGui::TextWrapped(
            "This asset uses importer %u; the current importer is %u.",
            record.importerVersion, *latest);
        ImGui::BeginDisabled(!enabled);
        const bool pressed = ImGui::Button("Upgrade importer");
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(
                "Moves the asset to the current importer and recooks it. "
                "Asset identity and settings are kept; the previous sidecar "
                "stays beside the new one as a .bak file. Apply or revert "
                "unsaved settings first.");
        }
        return pressed;
    }

} // namespace AssetImportSettingsEditor
