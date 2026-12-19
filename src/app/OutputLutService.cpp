#include "app/OutputLutService.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <stdexcept>

namespace Iridium {
    namespace {

        // The pinned LUTs' shaper (assets/color/*.json): log2 offset over
        // [2^-10, 2^16]. Generated tables keep the bottom (the output pass assumes
        // it) and may fit the top to the transform's input clamp.
        constexpr float MinimumLog2 = -10.0f;
        constexpr float MaximumLog2 = 16.0f;

        [[nodiscard]] bool samePrimaries(const Color::ColourPrimaries& a,
            const Color::ColourPrimaries& b) noexcept {
            const auto same = [](Color::Chromaticity x, Color::Chromaticity y) {
                return x.x == y.x && x.y == y.y;
            };
            return same(a.red, b.red) && same(a.green, b.green) &&
                same(a.blue, b.blue) && same(a.white, b.white);
        }

        [[nodiscard]] Color::OutputOperatorParameters parametersOf(
            const OutputLutRequest& request) noexcept {
            Color::OutputOperatorParameters parameters{};
            parameters.academyExactGamutEdge = request.academyExactGamutEdge;
            parameters.referenceWhiteNits = request.referenceWhiteNits;
            parameters.gamutCompressionStart = request.gamutCompressionStart;
            parameters.gamutCompressionFocus = request.gamutCompressionFocus;
            parameters.adaptation = request.adaptation;
            if (request.hdr) {
                parameters.peakNits = request.peakNits;
                parameters.limitingPrimaries = request.limitingPrimaries;
                parameters.encodingPrimaries = Color::Aces2Gamut::Rec2020;
            }
            else {
                parameters.peakNits = 100.0f;
                parameters.limitingPrimaries = Color::Aces2Gamut::Rec709;
                parameters.encodingPrimaries = Color::Aces2Gamut::Rec709;
            }
            return parameters;
        }

        // M9c C5e: what a table bakes before the operator: the folded volume / camera
        // grade (when settled), then the project grade: op(G_project(G_volume(x))).
        struct BakeGrade {
            Color::ColorGradeFunction volume;
            Color::ColorGradeFunction project;
            [[nodiscard]] bool isIdentity() const noexcept {
                return volume.isIdentity() && project.isIdentity();
            }
            [[nodiscard]] glm::vec3 apply(glm::vec3 v) const noexcept {
                return project.apply(volume.apply(v));
            }
        };

        [[nodiscard]] BakeGrade bakeGradeOf(const OutputLutRequest& request) {
            return { Color::ColorGradeFunction(request.volumeGrade, request.volumeGradeLut),
                Color::ColorGradeFunction(request.grade, request.gradeLut) };
        }

        // The shaper top: the operator's input limit, or, when a grade darkens the
        // top, the scene value the grade takes up to that limit (grey ramp, in
        // doublings, capped at half-float range).
        [[nodiscard]] float shaperTop(const Color::IOutputOperator& op,
            const BakeGrade& grade) {
            const float limit = op.traits().inputLimit;
            if (grade.isIdentity()) return limit;
            float top = limit;
            const auto reaches = [&](float s) {
                const glm::vec3 g = grade.apply(glm::vec3(s));
                return std::min({ g.x, g.y, g.z }) >= limit;
            };
            while (!reaches(top) && top < 32768.0f) top *= 2.0f;
            return std::min(top, 65504.0f);
        }

        [[nodiscard]] Color::AcesOutputLut emptyLut(const OutputLutRequest& request,
            const Color::IOutputOperator& op, const BakeGrade& grade) {
            Color::AcesOutputLut lut;
            lut.size = (std::max)(request.lutSize, 2u);
            lut.minimumLog2 = MinimumLog2;
            // Above the input clamp the operator is constant per channel, which
            // the sampler's coordinate clamp reproduces (lane L-precision).
            lut.maximumLog2 = request.fitShaperToInputClamp
                ? std::log2(shaperTop(op, grade)) : MaximumLog2;
            if (request.halfPrecision) lut.rgba16f.resize(lut.nodeCount() * 4);
            else lut.rgba32f.resize(lut.nodeCount() * 4);
            return lut;
        }

