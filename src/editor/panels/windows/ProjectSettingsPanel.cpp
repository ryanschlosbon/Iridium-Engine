#include "ProjectSettingsPanel.h"
#include "editor/EditorUIState.h"
#include "editor/Reflection.h"
#include "editor/ColorLutPicker.h"
#include "renderer/color/ColorLooks.h"
#include "renderer/color/OutputOperator.h"
#include "renderer/rhi/ReflectionProbeSettings.h"
#include <cstdio>
#include <imgui.h>
#include <array>
#include <iterator>
#include <string>

ProjectSettingsPanel::ProjectSettingsPanel(bool* isOpenPtr,
    EditorOutputSettings* outputSettingsPtr,
    Iridium::ProjectShadowSettings* shadowSettingsPtr,
    bool* shadowSettingsChangedPtr,
    Iridium::ProjectReflectionProbeSettings* reflectionProbeSettingsPtr,
    bool* reflectionProbeSettingsChangedPtr, int* layeredInterfaceOverridePtr)
    : isOpen(isOpenPtr), outputSettings(outputSettingsPtr),
      shadowSettings(shadowSettingsPtr),
      shadowSettingsChanged(shadowSettingsChangedPtr),
      reflectionProbeSettings(reflectionProbeSettingsPtr),
      reflectionProbeSettingsChanged(reflectionProbeSettingsChangedPtr),
      layeredInterfaceOverride(layeredInterfaceOverridePtr) {
}

namespace {
    const char* transportName(Iridium::Color::OutputTransport transport) {
        switch (transport) {
        case Iridium::Color::OutputTransport::SdrSrgb: return "Windows SDR (sRGB)";
        case Iridium::Color::OutputTransport::ScRgb: return "Windows HDR (scRGB)";
        case Iridium::Color::OutputTransport::Hdr10Pq: return "HDR10 (Rec.2100 PQ)";
        case Iridium::Color::OutputTransport::Automatic: return "Auto (prefer scRGB)";
        }
        return "Unknown";
    }

    bool transportSupported(const EditorOutputSettings& settings,
        Iridium::Color::OutputTransport transport) {
        if (transport == Iridium::Color::OutputTransport::Automatic) return true;
        const size_t index = static_cast<size_t>(transport);
        return index < settings.supportedTransports.size() &&
            settings.supportedTransports[index];
    }
}

