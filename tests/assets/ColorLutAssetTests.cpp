// M9c C5c: look LUT assets: .cube parsing (3D, 1D, Resolve shaper + 3D, errors),
// tetrahedral sampling, the importer (extension ownership, settings), and the cooked
// product round trip.
#include "assets/AssetImport.h"
#include "assets/color/ColorLutProduct.h"
#include "assets/color/CubeLutImporter.h"
#include "renderer/color/ColorGrade.h"
#include "renderer/color/ColorLut.h"

#include <array>
#include <cmath>
#include <iostream>
#include <string>

namespace {

#define CHECK(value) do { if (!(value)) { std::cerr << "check failed at " \
    << __LINE__ << ": " #value "\n"; return false; } } while (false)

    using Iridium::Color::ColorLut;

    // A size^3 .cube of f, over [lo, hi].
    template <typename F>
    std::string cube3D(uint32_t size, F f, float lo = 0.0f, float hi = 1.0f) {
        std::string text = "TITLE \"test\"\n# comment\nLUT_3D_SIZE " + std::to_string(size) + "\n";
        if (lo != 0.0f || hi != 1.0f)
            text += "DOMAIN_MIN " + std::to_string(lo) + " " + std::to_string(lo) + " " +
                std::to_string(lo) + "\nDOMAIN_MAX " + std::to_string(hi) + " " +
                std::to_string(hi) + " " + std::to_string(hi) + "\n";
        for (uint32_t b = 0; b < size; ++b)
            for (uint32_t g = 0; g < size; ++g)
                for (uint32_t r = 0; r < size; ++r) {
                    const float s = (hi - lo) / static_cast<float>(size - 1);
                    const glm::vec3 v = f(glm::vec3(lo + r * s, lo + g * s, lo + b * s));
                    text += std::to_string(v.x) + " " + std::to_string(v.y) + " " +
                        std::to_string(v.z) + "\n";
                }
        return text;
    }

    float worst(glm::vec3 a, glm::vec3 b) {
        return std::max({ std::fabs(a.x - b.x), std::fabs(a.y - b.y), std::fabs(a.z - b.z) });
    }

    bool parsesAndSamples() {
        // Identity: exact at and between nodes (tetrahedral reproduces linear maps).
        const auto identity = Iridium::Color::parseCubeLut(cube3D(5, [](glm::vec3 v) { return v; }));
        CHECK(identity.lut && identity.lut->valid() && identity.title == "test" && !identity.resampled);
        float e = 0.0f;
        for (float x = 0.0f; x <= 1.0f; x += 0.07f)
            e = std::max(e, worst(identity.lut->sample({ x, 1.0f - x, x * x }), { x, 1.0f - x, x * x }));
        CHECK(e < 1e-5f);
        // Any affine map is exact too; clamped outside the domain.
        const auto affine = [](glm::vec3 v) {
            return glm::vec3(0.8f * v.x + 0.1f * v.y, 0.2f + 0.5f * v.z, v.x - 0.3f * v.y + 0.2f * v.z);
        };
        const auto a = Iridium::Color::parseCubeLut(cube3D(3, affine, 0.0f, 1.5f));
        CHECK(a.lut && a.lut->domainMax == glm::vec3(1.5f));
        CHECK(worst(a.lut->sample({ 0.3f, 1.2f, 0.7f }), affine({ 0.3f, 1.2f, 0.7f })) < 1e-4f);
        CHECK(worst(a.lut->sample({ 2.0f, -1.0f, 0.5f }), affine({ 1.5f, 0.0f, 0.5f })) < 1e-4f);
        // A curved function converges with size (33: within 1e-3).
        const auto curve = [](glm::vec3 v) { return v * v * (3.0f - 2.0f * v); };
        const auto c = Iridium::Color::parseCubeLut(cube3D(33, curve));
        e = 0.0f;
        for (float x = 0.01f; x < 1.0f; x += 0.053f)
            e = std::max(e, worst(c.lut->sample({ x, 0.5f * x, 1.0f - x }), curve({ x, 0.5f * x, 1.0f - x })));
        CHECK(e < 1e-3f);
        return true;
    }