        // One y-slice (size x size nodes), at its atlas texels
        // (Color::AcesOutputLut::texelIndex).
        void bakeSlice(const Color::IOutputOperator& op, const BakeGrade& grade,
            Color::Aces2Encoding encoding, const std::vector<float>& axis,
            uint32_t y, Color::AcesOutputLut& lut) {
            const uint32_t n = lut.size;
            const uint32_t columns = lut.tileColumns();
            for (uint32_t z = 0; z < n; ++z) {
                for (uint32_t x = 0; x < n; ++x) {
                    // An identity grade returns its input untouched (bit-exact).
                    const glm::vec3 encoded = Color::encodeAces2Display(
                        op.evaluate(grade.apply({ axis[x], axis[y], axis[z] })), encoding);
                    const size_t texel =
                        Color::AcesOutputLut::texelIndex(n, columns, x, y, z) * 4;
                    if (lut.halfPrecision()) {
                        lut.rgba16f[texel + 0] = glm::packHalf1x16(encoded.x);
                        lut.rgba16f[texel + 1] = glm::packHalf1x16(encoded.y);
                        lut.rgba16f[texel + 2] = glm::packHalf1x16(encoded.z);
                        lut.rgba16f[texel + 3] = glm::packHalf1x16(1.0f);
                    }
                    else {
                        lut.rgba32f[texel + 0] = encoded.x;
                        lut.rgba32f[texel + 1] = encoded.y;
                        lut.rgba32f[texel + 2] = encoded.z;
                        lut.rgba32f[texel + 3] = 1.0f;
                    }
                }
            }
        }

        [[nodiscard]] std::vector<float> shaperAxis(const Color::AcesOutputLut& lut) {
            std::vector<float> axis(lut.size);
            for (uint32_t i = 0; i < lut.size; ++i) {
                // As tools/color/BakeAces2Lut.py shaper_inverse, rounded to float.
                const double log2Value = lut.minimumLog2 +
                    (static_cast<double>(i) / (lut.size - 1)) *
                    (static_cast<double>(lut.maximumLog2) - lut.minimumLog2);
                axis[i] = static_cast<float>(std::exp2(log2Value) -
                    std::exp2(static_cast<double>(lut.minimumLog2)));
            }
            return axis;
        }

    } // namespace

    bool operator==(const OutputLutRequest& a, const OutputLutRequest& b) noexcept {
        if (a.outputOperator != b.outputOperator || a.hdr != b.hdr) return false;
        if (a.generates() != b.generates()) return false;
        if (!a.generates()) return true;
        // Every operator but ACES 2 takes the reference white; the gamut controls
        // are Iridium Neutral's.
        if (a.outputOperator != Color::OutputOperator::Aces2 &&
            a.referenceWhiteNits != b.referenceWhiteNits) return false;
        if (a.outputOperator == Color::OutputOperator::IridiumNeutral &&
            (a.gamutCompressionStart != b.gamutCompressionStart ||
                a.gamutCompressionFocus != b.gamutCompressionFocus)) return false;
        // Settings an operator ignores, or two spellings of the identity, do not
        // rebake.
        if (a.appliesAdaptation() != b.appliesAdaptation()) return false;
        if (a.appliesAdaptation() && !(a.adaptation == b.adaptation)) return false;
        if (!(a.grade == b.grade) || a.gradeLut != b.gradeLut) return false;
        if (!(a.volumeGrade == b.volumeGrade) || a.volumeGradeLut != b.volumeGradeLut)
            return false;
        if (a.academyExactGamutEdge != b.academyExactGamutEdge ||
            a.lutSize != b.lutSize || a.fitShaperToInputClamp != b.fitShaperToInputClamp ||
            a.halfPrecision != b.halfPrecision) return false;
        if (!a.hdr) return true;
        return a.peakNits == b.peakNits &&
            samePrimaries(a.limitingPrimaries, b.limitingPrimaries);
    }

