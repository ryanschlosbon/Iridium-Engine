#pragma once

#include "app/OutputLutSettings.h"
#include "core/tasks/TaskSystem.h"
#include "renderer/color/Aces2.h"
#include "renderer/color/AcesOutputLut.h"
#include "renderer/color/ColorGrade.h"
#include "renderer/color/OutputOperator.h"

#include <cstdint>
#include <memory>
#include <optional>

namespace Iridium {

    // M9c C3: the output-transform LUT the output pass samples, in the existing
    // 128^3 log2-shaper form (so the shader and its cost are unchanged).
    //
    // Pinned: the Academy/OCIO ACES 2 LUTs under assets/color (the measurement route).
    // Generated: a production operator (Color::IOutputOperator: the engine-owned ACES 2
    // or Iridium Neutral) evaluated for the display: its peak and limiting gamut
    // (ADR-0018 decisions 2 and 3), baked on task-system workers off the frame, at
    // Normal priority so it is never stuck behind background asset cooks. A settings change during a bake keeps only the newest request.
    struct OutputLutRequest {
        OutputLutMode mode = OutputLutMode::Pinned;
        bool hdr = false;               // HDR transports share one PQ Rec.2100 LUT
        float peakNits = 1000.0f;       // HDR only (SDR is the 100-nit rendering)
        Color::ColourPrimaries limitingPrimaries = Color::Aces2Gamut::P3D65;  // HDR only
        bool academyExactGamutEdge = false;   // generated only (see Aces2DisplayParameters)
        // M9c C4: the operator the table bakes. Pinned tables exist for ACES 2 only;
        // Iridium Neutral always generates (with its reference white and gamut start).
        Color::OutputOperator outputOperator = Color::OutputOperator::Aces2;
        float referenceWhiteNits = 203.0f;
        float gamutCompressionStart = 0.8f;
        float gamutCompressionFocus = 0.0f;
        // M9d D2: the display's black level and the room's surround, applied by
        // Iridium Neutral and ACES 2. Anything but the identity generates (pinned
        // tables have none).
        Color::DisplayAdaptationSettings adaptation{};
        // M9c C5: the scene-referred grade folded in before the operator. A
        // non-identity grade always generates (pinned tables are ungraded).
        Color::ColorGrade grade{};
        // M9c C5c: the data of grade.lut once loaded (null: the bake applies no LUT
        // step). Compared by identity: a newly loaded LUT rebakes.
        std::shared_ptr<const Color::ColorLut> gradeLut;
        // M9c C5e: a settled volume / camera grade folded into the table (applied
        // before the project grade), with its LUT; identity for the base table.
        Color::ColorGrade volumeGrade{};
        std::shared_ptr<const Color::ColorLut> volumeGradeLut;
        // Generated table shape (owner gate 1: 192^3 RGBA16F, shaper top at the
        // transform's input clamp). 128 / unfitted / float reproduces the pinned
        // Academy tables' shape (oracle comparisons).
        uint32_t lutSize = 192;
        bool fitShaperToInputClamp = true;
        bool halfPrecision = true;

        // Pinned tables exist for ACES 2 only; every other operator generates.
        [[nodiscard]] bool generates() const noexcept {
            return mode == OutputLutMode::Generated ||
                outputOperator != Color::OutputOperator::Aces2 || !grade.isIdentity() ||
                !volumeGrade.isIdentity() || appliesAdaptation();
        }

        // True when the operator will change the image for the adaptation settings.
        [[nodiscard]] bool appliesAdaptation() const noexcept {
            return !adaptation.isIdentity() &&
                (outputOperator == Color::OutputOperator::Aces2 ||
                    outputOperator == Color::OutputOperator::IridiumNeutral);
        }

        friend bool operator==(const OutputLutRequest& a, const OutputLutRequest& b) noexcept;
    };

    class OutputLutService {
    public:
        explicit OutputLutService(Tasks::TaskSystem& tasks);
        ~OutputLutService();
        OutputLutService(const OutputLutService&) = delete;
        OutputLutService& operator=(const OutputLutService&) = delete;

        // Called at frame boundaries. A request equal to the published or pending
        // one does nothing. Pinned requests load synchronously (a file read, as
        // before); generated requests start or queue a background bake.
        void request(const OutputLutRequest& request);

        // The finished LUT of the newest request, once (then it is published).
        [[nodiscard]] std::optional<Color::AcesOutputLut> takeReady();

        // Blocks until the in-flight bake, if any, completes (startup and
        // shutdown only; never on a steady frame).
        void waitForPending();

        [[nodiscard]] const std::optional<OutputLutRequest>& published() const noexcept {
            return published_;
        }
        // Milliseconds the last generated bake took (wall clock, for evidence).
        [[nodiscard]] double lastBakeMilliseconds() const noexcept { return lastBakeMs_; }

        // The generated LUT of a request, baked on the calling thread with the given
        // task system (tests and tools).
        [[nodiscard]] static Color::AcesOutputLut bakeNow(const OutputLutRequest& request,
            Tasks::TaskSystem* tasks);

    private:
        struct Bake;
        void startBake(const OutputLutRequest& request);
        void completeBake();

        Tasks::TaskSystem& tasks_;
        std::unique_ptr<Bake> bake_;                  // in flight
        std::optional<OutputLutRequest> pending_;     // queued behind bake_
        std::optional<OutputLutRequest> published_;   // last handed out
        std::optional<OutputLutRequest> loadedRequest_;
        std::optional<Color::AcesOutputLut> ready_;
        bool discardBake_ = false;   // a pinned request superseded the bake
        double lastBakeMs_ = 0.0;
    };

} // namespace Iridium