    bool oneDimensionalAndShaper() {
        // A 1D LUT (squares each channel) resamples onto a 65^3 grid.
        std::string text = "LUT_1D_SIZE 1024\n";
        for (int i = 0; i < 1024; ++i) {
            const float x = i / 1023.0f;
            text += std::to_string(x * x) + " " + std::to_string(x * x) + " " + std::to_string(x * x) + "\n";
        }
        const auto one = Iridium::Color::parseCubeLut(text);
        CHECK(one.lut && one.resampled && one.lut->size == ColorLut::ResampledSize);
        CHECK(worst(one.lut->sample(glm::vec3(0.5f, 0.25f, 0.75f)),
            glm::vec3(0.25f, 0.0625f, 0.5625f)) < 2e-4f);
        // Resolve form: a 1D shaper (x -> x/2 over [0, 2]) then a 3D identity on [0, 1].
        std::string shaper = "LUT_1D_SIZE 3\nLUT_1D_INPUT_RANGE 0 2\nLUT_3D_SIZE 2\n"
            "LUT_3D_INPUT_RANGE 0 1\n0 0 0\n0.5 0.5 0.5\n1 1 1\n";
        for (int b = 0; b < 2; ++b)
            for (int g = 0; g < 2; ++g)
                for (int r = 0; r < 2; ++r)
                    shaper += std::to_string(r) + " " + std::to_string(g) + " " + std::to_string(b) + "\n";
        const auto s = Iridium::Color::parseCubeLut(shaper);
        CHECK(s.lut && s.resampled && s.lut->domainMax == glm::vec3(2.0f));
        CHECK(worst(s.lut->sample({ 1.0f, 0.5f, 1.5f }), { 0.5f, 0.25f, 0.75f }) < 1e-5f);
        return true;
    }

    bool rejectsMalformed() {
        const std::array<std::string, 6> bad{
            "LUT_3D_SIZE 2\n0 0 0\n",                                    // too few rows
            "LUT_3D_SIZE 1\n0 0 0\n",                                    // size
            "LUT_3D_SIZE 2\nFOO 1\n",                                    // keyword
            "0 0 0\n",                                                    // no size
            "LUT_3D_SIZE 2\nDOMAIN_MIN 1 1 1\nDOMAIN_MAX 0 0 0\n" + std::string(8 * 6, ' '),
            "LUT_3D_SIZE 2\n0 0 0\n0 0 0\n0 0 0\n0 0 0\n0 0 0\n0 0 0\n0 0 0\n0 0 nan\n",
        };
        for (const std::string& text : bad) {
            const auto r = Iridium::Color::parseCubeLut(text);
            CHECK(!r.lut && !r.error.empty());
        }
        // CRLF and a byte-order mark are accepted.
        const auto crlf = Iridium::Color::parseCubeLut(
            "\xEF\xBB\xBFLUT_3D_SIZE 2\r\n0 0 0\r\n1 0 0\r\n0 1 0\r\n1 1 0\r\n0 0 1\r\n1 0 1\r\n0 1 1\r\n1 1 1\r\n");
        CHECK(crlf.lut.has_value());
        return true;
    }

