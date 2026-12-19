#include "renderer/color/OutputOperator.h"

#include "renderer/color/CompatibilityOperators.h"
#include "renderer/color/IridiumNeutral.h"

#include <stdexcept>

namespace Iridium::Color {

    namespace {

        // ACES 2 (decision 2's engine-owned transform) behind the operator interface.
        class Aces2Operator final : public IOutputOperator {
        public:
            explicit Aces2Operator(const OutputOperatorParameters& p)
                : transform_([&p] {
                    Aces2DisplayParameters d{};
                    d.peakLuminanceNits = p.peakNits;
                    d.limitingPrimaries = p.limitingPrimaries;
                    d.encodingPrimaries = p.encodingPrimaries;
                    d.academyExactGamutEdge = p.academyExactGamutEdge;
                    d.adaptation = p.adaptation;
                    return d;
                }()) {}

            [[nodiscard]] glm::vec3 evaluate(glm::vec3 acesCg) const noexcept override {
                return transform_.evaluate(acesCg);
            }

            [[nodiscard]] OutputOperatorTraits traits() const noexcept override {
                OutputOperatorTraits t;
                t.minimumPeakNits = 100.0f;
                t.maximumPeakNits = 10000.0f;
                t.hueSpace = "ACES 2 JMh (Hellwig 2022, dim surround)";
                t.perChannel = false;
                t.admissibleAsDefault = true;
                t.inputLimit = transform_.summary().forwardLimit;
                return t;
            }

        private:
            Aces2OutputTransform transform_;
        };

    } // namespace

    std::shared_ptr<const IOutputOperator> makeOutputOperator(OutputOperator id,
        const OutputOperatorParameters& parameters) {
        switch (id) {
        case OutputOperator::Aces2:
            return std::make_shared<Aces2Operator>(parameters);
        case OutputOperator::IridiumNeutral:
            return std::make_shared<IridiumNeutral>(parameters);
        case OutputOperator::AgX:
            return std::make_shared<AgX>(parameters);
        case OutputOperator::KhronosPbrNeutral:
            return std::make_shared<KhronosPbrNeutral>(parameters);
        case OutputOperator::AcesFittedLegacy:
        case OutputOperator::IdentityClampDiagnostic:
            break;
        }
        throw std::invalid_argument(
            "Legacy fitted and identity are shader-only operators (no CPU operator).");
    }

    std::string_view outputOperatorSettingName(OutputOperator id) noexcept {
        switch (id) {
        case OutputOperator::Aces2: return "aces2";
        case OutputOperator::IridiumNeutral: return "neutral";
        case OutputOperator::AgX: return "agx";
        case OutputOperator::KhronosPbrNeutral: return "pbr-neutral";
        case OutputOperator::AcesFittedLegacy: return "legacy";
        case OutputOperator::IdentityClampDiagnostic: return "identity";
        }
        return "aces2";
    }

} // namespace Iridium::Color