void ProjectSettingsPanel::OnImGuiRender(Registry& registry, Iridium::AssetManager* assetManager) {
    // 1. THE GATEKEEPER
    // If the boolean is false (because the Menu Bar hasn't toggled it), we exit instantly.
    // The window draws nothing and takes up zero CPU time.
    if (!*isOpen) return;

    // 2. THE WINDOW
    // By passing 'isOpen' (which is already a pointer) as the second argument, 
    // ImGui automatically gives the window an "X" close button in the top right.
    // If the user clicks that "X", ImGui automatically sets *isOpen to false!
    ImGui::SetNextWindowSize(ImVec2(980, 720), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Project Settings", isOpen)) {
        search_.Draw("Search settings", -1.0f);
        constexpr const char* categories[]{"Display and HDR", "Lighting and shadows",
            "Reflection probes", "Transparency", "Anti-aliasing", "Post-processing", "Textures",
            "Geometry"};
        constexpr const char* searchTerms[]{
            "Display HDR transport SDR scRGB exposure EV paper white nits peak brightness",
            "Lighting shadows directional resolution spot atlas point pool PCF PCSS filter quality penumbra cascade split guard depth padding budget stale",
            "Reflection probes capture budget faces flight realtime interval GGX prefilter samples",
            "Transparency glass layers interfaces quality Ordinary2 Hero4 Cinematic8 bulbs headlight override",
            "Anti-aliasing AA TAA temporal jitter",
            "Post-processing exposure auto-exposure eye adaptation EV metering bloom glow scatter intensity threshold radius tint",
            "Textures filtering anisotropic anisotropy AF sampler grazing angle blur sharpness quality",
            "Geometry virtualized clusters detail level LOD error pixels texels shadow casters triangles"};
        constexpr int categoryCount = static_cast<int>(std::size(categories));
        ImGui::BeginChild("Settings categories", ImVec2(190, 0), ImGuiChildFlags_Borders);
        for (int index = 0; index < categoryCount; ++index) {
            if (search_.IsActive() && !search_.PassFilter(searchTerms[index])) continue;
            if (ImGui::Selectable(categories[index], selectedCategory_ == index)) {
                selectedCategory_ = index;
                search_.Clear();
            }
        }
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("Settings content", ImVec2(0, 0), ImGuiChildFlags_Borders);
        const auto show = [&](int category) {
            return search_.IsActive() ? search_.PassFilter(searchTerms[category]) : selectedCategory_ == category;
        };
        if (search_.IsActive()) ImGui::TextDisabled("Showing matching setting groups. Select a category to clear search.");
        bool anyShown = false;
        for (int index = 0; index < categoryCount; ++index) anyShown = anyShown || show(index);
        if (!anyShown)
            ImGui::TextWrapped("No matching settings.");
        constexpr uint64_t texelsPerMebiTexel = 1024ull * 1024ull;
        if (show(0)) {

        ImGui::Text("Display and HDR");
        ImGui::Separator();

        bool changed = false;
        if (ImGui::BeginCombo("Display transport",
                transportName(outputSettings->transport))) {
            constexpr std::array transports{
                Iridium::Color::OutputTransport::Automatic,
                Iridium::Color::OutputTransport::SdrSrgb,
                Iridium::Color::OutputTransport::ScRgb,
                Iridium::Color::OutputTransport::Hdr10Pq,
            };
            for (const Iridium::Color::OutputTransport transport : transports) {
                const bool supported = transportSupported(*outputSettings, transport);
                ImGui::BeginDisabled(!supported);
                if (ImGui::Selectable(transportName(transport),
                        outputSettings->transport == transport) && supported) {
                    outputSettings->transport = transport;
                    changed = true;
                }
                if (outputSettings->transport == transport) {
                    ImGui::SetItemDefaultFocus();
                }
                ImGui::EndDisabled();
                if (!supported && ImGui::IsItemHovered(
                        ImGuiHoveredFlags_AllowWhenDisabled)) {
                    ImGui::SetTooltip(
                        "This display/desktop does not expose the required Vulkan format and color space.");
                }
            }
            ImGui::EndCombo();
        }
        ImGui::Text("Active transport: %s",
            transportName(outputSettings->effectiveTransport));
        const bool hdrTransport = outputSettings->effectiveTransport !=
            Iridium::Color::OutputTransport::SdrSrgb;
        if (!hdrTransport) {
            ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                "Iridium is currently outputting SDR, even if Windows HDR is enabled.");
            ImGui::TextWrapped("Enable HDR in Windows, then choose Auto or scRGB. "
                "Exclusive fullscreen is not required.");
        }
        else {
            ImGui::TextColored(ImVec4(0.35f, 0.9f, 0.5f, 1.0f),
                "HDR output transport is active.");
        }
        if (!outputSettings->transportDiagnostic.empty()) {
            ImGui::TextWrapped("%s",
                outputSettings->transportDiagnostic.c_str());
        }
        ImGui::TextDisabled(
            "Changes rebuild presentation resources at the next frame boundary; scene assets stay resident.");
        ImGui::Spacing();

        changed |= Reflection::DrawField(
            outputSettings->exposureMode == Iridium::ExposureMode::Auto
                ? "Exposure compensation (EV)" : "Scene exposure (EV)",
            outputSettings->manualExposureEv, -16.0f, 16.0f);
        if (outputSettings->exposureMode == Iridium::ExposureMode::Auto)
            ImGui::TextDisabled("Auto-exposure is on (Post-processing): this offsets its result.");
        changed |= Reflection::DrawField("UI / paper white (nits)",
            outputSettings->paperWhiteNits, 80.0f, 1000.0f);
        if (outputSettings->peakNits < outputSettings->paperWhiteNits) {
            outputSettings->peakNits = outputSettings->paperWhiteNits;
            changed = true;
        }
        // M9c C4 (ADR-0018 decision 3): the project's output operator. Every choice
        // here bakes the output table, so switching is a rebake.
        using Iridium::Color::OutputOperator;
        const bool neutral = outputSettings->outputOperator == OutputOperator::IridiumNeutral;
        if (Iridium::Color::bakesToOutputLut(outputSettings->outputOperator)) {
            constexpr OutputOperator operators[] = { OutputOperator::IridiumNeutral,
                OutputOperator::Aces2, OutputOperator::AgX, OutputOperator::KhronosPbrNeutral };
            const char* operatorItems[] = { "Iridium Neutral", "ACES 2", "AgX",
                "Khronos PBR Neutral" };
            int op = 0;
            for (int i = 0; i < IM_ARRAYSIZE(operators); ++i)
                if (operators[i] == outputSettings->outputOperator) op = i;
            if (ImGui::Combo("Output operator", &op, operatorItems, IM_ARRAYSIZE(operatorItems))) {
                outputSettings->outputOperator = operators[op];
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Iridium Neutral (default): colours up to the reference white show\n"
                    "as authored; only brighter highlights and colours beyond the display's\n"
                    "gamut are compressed, at constant hue.\n"
                    "ACES 2: the interchange standard, with its filmic look.\n"
                    "AgX: Blender's look (per channel; highlights fade toward white).\n"
                    "Khronos PBR Neutral: matches glTF viewers such as model-viewer in SDR.\n"
                    "All fit the display's peak below.");
        }
        else {
            ImGui::TextDisabled("Output operator: %s (set on the command line)",
                Iridium::Color::outputOperatorSettingName(
                    outputSettings->outputOperator).data());
        }
        const bool usesReferenceWhite = neutral ||
            outputSettings->outputOperator == OutputOperator::AgX ||
            outputSettings->outputOperator == OutputOperator::KhronosPbrNeutral;
        if (usesReferenceWhite) {
            changed |= Reflection::DrawField("Reference white (nits)",
                outputSettings->neutral.referenceWhiteNits, 80.0f, 1000.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The luminance a scene value of 1.0 (a white surface at the\n"
                    "current exposure) shows at in HDR. 203 nits is the broadcast\n"
                    "reference (BT.2408). SDR always uses 100 nits.");
        }
        if (neutral) {
            changed |= Reflection::DrawField("Gamut compression start",
                outputSettings->neutral.gamutCompressionStart, 0.0f, 0.99f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("How far from neutral, as a fraction of the way to the display's\n"
                    "gamut edge, compression of very saturated colours begins. Colours\n"
                    "inside it are unchanged; higher keeps more saturation, lower gives\n"
                    "smoother transitions into the gamut edge.");
            changed |= Reflection::DrawField("Gamut compression focus",
                outputSettings->neutral.gamutCompressionFocus, 0.0f, 1.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("0: colours beyond the display's gamut keep their lightness and\n"
                    "lose chroma (very saturated blues turn paler). 1: they move toward\n"
                    "the lightness where the display is most colourful, keeping more\n"
                    "chroma. Colours inside the display gamut are not affected.");
        }
        // M9c C3 (ADR-0018 decision 2): the output transform fitted to the display.
        {
            ImGui::BeginDisabled(neutral);
            int lutMode = outputSettings->outputLutMode == Iridium::OutputLutMode::Generated ? 1 : 0;
            const char* lutItems[] = { "ACES 2, Academy table (fixed 1000 nits)",
                "ACES 2 fitted to this display (engine)" };
            if (ImGui::Combo("Output transform", &lutMode, lutItems, IM_ARRAYSIZE(lutItems))) {
                outputSettings->outputLutMode = lutMode == 1
                    ? Iridium::OutputLutMode::Generated : Iridium::OutputLutMode::Pinned;
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Academy table: the pinned 1000-nit HDR rendering, clipped at\n"
                    "the display peak. Fitted: the engine evaluates ACES 2 for the\n"
                    "peak below, so highlights roll off into what the display can show.");
            ImGui::BeginDisabled(outputSettings->outputLutMode != Iridium::OutputLutMode::Generated);
            changed |= ImGui::Checkbox("ACES 2 Academy-exact gamut edge",
                &outputSettings->aces2AcademyExactGamutEdge);
            ImGui::EndDisabled();
            ImGui::EndDisabled();   // neutral: the ACES 2 table controls do not apply
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Off (default): the engine smooths a hard switch in the ACES 2\n"
                    "reference's gamut compression (a small edge in blue-violets at the\n"
                    "display gamut boundary). On: reproduce the Academy reference exactly,\n"
                    "for comparisons with other ACES 2 tools.");
            int peakSource = static_cast<int>(outputSettings->peakSource);
            const char* peakItems[] = { "Setting below", "Windows (display colour profile)",
                "Monitor EDID" };
            if (ImGui::Combo("Peak from", &peakSource, peakItems, IM_ARRAYSIZE(peakItems))) {
                outputSettings->peakSource = static_cast<Iridium::DisplayPeakSource>(peakSource);
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Monitors do not tell the PC their OSD HDR mode, so pick the\n"
                    "source that matches it. Windows: the value Windows reports, from the\n"
                    "display's colour profile (e.g. a vendor True Black 400 profile or a\n"
                    "Windows HDR Calibration profile) or else the EDID. Monitor EDID: the\n"
                    "monitor's own figure for this connection (usually its brightest mode).\n"
                    "Implausible or missing values fall back to the setting.");
            // One-click presets for the two common OLED modes: they pick the source
            // whose value matches each mode (owner's AW3225QF: Windows 460 from the
            // Dell True Black 400 profile; EDID 994).
            char trueBlack[64], peak1000[64];
            std::snprintf(trueBlack, sizeof(trueBlack), "True Black 400 (%.0f nits)##tb400",
                outputSettings->windowsPeakNits);
            std::snprintf(peak1000, sizeof(peak1000), "Peak 1000 (%.0f nits)##p1000",
                outputSettings->edidPeakNits);
            ImGui::BeginDisabled(outputSettings->windowsPeakNits < 100.0f);
            if (ImGui::Button(trueBlack)) {
                outputSettings->peakSource = Iridium::DisplayPeakSource::WindowsProfile;
                changed = true;
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Peak from Windows (the display colour profile). Matches a\n"
                    "True Black 400 mode when Windows has the vendor's True Black profile.");
            ImGui::SameLine();
            ImGui::BeginDisabled(outputSettings->edidPeakNits < 100.0f);
            if (ImGui::Button(peak1000)) {
                outputSettings->peakSource = Iridium::DisplayPeakSource::MonitorEdid;
                changed = true;
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Peak from the monitor's EDID: its brightest HDR mode.");
            if (!outputSettings->displayStatus.empty())
                ImGui::TextDisabled("%s", outputSettings->displayStatus.c_str());
            if (!outputSettings->outputLutStatus.empty())
                ImGui::TextDisabled("%s", outputSettings->outputLutStatus.c_str());
        }
        ImGui::BeginDisabled(outputSettings->peakSource != Iridium::DisplayPeakSource::Setting);
        changed |= Reflection::DrawField("Display peak (nits)",
            outputSettings->peakNits, outputSettings->paperWhiteNits, 10000.0f);
        ImGui::EndDisabled();
        ImGui::TextWrapped("Paper white controls editor/UI brightness. Peak limits "
            "scene highlights and updates HDR10 display metadata when available.%s",
            hdrTransport ? "" : " These values are retained but do not alter SDR output.");

        ImGui::TextDisabled(
            "Double-click or Ctrl-click a numeric control to type a value.");
        // M9c C5: the project's scene-referred grade, folded into the output table
        // (a change rebakes it; no per-pixel cost).
        if (ImGui::TreeNode("Grading (project)")) {
            Iridium::Color::ColorGrade& g = outputSettings->grade;
            ImGui::TextDisabled("White balance");
            changed |= Reflection::DrawField("Temperature (K)", g.temperatureKelvin, 1500.0f, 20000.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The colour temperature of the light to neutralise. 6504 K\n"
                    "changes nothing; lower values cool the image, higher warm it.");
            changed |= Reflection::DrawField("Tint", g.tint, -1.0f, 1.0f);
            ImGui::TextDisabled("Tone and colour (ACEScct)");
            changed |= Reflection::DrawField("Contrast", g.contrast, 0.0f, 4.0f);
            changed |= Reflection::DrawField("Saturation", g.saturation, 0.0f, 4.0f);
            ImGui::TextDisabled("ASC CDL (per channel)");
            changed |= ImGui::DragFloat3("Slope", &g.slope.x, 0.005f, 0.0f, 8.0f);
            changed |= ImGui::DragFloat3("Offset", &g.offset.x, 0.002f, -1.0f, 1.0f);
            changed |= ImGui::DragFloat3("Power", &g.power.x, 0.005f, 0.1f, 8.0f);
            ImGui::TextDisabled("Lift / gamma / gain (per channel)");
            changed |= ImGui::DragFloat3("Lift", &g.lift.x, 0.002f, -1.0f, 1.0f);
            changed |= ImGui::DragFloat3("Gamma", &g.gamma.x, 0.005f, 0.1f, 8.0f);
            changed |= ImGui::DragFloat3("Gain", &g.gain.x, 0.005f, 0.0f, 8.0f);
            // M9c C5d: the perceptual set (OKLab).
            ImGui::TextDisabled("Perceptual (OKLab: lightness kept)");
            changed |= Reflection::DrawField("Perceptual saturation", g.perceptualSaturation, 0.0f, 4.0f);
            changed |= Reflection::DrawField("Vibrance", g.vibrance, -1.0f, 1.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Saturation that favours muted colours: raises dull tones\n"
                    "more than already-vivid ones (negative quietens them).");
            if (ImGui::TreeNode("Hue bands")) {
                static constexpr const char* BandNames[] = {
                    "Red", "Yellow", "Green", "Cyan", "Blue", "Magenta" };
                for (int b = 0; b < Iridium::Color::HueBandCount; ++b) {
                    ImGui::PushID(b);
                    ImGui::TextDisabled("%s", BandNames[b]);
                    auto& band = g.hueBands[b];
                    changed |= Reflection::DrawField("Hue shift (deg)", band.hueShiftDegrees, -60.0f, 60.0f);
                    changed |= Reflection::DrawField("Saturation", band.saturation, 0.0f, 4.0f);
                    changed |= Reflection::DrawField("Exposure (stops)", band.exposureStops, -4.0f, 4.0f);
                    ImGui::PopID();
                }
                ImGui::TreePop();
            }
            if (ImGui::TreeNode("Shadow / midtone / highlight tints")) {
                const auto tintRow = [&](const char* label, Iridium::Color::ZoneTint& t) {
                    ImGui::PushID(label);
                    ImGui::TextDisabled("%s", label);
                    changed |= Reflection::DrawField("Hue (deg)", t.hueDegrees, -360.0f, 360.0f);
                    changed |= Reflection::DrawField("Strength", t.strength, 0.0f, 1.0f);
                    ImGui::PopID();
                };
                tintRow("Shadows", g.shadowTint);
                tintRow("Midtones", g.midtoneTint);
                tintRow("Highlights", g.highlightTint);
                ImGui::TextDisabled("OKLab hues: red 29, orange 60, yellow 110, green 142,\n"
                    "teal 205, blue 264, magenta 328.");
                ImGui::TreePop();
            }
            // M9c C5c: the look LUT (applied last).
            ImGui::TextDisabled("Look LUT (ACEScct)");
            changed |= Iridium::drawColorLutPicker("Look LUT", g.lut, assetCatalog);
            ImGui::BeginDisabled(g.lut.isNil());
            changed |= Reflection::DrawField("LUT strength", g.lutStrength, 0.0f, 1.0f);
            ImGui::EndDisabled();
            {
                const auto looks = Iridium::Color::builtInLooks();
                if (ImGui::BeginCombo("Look", "Apply a look...")) {
                    for (const auto& look : looks) {
                        if (ImGui::Selectable(std::string(look.name).c_str())) {
                            // A look sets the controls; the chosen LUT stays.
                            const Iridium::AssetGuid keepLut = g.lut;
                            const float keepStrength = g.lutStrength;
                            g = look.grade;
                            g.lut = keepLut;
                            g.lutStrength = keepStrength;
                            changed = true;
                        }
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("%s", std::string(look.description).c_str());
                    }
                    ImGui::EndCombo();
                }
            }
            if (ImGui::Button("Reset grade")) {
                g = Iridium::Color::ColorGrade{};
                changed = true;
            }
            ImGui::TreePop();
        }
        // M9c C6: final-output dither.
        {
            Iridium::OutputDitherSettings& dither = outputSettings->dither;
            changed |= ImGui::Checkbox("Dither final output", &dither.enabled);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Adds sub-code-step noise at the last 8-bit (SDR) or 10-bit\n"
                    "(HDR10) write so smooth gradients do not band. scRGB needs none.\n"
                    "True black and white are never dithered.");
            ImGui::BeginDisabled(!dither.enabled);
            changed |= Reflection::DrawField("Dither strength (code steps)", dither.strength, 0.0f, 2.0f);
            ImGui::EndDisabled();
        }
        // M9d D4: the standard observer for spectral colour.
        {
            using Iridium::Color::StandardObserver;
            int observer = outputSettings->colorObserver ==
                StandardObserver::Cie2015TwoDegree ? 1 : 0;
            const char* observerItems[] = { "CIE 1931 (standard)", "CIE 2015 (cone fundamentals, default)" };
            if (ImGui::Combo("Standard observer", &observer, observerItems,
                    IM_ARRAYSIZE(observerItems))) {
                outputSettings->colorObserver = observer == 1
                    ? StandardObserver::Cie2015TwoDegree
                    : StandardObserver::Cie1931TwoDegree;
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("How a light spectrum becomes a colour. It affects colours computed\n"
                    "from physics: lights and emission set by temperature.\n"
                    "CIE 1931 is the observer every RGB colour space is defined by.\n"
                    "CIE 2015 models the eye more accurately; it is aligned to CIE 1931\n"
                    "so daylight white is the same under both.");
        }
        // M9d D5: thin-film interference (iridescence).
        {
            changed |= ImGui::Checkbox("Thin-film interference", &outputSettings->thinFilm);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The colours of soap films, oil and coated metal, computed over the\n"
                    "whole spectrum. Off: materials render without their thin film.");
            ImGui::BeginDisabled(!outputSettings->thinFilm);
            changed |= Reflection::DrawField("Thin-film strength",
                outputSettings->thinFilmStrength, 0.0f, 1.0f);
            int model = outputSettings->thinFilmLegacyCosine ? 1 : 0;
            const char* modelItems[] = { "Spectral", "Three-cosine tint (diagnostic)" };
            if (ImGui::Combo("Thin-film model", &model, modelItems, IM_ARRAYSIZE(modelItems))) {
                outputSettings->thinFilmLegacyCosine = model == 1;
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Spectral is the physical model. The three-cosine tint is what the\n"
                    "engine used before; it is kept only to compare against.");
            ImGui::EndDisabled();
        }
        // M9d D6: dispersion in glass.
        {
            changed |= ImGui::Checkbox("Dispersion", &outputSettings->dispersion);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Glass bends blue light more than red, which puts colour fringes on\n"
                    "what is seen through it. Only materials authored with dispersion are\n"
                    "affected. Off: glass bends every colour alike.");
            ImGui::BeginDisabled(!outputSettings->dispersion);
            changed |= Reflection::DrawField("Dispersion strength",
                outputSettings->dispersionStrength, 0.0f, 1.0f);
            changed |= ImGui::SliderInt("Dispersion samples",
                &outputSettings->dispersionSamples, 1, 16);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Wavelengths looked up per pixel of dispersive glass when temporal\n"
                    "anti-aliasing is on. More is smoother in motion and costs more.");
            changed |= ImGui::SliderInt("Dispersion samples (no TAA)",
                &outputSettings->dispersionStaticSamples, 1, 32);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Wavelengths looked up per pixel when temporal anti-aliasing is off.\n"
                    "Too few shows separate coloured copies instead of a smooth fringe.");
            ImGui::EndDisabled();
        }
        // M9d D7: emissive balance.
        {
            changed |= Reflection::DrawField("Emissive balance",
                outputSettings->emissiveBalance, 0.0f, 1.0f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Saturated glowing surfaces look brighter than white ones of the same\n"
                    "measured brightness. Toward 1, each emitter is dimmed by how much brighter\n"
                    "its colour looks, so equally strong signs look equally bright.\n"
                    "0 leaves every emitter as authored. Emission from temperature and\n"
                    "emissive textures' own colours are not changed.");
        }
        if (ImGui::Button("Reset output defaults")) {
            outputSettings->manualExposureEv = 0.0f;
            outputSettings->paperWhiteNits = 203.0f;
            outputSettings->peakNits = 1000.0f;
            changed = true;
        }
        outputSettings->changed |= changed;
        }

        if (show(1)) {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Text("Lighting and shadows");
        ImGui::Text("Directional resolution: %u x %u",
            shadowSettings->directionalResolution,
            shadowSettings->directionalResolution);
        ImGui::TextDisabled(
            "Resolution is allocated at startup; use --shadow-directional-resolution.");
        ImGui::Text("Spot atlas: %u x %u",
            shadowSettings->spotAtlasResolution,
            shadowSettings->spotAtlasResolution);
        ImGui::TextDisabled(
            "Allocated at startup; use --shadow-spot-atlas-resolution.");
        ImGui::Text("Point cube pools: 256x%u, 512x%u, 1024x%u",
            shadowSettings->pointPool256Capacity,
            shadowSettings->pointPool512Capacity,
            shadowSettings->pointPool1024Capacity);
        ImGui::TextDisabled(
            "Point resolution is selected per light; pool capacities allocate at startup.");
        ImGui::TextWrapped("High-end defaults reserve 4096 directional maps and an "
            "8192 spot atlas. Ultra spot lights receive 4096 tiles; Ultra point "
            "lights receive 1024 cube faces. Lower per-light qualities reduce cost.");
        constexpr const char* filterModes[]{
            "Fixed 5x5 PCF", "Contact-hardening PCSS" };
        int filterMode = static_cast<int>(shadowSettings->filterMode);
        bool shadowChanged = ImGui::Combo("Shadow filter", &filterMode,
            filterModes, static_cast<int>(std::size(filterModes)));
        shadowSettings->filterMode = static_cast<Iridium::ShadowFilterMode>(
            filterMode);
        constexpr const char* qualityProfiles[]{
            "Low", "Medium", "High", "Ultra", "Cinematic" };
        int qualityProfile = static_cast<int>(shadowSettings->qualityProfile);
        shadowChanged |= ImGui::Combo("Shadow quality ceiling",
            &qualityProfile, qualityProfiles,
            static_cast<int>(std::size(qualityProfiles)));
        shadowSettings->qualityProfile =
            static_cast<Iridium::ShadowQualityProfile>(qualityProfile);
        shadowChanged |= Reflection::DrawField(
            "Directional source diameter (degrees)",
            shadowSettings->directionalSourceAngularDiameterDegrees,
            0.0f, 5.0f);
        shadowChanged |= Reflection::DrawField("Maximum penumbra (texels)",
            shadowSettings->maximumPenumbraTexels, 1.0f, 128.0f);
        const Iridium::ShadowFilterProfile activeFilter =
            Iridium::shadowFilterProfile(shadowSettings->qualityProfile);
        ImGui::TextDisabled("Profile: %u blocker / %u filter samples",
            activeFilter.blockerSearchSamples, activeFilter.filterSamples);
        int maximumLights = static_cast<int>(
            shadowSettings->maximumDirectionalLights);
        shadowChanged |= Reflection::DrawField(
            "Shadowed directional lights", maximumLights, 1,
            static_cast<int>(Iridium::kDirectionalShadowLightCapacity));
        shadowSettings->maximumDirectionalLights =
            static_cast<uint32_t>(maximumLights);
        int cascadeUpdates = static_cast<int>(
            shadowSettings->maximumCascadeUpdatesPerLight);
        shadowChanged |= Reflection::DrawField(
            "Cascade updates / light / frame", cascadeUpdates, 1,
            static_cast<int>(Iridium::kDirectionalShadowCascadeCount));
        shadowSettings->maximumCascadeUpdatesPerLight =
            static_cast<uint32_t>(cascadeUpdates);
        shadowChanged |= Reflection::DrawField(
            "Directional coverage (meters)",
            shadowSettings->directionalMaximumDistanceMeters,
            1.0f, 100000.0f);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Project/profile maximum. The active camera far plane "
                "may shorten coverage but cannot dilute cascades beyond this distance.");
        }
        shadowChanged |= Reflection::DrawField("Cascade split blend",
            shadowSettings->directionalSplitLambda, 0.0f, 1.0f);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Higher values place more cascade resolution near the "
                "camera; lower values distribute it more evenly over view distance.");
        }
        shadowChanged |= Reflection::DrawField("Cascade guard band",
            shadowSettings->directionalGuardBandFraction, 0.0f, 0.25f);
        shadowChanged |= Reflection::DrawField("Depth padding (meters)",
            shadowSettings->directionalDepthPaddingMeters, 0.0f, 1000.0f);
        ImGui::SeparatorText("Directional Receiver Bias");
        shadowChanged |= Reflection::DrawField("Depth bias (shadow texels)",
            shadowSettings->directionalReceiverDepthBiasTexels, 0.0f, 8.0f);
        shadowChanged |= Reflection::DrawField(
            "Receiver-plane clamp (shadow texels)",
            shadowSettings->directionalReceiverPlaneClampTexels, 0.0f, 8.0f);
        shadowChanged |= Reflection::DrawField("Normal offset (shadow texels)",
            shadowSettings->directionalNormalOffsetTexels, 0.0f, 4.0f);
        ImGui::TextWrapped("Receiver-plane compensation follows the local surface "
            "slope across filter taps. The geometric-normal offset is bounded by "
            "the active cascade's world texel size.");
        int spotBudgetMebiTexels = static_cast<int>(
            shadowSettings->maximumSpotRenderedTexelsPerFrame /
            texelsPerMebiTexel);
        shadowChanged |= Reflection::DrawField(
            "Spot update budget (MiTexels / frame)",
            spotBudgetMebiTexels, 1, 64);
        shadowSettings->maximumSpotRenderedTexelsPerFrame =
            static_cast<uint64_t>(spotBudgetMebiTexels) *
            texelsPerMebiTexel;
        int compatibleStaleFrames = static_cast<int>(
            shadowSettings->maximumCompatibleSpotStaleFrames);
        shadowChanged |= Reflection::DrawField(
            "Compatible stale spot frames", compatibleStaleFrames, 0, 8);
        shadowSettings->maximumCompatibleSpotStaleFrames =
            static_cast<uint32_t>(compatibleStaleFrames);
        int pointBudgetMebiTexels = static_cast<int>(
            shadowSettings->maximumPointRenderedTexelsPerFrame /
            texelsPerMebiTexel);
        shadowChanged |= Reflection::DrawField(
            "Point update budget (MiTexels / frame)",
            pointBudgetMebiTexels, 1, 128);
        shadowSettings->maximumPointRenderedTexelsPerFrame =
            static_cast<uint64_t>(pointBudgetMebiTexels) *
            texelsPerMebiTexel;
        int compatiblePointStaleFrames = static_cast<int>(
            shadowSettings->maximumCompatiblePointStaleFrames);
        shadowChanged |= Reflection::DrawField(
            "Compatible stale point frames", compatiblePointStaleFrames, 0, 8);
        shadowSettings->maximumCompatiblePointStaleFrames =
            static_cast<uint32_t>(compatiblePointStaleFrames);
        ImGui::TextWrapped("Per-light Casts shadows, Shadow quality, and Priority "
            "remain editable on each Light component in the Inspector.");
        if (ImGui::Button("Reset shadow defaults")) {
            const uint32_t activeResolution =
                shadowSettings->directionalResolution;
            const uint32_t activeSpotResolution =
                shadowSettings->spotAtlasResolution;
            const std::array activePointCapacities{
                shadowSettings->pointPool256Capacity,
                shadowSettings->pointPool512Capacity,
                shadowSettings->pointPool1024Capacity };
            *shadowSettings = Iridium::ProjectShadowSettings{};
            shadowSettings->directionalResolution = activeResolution;
            shadowSettings->spotAtlasResolution = activeSpotResolution;
            shadowSettings->pointPool256Capacity = activePointCapacities[0];
            shadowSettings->pointPool512Capacity = activePointCapacities[1];
            shadowSettings->pointPool1024Capacity = activePointCapacities[2];
            shadowChanged = true;
        }
        *shadowSettingsChanged |= shadowChanged;
        }

        if (show(2)) {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Text("Reflection probes");
        int captureBudgetMebiTexels = static_cast<int>(
            reflectionProbeSettings->maximumRenderedTexelsPerFrame /
            texelsPerMebiTexel);
        bool probeChanged = Reflection::DrawField(
            "Capture update budget (MiTexels / frame)",
            captureBudgetMebiTexels, 1, 128);
        reflectionProbeSettings->maximumRenderedTexelsPerFrame =
            static_cast<uint64_t>(captureBudgetMebiTexels) *
            texelsPerMebiTexel;
        int facesPerProbe = static_cast<int>(
            reflectionProbeSettings->maximumFacesPerProbePerFrame);
        probeChanged |= Reflection::DrawField(
            "Faces / probe / frame", facesPerProbe, 1, 6);
        reflectionProbeSettings->maximumFacesPerProbePerFrame =
            static_cast<uint32_t>(facesPerProbe);
        int capturesInFlight = static_cast<int>(
            reflectionProbeSettings->maximumCapturesInFlight);
        probeChanged |= Reflection::DrawField(
            "Captures in flight", capturesInFlight, 1, 4);
        reflectionProbeSettings->maximumCapturesInFlight =
            static_cast<uint32_t>(capturesInFlight);
        int realtimeInterval = static_cast<int>(
            reflectionProbeSettings->minimumRealtimeFramesBetweenCaptures);
        probeChanged |= Reflection::DrawField(
            "Realtime minimum frame interval", realtimeInterval, 1, 600);
        reflectionProbeSettings->minimumRealtimeFramesBetweenCaptures =
            static_cast<uint32_t>(realtimeInterval);
        int prefilterSamples = static_cast<int>(
            reflectionProbeSettings->prefilterSampleCount);
        probeChanged |= Reflection::DrawField(
            "GGX prefilter samples", prefilterSamples, 64, 1024);
        reflectionProbeSettings->prefilterSampleCount =
            static_cast<uint32_t>(prefilterSamples);
        ImGui::TextWrapped("Capture resolution and clip range remain per-probe. "
            "Realtime capture is intentionally cadence-limited; On demand is "
            "the recommended default for stable high-fidelity scenes.");
        if (ImGui::Button("Reset reflection probe defaults")) {
            *reflectionProbeSettings =
                Iridium::ProjectReflectionProbeSettings{};
            probeChanged = true;
        }
        *reflectionProbeSettingsChanged |= probeChanged;
        }
        if (show(3)) {
            ImGui::SeparatorText("Transparency");
            constexpr const char* budgets[]{"Use material / primitive policy", "2 interfaces (Ordinary2)",
                "4 interfaces (Hero4)", "8 interfaces (Cinematic8)"};
            int choice = *layeredInterfaceOverride == 2 ? 1 : *layeredInterfaceOverride == 4 ? 2 :
                *layeredInterfaceOverride == 8 ? 3 : 0;
            if (ImGui::Combo("Layered Glass interface budget", &choice, budgets, 4))
                *layeredInterfaceOverride = choice == 0 ? 0 : 1 << choice;
            ImGui::TextWrapped("Session-only live override for the scene and asset viewer. "
                "It does not change saved material or primitive policies. Choose Use material / primitive policy to restore them.");
            ImGui::TextWrapped("Interfaces are glass surfaces, not transparent objects: a closed shell usually uses "
                "two interfaces. This control only affects surfaces already resolved as Layered Glass; it does not "
                "change Thin Glass, Sorted Surface, opaque bulbs, or invalid-volume fallbacks.");
            ImGui::TextWrapped("Higher tiers increase GPU and memory cost. Atlas area caps remain enforced: "
                "Ordinary2 uses up to 1/4 of the view area, Hero4 1/2, Cinematic8 the full area. "
                "Overflow uses a bounded fallback, not unlimited accurate layers.");
            if (*layeredInterfaceOverride != 0) {
                ImGui::TextColored(ImVec4(1, .85f, .2f, 1), "Project-session override active: authored Layered Glass quality is temporarily replaced.");
            }
            ImGui::TextWrapped("Missing headlight bulbs are not proof of a layer-budget problem. "
                "Check the resolved transparency class and isolate the bulb geometry before changing its material.");
        }
        if (show(4)) {
            ImGui::SeparatorText("Anti-aliasing");
            constexpr const char* modes[]{"Off", "Temporal (TAA)"};
            int choice = outputSettings->antiAliasing == Iridium::AntiAliasingMode::Taa ? 1 : 0;
            if (ImGui::Combo("Anti-aliasing", &choice, modes, 2)) {
                outputSettings->antiAliasing = choice == 1
                    ? Iridium::AntiAliasingMode::Taa : Iridium::AntiAliasingMode::None;
                outputSettings->changed = true;
            }
            ImGui::TextWrapped("Temporal anti-aliasing jitters the camera by a sub-pixel amount each frame "
                "and accumulates the result. Changing the mode rebuilds the frame graph at the next frame "
                "boundary; accumulated history starts over.");
            if (!outputSettings->antiAliasingDiagnostic.empty())
                ImGui::TextColored(ImVec4(1, .4f, .3f, 1), "%s", outputSettings->antiAliasingDiagnostic.c_str());

            // M9.8: motion behaviour presets and the full tuning (live).
            Iridium::TemporalAntiAliasingTuning& taa = outputSettings->taaTuning;
            ImGui::BeginDisabled(outputSettings->antiAliasing != Iridium::AntiAliasingMode::Taa);
            struct Preset { const char* name; float minimum; float motionPixels; };
            constexpr Preset presets[]{
                { "Sharp (crisp motion, more crawl)", 0.70f, 2.0f },
                { "Balanced", 0.85f, 6.0f },
                { "Stable (calm motion, softer)", 0.92f, 16.0f },
            };
            int preset = 3;
            for (int index = 0; index < 3; ++index) {
                if (taa.minimumHistoryWeight == presets[index].minimum &&
                    taa.motionPixelsForMinimum == presets[index].motionPixels)
                    preset = index;
            }
            const char* presetName = preset < 3 ? presets[preset].name : "Custom";
            if (ImGui::BeginCombo("Motion preset", presetName)) {
                for (int index = 0; index < 3; ++index) {
                    if (ImGui::Selectable(presets[index].name, preset == index)) {
                        taa.minimumHistoryWeight = presets[index].minimum;
                        taa.motionPixelsForMinimum = presets[index].motionPixels;
                        outputSettings->changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip("How much each new (jittered) frame replaces the accumulated image while "
                    "the camera or objects move. Sharp follows motion closely but fine edges crawl; Stable keeps "
                    "more history, so edges stay calm and motion is slightly softer.");
            if (ImGui::TreeNode("Advanced TAA tuning")) {
                const auto slider = [&](const char* label, float& value, float minimum, float maximum,
                        const char* format, const char* help) {
                    if (ImGui::SliderFloat(label, &value, minimum, maximum, format,
                            ImGuiSliderFlags_AlwaysClamp))
                        outputSettings->changed = true;
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", help);
                };
                slider("History weight in motion", taa.minimumHistoryWeight, 0.5f, 0.98f, "%.2f",
                    "The share of the accumulated image kept per frame at full motion. Higher = calmer edges "
                    "in motion but softer, with more lag.");
                if (taa.minimumHistoryWeight > taa.maximumHistoryWeight)
                    taa.maximumHistoryWeight = taa.minimumHistoryWeight;
                slider("Motion for full response", taa.motionPixelsForMinimum, 0.5f, 64.0f, "%.1f px",
                    "How many pixels per frame of motion it takes to reach the motion history weight. Larger "
                    "values keep slow movement calm.");
                slider("History weight (still)", taa.stillHistoryWeight, 0.8f, 0.99f, "%.3f",
                    "History kept per frame where nothing moves. Higher = smoother and more stable stills, "
                    "slower to settle after a change.");
                slider("Still clip width", taa.staticVarianceGamma, 1.0f, 4.0f, "%.2f",
                    "How far still pixels' history may differ from the current frame before it is clipped. "
                    "Wider keeps thin details steady; narrower reacts faster to lighting changes.");
                slider("Reconstruction sharpness", taa.reconstructionSharpness, 2.0f, 10.0f, "%.1f",
                    "Sharpness of the filter that combines each frame's jittered samples. Higher = crisper "
                    "texture, slightly more shimmer.");
                if (ImGui::Button("Reset TAA tuning")) {
                    taa = Iridium::TemporalAntiAliasingTuning{};
                    outputSettings->changed = true;
                }
                ImGui::TreePop();
            }
            ImGui::EndDisabled();
        }
        if (show(5)) {
            const auto tip = [](const char* text) {
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", text);
            };
            const auto slider = [&](const char* label, float& value, float minimum, float maximum,
                    const char* format, const char* help) {
                if (ImGui::SliderFloat(label, &value, minimum, maximum, format,
                        ImGuiSliderFlags_AlwaysClamp))
                    outputSettings->changed = true;
                tip(help);
            };

            ImGui::SeparatorText("Exposure");
            bool autoExposure = outputSettings->exposureMode == Iridium::ExposureMode::Auto;
            if (ImGui::Checkbox("Auto-exposure", &autoExposure)) {
                outputSettings->exposureMode = autoExposure
                    ? Iridium::ExposureMode::Auto : Iridium::ExposureMode::Manual;
                outputSettings->changed = true;
            }
            tip("Meters the scene each frame and adapts like an eye. Off: the fixed exposure from "
                "Display and HDR > Scene exposure (EV). On, that value is exposure compensation.");
            Iridium::AutoExposureSettings& ae = outputSettings->autoExposure;
            ImGui::BeginDisabled(!autoExposure);
            int curve = ae.adaptation == Iridium::ExposureAdaptation::Linear ? 1 : 0;
            constexpr const char* curves[]{ "Exponential (smooth)", "Linear" };
            if (ImGui::Combo("Adaptation curve", &curve, curves, 2)) {
                ae.adaptation = curve == 1 ? Iridium::ExposureAdaptation::Linear
                                           : Iridium::ExposureAdaptation::Exponential;
                outputSettings->changed = true;
            }
            tip("Exponential closes a share of the remaining gap each second: big changes start fast "
                "and ease in. Linear moves at a fixed EV per second and stops abruptly at the target.");
            const bool linear = ae.adaptation == Iridium::ExposureAdaptation::Linear;
            slider("Speed up (to brighter)", ae.speedUpEvPerSecond, 0.05f, 10.0f,
                linear ? "%.2f EV/s" : "%.2f /s",
                "How fast the eye adjusts when the scene gets brighter. Exponential: a rate per "
                "second (1 = about 63% of the gap in one second). Linear: EV per second.");
            slider("Speed down (to darker)", ae.speedDownEvPerSecond, 0.05f, 10.0f,
                linear ? "%.2f EV/s" : "%.2f /s",
                "How fast the eye adjusts when the scene gets darker. Real eyes adapt to darkness "
                "more slowly than to brightness.");
            ImGui::BeginDisabled(linear);
            slider("Max speed", ae.maximumEvPerSecond, 0.0f, 10.0f,
                ae.maximumEvPerSecond > 0.0f ? "%.2f EV/s" : "unlimited",
                "Exponential only: caps how many EV per second the exposure may move (0: no cap). "
                "Use it to soften very large jumps, such as stepping from a dark room into daylight.");
            ImGui::EndDisabled();
            slider("Min EV100", ae.minimumEv100, -10.0f, 20.0f, "%.1f",
                "The darkest exposure auto-exposure may choose (lower EV100 = brighter image in "
                "dark scenes). Raise it to keep night scenes dark.");
            slider("Max EV100", ae.maximumEv100, -10.0f, 20.0f, "%.1f",
                "The brightest-scene exposure auto-exposure may choose. Lower it so bright skies "
                "can stay bright instead of being pulled down to grey.");
            if (ae.maximumEv100 < ae.minimumEv100) ae.maximumEv100 = ae.minimumEv100;
            slider("Low percentile", ae.lowPercentile, 0.0f, 0.99f, "%.2f",
                "Metering ignores this darkest share of the pixels (deep shadows, black sky).");
            slider("High percentile", ae.highPercentile, 0.01f, 1.0f, "%.2f",
                "Metering ignores the brightest share above this point (the sun, light sources, "
                "specular highlights), so they do not darken the whole image.");
            if (ae.highPercentile <= ae.lowPercentile) ae.highPercentile = ae.lowPercentile + 0.01f;
            slider("Centre weighting", ae.centreWeight, 0.0f, 1.0f, "%.2f",
                "0 meters the whole frame equally; 1 weights the centre of the view up to 16x, like "
                "a camera's centre-weighted metering.");
            slider("Perceived brightness", ae.perceivedBrightness, 0.0f, 1.0f, "%.2f",
                "0 meters light as a light meter does. Toward 1, saturated colours count for more, "
                "as they look brighter to the eye than a grey of the same measured brightness, so a "
                "frame full of saturated colour is exposed a little darker.");
            if (ImGui::TreeNode("Histogram range")) {
                slider("Histogram min EV100", ae.histogramMinEv100, -16.0f, 10.0f, "%.1f",
                    "The darkest luminance the metering histogram can see.");
                slider("Histogram max EV100", ae.histogramMaxEv100, 0.0f, 26.0f, "%.1f",
                    "The brightest luminance the metering histogram can see.");
                if (ae.histogramMaxEv100 <= ae.histogramMinEv100)
                    ae.histogramMaxEv100 = ae.histogramMinEv100 + 1.0f;
                ImGui::TreePop();
            }
            ImGui::EndDisabled();
            if (ImGui::Button("Reset exposure defaults")) {
                ae = Iridium::AutoExposureSettings{};
                outputSettings->changed = true;
            }
            if (!outputSettings->exposureDiagnostic.empty())
                ImGui::TextColored(ImVec4(1, .4f, .3f, 1), "%s", outputSettings->exposureDiagnostic.c_str());

            ImGui::SeparatorText("Bloom");
            Iridium::BloomSettings& bloom = outputSettings->bloom;
            if (ImGui::Checkbox("Bloom", &bloom.enabled)) outputSettings->changed = true;
            tip("Scatters bright light into a glow, as a camera lens does. Turning it on or off "
                "rebuilds the frame graph at the next frame boundary; every other setting applies "
                "immediately.");
            ImGui::BeginDisabled(!bloom.enabled);
            slider("Intensity", bloom.intensity, 0.0f, 0.25f, "%.3f",
                "Without a threshold: the share of all light scattered into the glow, taken from the "
                "image (energy-conserving). With a threshold: how strongly the light above it is added.");
            slider("Radius", bloom.radius, 0.05f, 1.0f, "%.2f",
                "How far the glow spreads. Low values give a tight core around bright sources, as a "
                "good lens does; 1 spreads the light evenly across every blur size (a wide haze).");
            slider("Threshold", bloom.threshold, 0.0f, 16.0f,
                bloom.threshold > 0.0f ? "%.2f" : "off",
                "Only light brighter than this blooms, measured after exposure (1 is roughly diffuse "
                "white), so the same value works with auto-exposure. 0 lets all light bloom.");
            ImGui::BeginDisabled(bloom.threshold <= 0.0f);
            slider("Threshold knee", bloom.knee, 0.0f, 4.0f, "%.2f",
                "Softens the threshold: light within this distance of it blooms partially, so bright "
                "areas fade into the glow instead of switching on abruptly.");
            ImGui::EndDisabled();
            if (ImGui::ColorEdit3("Tint", bloom.tint.data(), ImGuiColorEditFlags_Float))
                outputSettings->changed = true;
            tip("Colours the scattered light (linear). White keeps the source colours.");
            int levels = static_cast<int>(bloom.levels);
            if (ImGui::SliderInt("Levels", &levels, 1, 8, "%d", ImGuiSliderFlags_AlwaysClamp)) {
                bloom.levels = static_cast<uint32_t>(levels);
                outputSettings->changed = true;
            }
            tip("How many blur sizes the glow is built from (each doubles the size). More levels reach "
                "farther. Changing it rebuilds the frame graph.");
            int karis = static_cast<int>(bloom.karis);
            constexpr const char* karisModes[]{ "Auto (off with TAA)", "Off", "On" };
            if (ImGui::Combo("Anti-firefly filter", &karis, karisModes, 3)) {
                bloom.karis = static_cast<Iridium::BloomKarisMode>(karis);
                outputSettings->changed = true;
            }
            tip("Suppresses flickering glow from tiny, very bright points; it also removes some of "
                "their energy. Auto turns it off when TAA already stabilises them.");
            ImGui::EndDisabled();
            if (ImGui::Button("Reset bloom defaults")) {
                const bool enabled = bloom.enabled;
                bloom = Iridium::BloomSettings{};
                bloom.enabled = enabled;
                outputSettings->changed = true;
            }
            if (!outputSettings->bloomDiagnostic.empty())
                ImGui::TextColored(ImVec4(1, .4f, .3f, 1), "%s", outputSettings->bloomDiagnostic.c_str());

            // M9c C7: motion blur.
            ImGui::SeparatorText("Motion blur");
            Iridium::MotionBlurSettings& blur = outputSettings->motionBlur;
            if (ImGui::Checkbox("Motion blur", &blur.enabled)) outputSettings->changed = true;
            tip("Smears moving things along their motion over the shutter interval, as a camera "
                "does. Off by default. Turning it on or off rebuilds the frame graph at the next "
                "frame boundary.");
            ImGui::BeginDisabled(!blur.enabled);
            slider("Strength", blur.strength, 0.0f, 2.0f, "%.2f",
                "Scales the blur length (1 = the shutter's true length).");
            slider("Shutter angle", blur.shutterAngleDegrees, 0.0f, 360.0f, "%.0f deg",
                "How long the shutter stays open, as a fraction of a frame (180 = half, the film "
                "standard). Looks the same at any frame rate. A scene camera whose true settings "
                "drive motion blur uses its shutter speed instead.");
            int radius = static_cast<int>(blur.maxRadiusPixels);
            if (ImGui::SliderInt("Maximum radius (px)", &radius, 8, 128, "%d",
                    ImGuiSliderFlags_AlwaysClamp)) {
                blur.maxRadiusPixels = static_cast<uint32_t>(radius);
                outputSettings->changed = true;
            }
            tip("The longest blur, in pixels either side, before clamping. Also the reconstruction's "
                "tile size: changing it rebuilds the frame graph.");
            int samples = static_cast<int>(blur.samples);
            if (ImGui::SliderInt("Samples", &samples, 4, 64, "%d", ImGuiSliderFlags_AlwaysClamp)) {
                blur.samples = static_cast<uint32_t>(samples);
                outputSettings->changed = true;
            }
            tip("Taps per pixel along the motion: more is smoother and costs more.");
            bool optimized = blur.quality == Iridium::MotionBlurQuality::Optimized;
            if (ImGui::Checkbox("Optimized reconstruction", &optimized)) {
                blur.quality = optimized ? Iridium::MotionBlurQuality::Optimized
                    : Iridium::MotionBlurQuality::Full;
                outputSettings->changed = true;
            }
            tip("Where everything nearby moves together (a camera pan), a cheaper exact average; "
                "fewer taps for short blurs. Measured at about 2-6% more error than the full "
                "reconstruction for 35-60% less cost.");
            ImGui::EndDisabled();
            if (ImGui::Button("Reset motion blur defaults")) {
                const bool enabled = blur.enabled;
                blur = Iridium::MotionBlurSettings{};
                blur.enabled = enabled;
                outputSettings->changed = true;
            }
            if (!outputSettings->motionBlurDiagnostic.empty())
                ImGui::TextColored(ImVec4(1, .4f, .3f, 1), "%s",
                    outputSettings->motionBlurDiagnostic.c_str());

            // M9c C8: depth of field.
            ImGui::SeparatorText("Depth of field");
            Iridium::DepthOfFieldSettings& dof = outputSettings->depthOfField;
            if (ImGui::Checkbox("Depth of field", &dof.enabled)) outputSettings->changed = true;
            tip("Blurs what is nearer or farther than the focus distance, as a real lens does. "
                "It follows the viewing camera's true settings (aperture, focal length, focus "
                "distance, blades), so it shows only through a camera whose true settings are "
                "on and drive depth of field. Off by default. Turning it on or off rebuilds the "
                "frame graph at the next frame boundary.");
            ImGui::BeginDisabled(!dof.enabled);
            slider("Strength##dof", dof.strength, 0.0f, 2.0f, "%.2f",
                "Scales the blur (1 = the lens's true circle of confusion).");
            int dofRadius = static_cast<int>(dof.maxRadiusPixels);
            if (ImGui::SliderInt("Maximum radius (px)##dof", &dofRadius, 8, 128, "%d",
                    ImGuiSliderFlags_AlwaysClamp)) {
                dof.maxRadiusPixels = static_cast<uint32_t>(dofRadius);
                outputSettings->changed = true;
            }
            tip("The largest blur radius, in pixels, before clamping. Also the gather's tile "
                "size: changing it rebuilds the frame graph.");
            int rings = static_cast<int>(dof.rings);
            if (ImGui::SliderInt("Rings", &rings, 2, 16, "%d", ImGuiSliderFlags_AlwaysClamp)) {
                dof.rings = static_cast<uint32_t>(rings);
                outputSettings->changed = true;
            }
            tip("Sampling rings over the blur: more is smoother and costs more (taps grow with "
                "the square).");
            bool dofOptimized = dof.quality == Iridium::DepthOfFieldQuality::Optimized;
            if (ImGui::Checkbox("Optimized gather##dof", &dofOptimized)) {
                dof.quality = dofOptimized ? Iridium::DepthOfFieldQuality::Optimized
                    : Iridium::DepthOfFieldQuality::Full;
                outputSettings->changed = true;
            }
            tip("Strongly blurred areas are gathered at half resolution and upsampled; sharp and "
                "lightly blurred areas stay at full resolution. Much cheaper for wide apertures. "
                "Changing it rebuilds the frame graph.");
            ImGui::EndDisabled();
            if (ImGui::Button("Reset depth of field defaults")) {
                const bool enabled = dof.enabled;
                dof = Iridium::DepthOfFieldSettings{};
                dof.enabled = enabled;
                outputSettings->changed = true;
            }
            if (!outputSettings->depthOfFieldDiagnostic.empty())
                ImGui::TextColored(ImVec4(1, .4f, .3f, 1), "%s",
                    outputSettings->depthOfFieldDiagnostic.c_str());

            // M9c C9: lens effects (each off by default; post-process volumes can
            // override their strengths).
            ImGui::SeparatorText("Lens effects");
            Iridium::LensEffectsSettings& lens = outputSettings->lensEffects;
            if (ImGui::Checkbox("Vignette", &lens.vignette)) outputSettings->changed = true;
            tip("A stylistic darkening toward the corners. The natural lens vignette is "
                "separate: it follows the viewing camera's true settings (Inspector, Camera).");
            ImGui::BeginDisabled(!lens.vignette);
            slider("Intensity (stops)##vignette", lens.vignetteIntensity, 0.0f, 4.0f, "%.2f",
                "Darkening at the frame corner, in stops.");
            slider("Falloff##vignette", lens.vignetteFalloff, 0.5f, 8.0f, "%.2f",
                "How the darkening grows toward the edge: higher keeps more of the frame clear.");
            slider("Roundness##vignette", lens.vignetteRoundness, 0.0f, 1.0f, "%.2f",
                "1 is circular; 0 follows the frame's aspect.");
            ImGui::EndDisabled();
            if (ImGui::Checkbox("Chromatic aberration", &lens.chromaticAberration))
                outputSettings->changed = true;
            tip("Lateral colour fringes toward the frame edges, as a lens focuses each "
                "wavelength at a slightly different magnification. Neutral colours stay neutral.");
            ImGui::BeginDisabled(!lens.chromaticAberration);
            slider("Strength##ca", lens.chromaticAberrationStrength, 0.0f, 2.0f, "%.2f",
                "1 separates the spectrum's ends by 0.6% of the half-diagonal at the corner.");
            int caSamples = static_cast<int>(lens.chromaticAberrationSamples);
            if (ImGui::SliderInt("Spectral samples", &caSamples, 3, 16, "%d",
                    ImGuiSliderFlags_AlwaysClamp)) {
                lens.chromaticAberrationSamples = static_cast<uint32_t>(caSamples);
                outputSettings->changed = true;
            }
            tip("Samples across the spectrum: more gives smoother fringes at a higher cost.");
            ImGui::EndDisabled();
            if (ImGui::Checkbox("Film grain", &lens.filmGrain)) outputSettings->changed = true;
            tip("Grain in the scene's light, before tone mapping, so it looks the same in SDR "
                "and HDR. Repeats exactly for the same frame.");
            ImGui::BeginDisabled(!lens.filmGrain);
            slider("Intensity##grain", lens.grainIntensity, 0.0f, 1.0f, "%.2f",
                "1 is a standard deviation of half a stop.");
            slider("Size##grain", lens.grainSize, 0.5f, 8.0f, "%.2f",
                "Grain size in pixels at 1080 lines (it scales with the output height).");
            slider("Colour##grain", lens.grainColour, 0.0f, 1.0f, "%.2f",
                "0 is monochrome grain; 1 is independent per channel.");
            slider("Highlight response##grain", lens.grainResponse, 0.0f, 2.0f, "%.2f",
                "How much the grain fades toward the highlights (0: even at every level).");
            ImGui::EndDisabled();
            if (ImGui::Checkbox("Lens flare", &lens.flare)) outputSettings->changed = true;
            tip("Ghosts (the scene reflected between lens surfaces, mirrored through the "
                "centre in the aperture's shape) and a diffraction starburst from the blades, "
                "taken from the bloom chain: only bright sources show. Turning it on or off "
                "rebuilds the frame graph.");
            ImGui::BeginDisabled(!lens.flare);
            slider("Intensity##flare", lens.flareIntensity, 0.0f, 4.0f, "%.2f",
                "Scales the light the ghosts and starburst take from each source.");
            slider("Threshold##flare", lens.flareThreshold, 0.0f, 64.0f, "%.2f",
                "Only light brighter than this (exposed units, 1 is about diffuse white) "
                "feeds the flare. 0 takes all light: the lens's faint veiling glare.");
            int ghosts = static_cast<int>(lens.flareGhosts);
            if (ImGui::SliderInt("Ghosts", &ghosts, 0, 8, "%d", ImGuiSliderFlags_AlwaysClamp)) {
                lens.flareGhosts = static_cast<uint32_t>(ghosts);
                outputSettings->changed = true;
            }
            slider("Ghost size", lens.flareGhostSize, 0.25f, 4.0f, "%.2f",
                "Scales the ghosts' aperture images.");
            slider("Starburst", lens.flareStarburst, 0.0f, 4.0f, "%.2f",
                "Diffraction spikes from the blades (0: none; a round aperture has none).");
            slider("Starburst length", lens.flareStarburstLength, 0.25f, 4.0f, "%.2f",
                "1 reaches a quarter of the frame height.");
            int blades = lens.flareBlades;
            if (ImGui::SliderInt("Blades##flare", &blades, 0, 16, blades < 3 ? "Round" : "%d",
                    ImGuiSliderFlags_AlwaysClamp)) {
                lens.flareBlades = blades;
                outputSettings->changed = true;
            }
            tip("The aperture when the viewing camera's true settings are off (with them on, "
                "the camera's blades, curvature and rotation apply).");
            slider("Blade rotation##flare", lens.flareBladeRotationDegrees, 0.0f, 360.0f,
                "%.0f deg", "Rotates the aperture (and so the spikes).");
            ImGui::EndDisabled();
            if (ImGui::Button("Reset lens effect defaults")) {
                lens = Iridium::LensEffectsSettings{};
                outputSettings->changed = true;
            }
            if (!outputSettings->lensEffectsDiagnostic.empty())
                ImGui::TextColored(ImVec4(1, .4f, .3f, 1), "%s",
                    outputSettings->lensEffectsDiagnostic.c_str());
        }
        if (show(6)) {
            // M7-AF: material texture anisotropic filtering (applies live).
            ImGui::SeparatorText("Texture filtering");
            constexpr uint32_t levels[]{ 1, 2, 4, 8, 16 };
            constexpr const char* names[]{ "Off (trilinear)", "2x", "4x", "8x", "16x" };
            int choice = 0;
            for (int index = 0; index < 5; ++index)
                if (levels[index] == outputSettings->textureAnisotropy) choice = index;
            if (ImGui::Combo("Anisotropic filtering", &choice, names, 5)) {
                outputSettings->textureAnisotropy = levels[choice];
                outputSettings->changed = true;
            }
            ImGui::TextWrapped("Keeps material textures sharp on surfaces seen at a steep angle (roads, "
                "floors, lettering on the ground). Off uses trilinear filtering, which blurs them early. "
                "Applies from the next frame without reloading textures; render targets, shadows and "
                "lookup tables are not affected.");
            if (outputSettings->effectiveTextureAnisotropy != outputSettings->textureAnisotropy)
                ImGui::Text("Active: %ux (device limit)", outputSettings->effectiveTextureAnisotropy);
            if (!outputSettings->textureAnisotropyDiagnostic.empty())
                ImGui::TextColored(ImVec4(1, .4f, .3f, 1), "%s",
                    outputSettings->textureAnisotropyDiagnostic.c_str());
        }
        if (show(7)) {
            // M8b.6: which path draws clustered models (applies at the next start).
            ImGui::SeparatorText("Geometry path");
            int geometryPath = static_cast<int>(outputSettings->geometryPath);
            if (ImGui::Combo("Clustered models", &geometryPath,
                    "Automatic\0Indexed (whole meshes)\0Virtualized (required)\0")) {
                outputSettings->geometryPath =
                    static_cast<Iridium::GeometryPath>(geometryPath);
                outputSettings->changed = true;
            }
            ImGui::TextWrapped("Automatic draws models cooked with a cluster hierarchy as "
                "clusters when the graphics card supports mesh shaders, and as whole meshes "
                "otherwise. Indexed always draws whole meshes (their cluster data is not "
                "loaded). Virtualized refuses to start on a card that cannot draw clusters. "
                "Takes effect the next time the project starts.");
            ImGui::Text("This run: %s", outputSettings->geometryVirtualized
                ? "clusters" : "whole meshes (indexed)");
            // M8b.8: a debug aid, not saved with the project.
            ImGui::BeginDisabled(!outputSettings->geometryVirtualized);
            ImGui::Checkbox("Freeze cluster culling (debug)",
                &outputSettings->freezeGeometryCulling);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Culling keeps the camera it has now. Move the camera "
                    "to see what was kept and what was rejected as off-screen or hidden. "
                    "Clustered models only; not saved.");
            }
            // M8: the virtualized geometry detail level (applies live).
            ImGui::SeparatorText("Virtualized geometry detail");
            if (!outputSettings->geometryVirtualized)
                ImGui::TextWrapped("This run draws through the indexed path, so "
                    "these values are saved "
                    "with the project but change nothing on screen now.");
            if (ImGui::SliderFloat("Allowed error (pixels)",
                    &outputSettings->geometryErrorPixels, 0.25f, 16.0f, "%.2f",
                    ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp))
                outputSettings->changed = true;
            ImGui::TextWrapped("How far a surface may sit from its full-detail shape on screen "
                "before finer triangles are drawn. 1 is the default; lower keeps more detail "
                "and draws more triangles, higher draws fewer and softens fine relief first.");
            if (ImGui::SliderFloat("Shadow allowed error (texels)",
                    &outputSettings->geometryShadowErrorTexels, 0.1f, 16.0f, "%.2f",
                    ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp))
                outputSettings->changed = true;
            ImGui::TextWrapped("The same limit for shadow casters, in shadow-map texels.");
            if (ImGui::Button("Reset geometry detail")) {
                outputSettings->geometryErrorPixels = 1.0f;
                outputSettings->geometryShadowErrorTexels = 1.0f;
                outputSettings->changed = true;
            }
            // M8b.4: the cluster page pool (applies at the next start).
            ImGui::SeparatorText("Virtualized geometry streaming");
            bool streaming = outputSettings->geometryPageBudgetMiB != 0;
            if (ImGui::Checkbox("Stream geometry pages", &streaming)) {
                outputSettings->geometryPageBudgetMiB = streaming ? 1024u : 0u;
                outputSettings->changed = true;
            }
            if (streaming) {
                int budget = static_cast<int>(outputSettings->geometryPageBudgetMiB);
                if (ImGui::SliderInt("Page pool (MiB)", &budget, 64,
                        static_cast<int>(Iridium::GeometryClusterPoolMaximumMiB), "%d",
                        ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) {
                    outputSettings->geometryPageBudgetMiB = static_cast<uint32_t>(budget);
                    outputSettings->changed = true;
                }
            }
            ImGui::TextWrapped("Off keeps every model's full detail in video memory. On keeps "
                "only the coarse levels and loads finer pages from disk as the view needs "
                "them, within this much memory; a pool that is too small shows coarser "
                "geometry, never holes. Takes effect the next time the project starts.");
            if (outputSettings->geometryPageBudgetActiveMiB != 0)
                ImGui::Text("This run: streaming, %u MiB pool",
                    outputSettings->geometryPageBudgetActiveMiB);
            else
                ImGui::TextUnformatted("This run: everything resident");
        }
        ImGui::EndChild();
    }

    // 3. CLEANUP
    ImGui::End();
}