    bool importerAndProduct() {
        const Iridium::ImporterRegistry registry = Iridium::createStandardAssetImporterRegistry();
        const std::string text = cube3D(9, [](glm::vec3 v) { return glm::vec3(v.y, v.z, v.x); });
        const auto bytes = std::as_bytes(std::span(text));
        const Iridium::ImporterSelection selected = registry.selectAutomatic("looks/rotate.CUBE", bytes);
        CHECK(selected.importer != nullptr &&
            selected.importer->descriptor().id == "iridium.color-lut.cube");
        Iridium::CubeLutImporter importer;
        CHECK(importer.descriptor().assetTypes.front() == Iridium::kColorLutAssetType);
        const auto settings = importer.normalizeSettings(1, nlohmann::json::object(), true);
        CHECK(settings.valid() && settings.values.at("input_space") == "acescct");
        CHECK(!importer.normalizeSettings(1, { { "input_space", "rec709" } }, true).valid());
        CHECK(!importer.normalizeSettings(1, { { "mystery", 1 } }, true).valid());
        const Iridium::ParsedSourceAsset parsed = importer.parse(
            { .relativePath = "looks/rotate.cube", .bytes = bytes }, settings);
        CHECK(!Iridium::hasCookErrors(parsed.diagnostics));
        const Iridium::CookProduct product = importer.cook(parsed, settings, {}, {});
        CHECK(!Iridium::hasCookErrors(product.diagnostics) && product.sections.size() == 1);
        Iridium::CookedArtifact artifact{ .artifactType = product.artifactType,
            .artifactSchemaVersion = product.artifactSchemaVersion, .sections = product.sections };
        const Iridium::CookedColorLutReadResult read = Iridium::readCookedColorLutProduct(artifact);
        CHECK(read.valid() && read.lut->size == 9);
        CHECK(worst(read.lut->sample({ 0.2f, 0.4f, 0.6f }), { 0.4f, 0.6f, 0.2f }) < 1e-5f);
        // A broken file is reported at import.
        const std::string broken = "LUT_3D_SIZE 3\n0 0 0\n";
        CHECK(Iridium::hasCookErrors(importer.parse({ .relativePath = "bad.cube",
            .bytes = std::as_bytes(std::span(broken)) }, settings).diagnostics));
        // A truncated product fails closed.
        artifact.sections[0].bytes.resize(artifact.sections[0].bytes.size() - 4);
        CHECK(!Iridium::readCookedColorLutProduct(artifact).valid());
        return true;
    }

    bool gradeApplies() {
        // In a grade, the LUT works in ACEScct and mixes by strength; an identity LUT
        // changes nothing, and a LUT that has not loaded applies nothing.
        const auto identityLut = std::make_shared<const ColorLut>(
            *Iridium::Color::parseCubeLut(cube3D(17, [](glm::vec3 v) { return v; }, 0.0f, 1.5f)).lut);
        Iridium::Color::ColorGrade g;
        g.lut = *Iridium::AssetGuid::parse("01890f4c-0000-7000-8000-000000000c5c");
        const glm::vec3 c(0.3f, 0.1f, 0.02f);
        CHECK(worst(Iridium::Color::ColorGradeFunction(g, identityLut).apply(c), c) < 1e-5f);
        CHECK(Iridium::Color::ColorGradeFunction(g).isIdentity());   // not loaded
        const auto swap = std::make_shared<const ColorLut>(*Iridium::Color::parseCubeLut(
            cube3D(17, [](glm::vec3 v) { return glm::vec3(v.z, v.y, v.x); }, 0.0f, 1.5f)).lut);
        const Iridium::Color::ColorGradeFunction full(g, swap);
        CHECK(worst(full.apply(c), glm::vec3(c.z, c.y, c.x)) < 1e-4f);
        g.lutStrength = 0.5f;
        const Iridium::Color::ColorGradeFunction half(g, swap);
        const glm::vec3 mixed = half.apply(c);
        CHECK(mixed.x < c.x && mixed.x > c.z && mixed.z > c.z && mixed.z < c.x);
        // The packed parameters and the CPU twin agree.
        const Iridium::Color::GradeShaderParameters p = half.shaderParameters();
        CHECK(p.texels[30].w == 1.0f && p.texels[31].w == 0.5f && p.texels[31].x == 1.5f);
        CHECK(worst(Iridium::Color::applyGradeShaderParameters(p, c, swap.get()), mixed) < 1e-7f);
        return true;
    }

} // namespace

int main() {
    const std::array tests{
        std::pair{ "parses and samples 3D", parsesAndSamples },
        std::pair{ "1D and Resolve shaper", oneDimensionalAndShaper },
        std::pair{ "rejects malformed", rejectsMalformed },
        std::pair{ "importer and product", importerAndProduct },
        std::pair{ "grade applies the LUT", gradeApplies },
    };
    for (const auto& [name, run] : tests) {
        if (!run()) { std::cerr << "[FAIL] " << name << '\n'; return 1; }
        std::cout << "[PASS] " << name << '\n';
    }
    return 0;
}