    struct OutputLutService::Bake final : Tasks::TaskSet {
        Bake(const OutputLutRequest& requestIn)
            // Normal priority, not Background: the frame loop waits for this bake
            // when the output changes class (SDR to HDR, startup), and a Background
            // bake queues behind asset cooks. A long cook held every background slot
            // and the engine froze on the wait until it finished. Normal work is not
            // gated, and workers take it before any background chunk.
            : TaskSet(Tasks::TaskPriority::Normal, (std::max)(requestIn.lutSize, 2u), 1,
                  "output_lut.bake"),
              request(requestIn),
              op(Color::makeOutputOperator(requestIn.outputOperator, parametersOf(requestIn))),
              grade(bakeGradeOf(requestIn)),
              encoding(requestIn.hdr ? Color::Aces2Encoding::St2084Pq
                  : Color::Aces2Encoding::SrgbPiecewise),
              lut(emptyLut(requestIn, *op, grade)), axis(shaperAxis(lut)),
              started(std::chrono::steady_clock::now()) {}

        void execute(Tasks::TaskRange range, uint32_t) override {
            for (uint32_t y = range.begin; y < range.end; ++y)
                bakeSlice(*op, grade, encoding, axis, y, lut);
        }

        OutputLutRequest request;
        std::shared_ptr<const Color::IOutputOperator> op;
        BakeGrade grade;
        Color::Aces2Encoding encoding;
        Color::AcesOutputLut lut;
        std::vector<float> axis;
        std::chrono::steady_clock::time_point started;
    };

    OutputLutService::OutputLutService(Tasks::TaskSystem& tasks) : tasks_(tasks) {}

    OutputLutService::~OutputLutService() {
        waitForPending();
    }

    void OutputLutService::request(const OutputLutRequest& request) {
        // Already the newest: queued, in flight (and not discarded), or loaded.
        if (pending_) {
            if (*pending_ == request) return;
        }
        else if (bake_ && !discardBake_) {
            if (bake_->request == request) return;
        }
        else if (loadedRequest_ && *loadedRequest_ == request) {
            return;
        }
        if (!request.generates()) {
            // Supersedes any bake: an in-flight result is discarded on completion.
            pending_.reset();
            if (bake_) discardBake_ = true;
            ready_ = Color::loadAcesOutputLut(std::filesystem::path(PROJECT_ROOT_DIR) /
                "assets" / "color" / (request.hdr ? "aces2_p3d65_1000nit_rec2100_pq_128.irlt"
                    : "aces2_rec709_100nit_srgb_128.irlt"));
            loadedRequest_ = request;
            return;
        }
        if (bake_) {
            pending_ = request;   // starts when the current bake completes
            return;
        }
        startBake(request);
    }

    void OutputLutService::startBake(const OutputLutRequest& request) {
        discardBake_ = false;
        bake_ = std::make_unique<Bake>(request);
        tasks_.submit(*bake_);
    }

    void OutputLutService::completeBake() {
        if (!bake_ || !bake_->isComplete()) return;
        std::unique_ptr<Bake> done = std::move(bake_);
        lastBakeMs_ = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - done->started).count();
        const bool keep = !discardBake_ && !pending_ && !done->wasCancelled();
        discardBake_ = false;
        if (keep) {
            ready_ = std::move(done->lut);
            loadedRequest_ = done->request;
        }
        if (pending_) {
            const OutputLutRequest next = *pending_;
            pending_.reset();
            startBake(next);
        }
    }

    std::optional<Color::AcesOutputLut> OutputLutService::takeReady() {
        completeBake();
        if (!ready_) return std::nullopt;
        std::optional<Color::AcesOutputLut> result = std::move(ready_);
        ready_.reset();
        published_ = loadedRequest_;
        return result;
    }

    void OutputLutService::waitForPending() {
        while (bake_) {
            tasks_.wait(*bake_);
            completeBake();   // may start a queued bake
        }
    }

    Color::AcesOutputLut OutputLutService::bakeNow(const OutputLutRequest& request,
        Tasks::TaskSystem* tasks) {
        if (!request.generates())
            throw std::invalid_argument("bakeNow bakes generated LUTs only");
        Bake bake(request);
        if (tasks) {
            tasks->submit(bake);
            tasks->wait(bake);
        }
        else {
            for (uint32_t y = 0; y < bake.lut.size; ++y)
                bakeSlice(*bake.op, bake.grade, bake.encoding, bake.axis, y, bake.lut);
        }
        return std::move(bake.lut);
    }

} // namespace Iridium
