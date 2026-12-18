// M9d D3: texture colour gamuts. The settings and their cook-key rule, the
// conversion matrices and texel conversion, the manifest field, reading colour
// information embedded in PNG and JPEG files, and the glTF per-image setting.
#include "assets/model/GltfImageColorSpace.h"
#include "assets/texture/TextureColorGamut.h"
#include "assets/texture/TextureImporter.h"
#include "assets/texture/TextureProduct.h"
#include "assets/texture/TextureSourceColor.h"
#include "renderer/color/ColorScience.h"
#include "renderer/color/SceneColor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

    using namespace Iridium;
    using Json = nlohmann::json;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "  check failed: " #condition " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    bool near(double a, double b, double tolerance) {
        if (std::abs(a - b) <= tolerance) return true;
        std::cerr << "  " << a << " expected " << b << " (tolerance " << tolerance << ")\n";
        return false;
    }

    std::string text(const std::vector<std::byte>& bytes) {
        return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    bool hasCode(const std::vector<CookDiagnostic>& diagnostics, std::string_view code) {
        return std::any_of(diagnostics.begin(), diagnostics.end(),
            [code](const CookDiagnostic& d) { return d.code == code; });
    }

    // ------------------------------------------------------------ settings

    bool testSettings() {
        const Json base{ { "semantic", "color" }, { "view_color_space", "srgb" } };
        const TextureSettingsResult plain = canonicalizeTextureSettings(base);
        CHECK(plain.valid() && plain.settings->gamut.isDefault());
        // The default writes nothing: every existing cook key is unchanged.
        CHECK(text(plain.canonicalBytes).find("color_gamut") == std::string::npos);
        // An explicit default is the same settings and the same key.
        Json explicitDefault = base;
        explicitDefault["color_gamut"] = { { "source", "rec709" }, { "storage", "rec709" } };
        const TextureSettingsResult same = canonicalizeTextureSettings(explicitDefault);
        CHECK(same.valid() && same.canonicalBytes == plain.canonicalBytes);

        Json wide = base;
        wide["color_gamut"] = { { "source", "display-p3" }, { "storage", "acescg" } };
        const TextureSettingsResult p3 = canonicalizeTextureSettings(wide);
        CHECK(p3.valid());
        CHECK(p3.settings->gamut.source == TextureColorGamut::DisplayP3);
        CHECK(p3.settings->gamut.storage == TextureColorGamut::AcesCg);
        CHECK(p3.canonicalBytes != plain.canonicalBytes);
        CHECK(text(p3.canonicalBytes).find("\"color_gamut\":{\"source\":\"display-p3\","
            "\"storage\":\"acescg\"}") != std::string::npos);
        // The canonical form round-trips to the same bytes.
        CHECK(canonicalizeTextureSettings(Json::parse(text(p3.canonicalBytes)))
            .canonicalBytes == p3.canonicalBytes);
        // Storage in Rec.709 is a different product from storage in ACEScg.
        Json narrow = wide;
        narrow["color_gamut"]["storage"] = "rec709";
        CHECK(canonicalizeTextureSettings(narrow).canonicalBytes != p3.canonicalBytes);

        Json custom = base;
        custom["color_gamut"] = { { "source", "custom" }, { "storage", "acescg" },
            { "source_to_xyz_d50", { 0.6, 0.2, 0.15, 0.3, 0.6, 0.1, 0.02, 0.1, 0.7 } },
            { "source_gamma", 2.2 } };
        const TextureSettingsResult parsed = canonicalizeTextureSettings(custom);
        CHECK(parsed.valid() && parsed.settings->gamut.sourceGamma == 2.2f);
        CHECK(parsed.settings->gamut.sourceToXyzD50[4] == 0.6f);
        CHECK(canonicalizeTextureSettings(Json::parse(text(parsed.canonicalBytes)))
            .canonicalBytes == parsed.canonicalBytes);

        // Rejected: bad names, a storage that is not rec709 or acescg, a custom gamut
        // without its matrix, a matrix on a named gamut, a gamma out of range, and a
        // gamut on a texture that is not colour.
        const auto rejects = [&base](Json gamut, std::string_view code) {
            Json settings = base;
            settings["color_gamut"] = std::move(gamut);
            const TextureSettingsResult result = canonicalizeTextureSettings(settings);
            return !result.valid() && hasCode(result.diagnostics, code);
        };
        CHECK(rejects("display-p3", "TEXTURE_SETTINGS_FIELD_TYPE"));
        CHECK(rejects({ { "source", "adobe-rgb" } }, "TEXTURE_SETTINGS_ENUM"));
        CHECK(rejects({ { "source", "rec2020" }, { "storage", "display-p3" } },
            "TEXTURE_COLOR_GAMUT_STORAGE"));
        CHECK(rejects({ { "source", "custom" } }, "TEXTURE_COLOR_GAMUT_MATRIX"));
        CHECK(rejects({ { "source", "rec2020" }, { "source_to_xyz_d50", { 1, 0, 0 } } },
            "TEXTURE_COLOR_GAMUT_MATRIX"));
        CHECK(rejects({ { "source", "rec2020" }, { "source_gamma", 50 } },
            "TEXTURE_COLOR_GAMUT_GAMMA"));
        const TextureSettingsResult normal = canonicalizeTextureSettings({
            { "semantic", "normal" }, { "view_color_space", "linear" },
            { "color_gamut", { { "source", "display-p3" }, { "storage", "acescg" } } } });
        CHECK(!normal.valid() && hasCode(normal.diagnostics, "TEXTURE_COLOR_GAMUT_SEMANTIC"));

        // The importer accepts the key under strict settings.
        const TextureImporter importer;
        CHECK(importer.normalizeSettings(1, wide, true).valid());
        return true;
    }

    // ------------------------------------------------------------ matrices

    bool testMatrices() {
        const auto matrix = [](TextureColorGamut source, TextureColorGamut storage) {
            TextureGamutSettings settings;
            settings.source = source;
            settings.storage = storage;
            return textureGamutMatrix(settings);
        };
        const std::array<double, 9> identity{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
        CHECK(matrix(TextureColorGamut::Rec709, TextureColorGamut::Rec709) == identity);
        CHECK(matrix(TextureColorGamut::AcesCg, TextureColorGamut::AcesCg) == identity);

        // Rec.709 to ACEScg is the engine's frozen matrix, exactly.
        const std::array<double, 9> rec709 =
            matrix(TextureColorGamut::Rec709, TextureColorGamut::AcesCg);
        const Color::Rgb green = Color::linearSrgbToAcesCg({ 0.0, 1.0, 0.0 });
        CHECK(rec709[1] == green.r && rec709[4] == green.g && rec709[7] == green.b);

        // The wide gamuts fit inside AP1: no negative coefficient, and white stays
        // white (each row sums to 1), so converted texels stay within [0, 1].
        for (const TextureColorGamut source : { TextureColorGamut::DisplayP3,
                TextureColorGamut::Rec2020 }) {
            const std::array<double, 9> m = matrix(source, TextureColorGamut::AcesCg);
            for (size_t row = 0; row < 3; ++row) {
                CHECK(m[row * 3] > 0.0 && m[row * 3 + 1] > 0.0 && m[row * 3 + 2] > 0.0);
                CHECK(near(m[row * 3] + m[row * 3 + 1] + m[row * 3 + 2], 1.0, 1.0e-9));
            }
        }
        // Against ColorScience directly.
        const Color::Mat3 reference = Color::rgbToRgbMatrix(Color::Primaries::P3D65,
            Color::Primaries::Ap1, Color::AdaptationMethod::Bradford);
        const std::array<double, 9> p3 =
            matrix(TextureColorGamut::DisplayP3, TextureColorGamut::AcesCg);
        for (size_t row = 0; row < 3; ++row) {
            for (size_t column = 0; column < 3; ++column)
                CHECK(near(p3[row * 3 + column], reference.rows[row][column], 1.0e-12));
        }
        // Rec.709 storage of a wider gamut has negative coefficients: it clips.
        const std::array<double, 9> down =
            matrix(TextureColorGamut::Rec2020, TextureColorGamut::Rec709);
        CHECK(*std::min_element(down.begin(), down.end()) < 0.0);

        // A custom gamut given as Display P3's own D50 matrix equals the named one.
        const Color::Mat3 p3ToXyzD50 = Color::multiply(
            Color::chromaticAdaptationMatrix(Color::Whites::D65, Color::Whites::D50,
                Color::AdaptationMethod::Bradford),
            Color::rgbToXyzMatrix(Color::Primaries::P3D65));
        TextureGamutSettings custom;
        custom.source = TextureColorGamut::Custom;
        custom.storage = TextureColorGamut::AcesCg;
        for (size_t row = 0; row < 3; ++row) {
            for (size_t column = 0; column < 3; ++column)
                custom.sourceToXyzD50[row * 3 + column] =
                    static_cast<float>(p3ToXyzD50.rows[row][column]);
        }
        const std::array<double, 9> fromCustom = textureGamutMatrix(custom);
        for (size_t i = 0; i < 9; ++i) CHECK(near(fromCustom[i], p3[i], 2.0e-6));
        return true;
    }

    bool testConversion() {
        // Pure Display P3 red, green and a mid grey, sRGB-encoded, to ACEScg.
        FloatRgbaImage image{ 3, 1, { 1.0f, 0.0f, 0.0f, 0.25f,  0.0f, 1.0f, 0.0f, 1.0f,
            0.5f, 0.5f, 0.5f, 0.5f } };
        TextureGamutSettings settings;
        settings.source = TextureColorGamut::DisplayP3;
        settings.storage = TextureColorGamut::AcesCg;
        const std::array<double, 9> m = textureGamutMatrix(settings);
        convertTextureGamut(image, settings, true);
        for (size_t c = 0; c < 3; ++c) {
            // Red is the matrix's first column, re-encoded with the sRGB curve.
            CHECK(near(image.rgba[c], Color::encodeSrgb(m[c * 3]), 1.0e-6));
            CHECK(near(image.rgba[4 + c], Color::encodeSrgb(m[c * 3 + 1]), 1.0e-6));
            // Grey stays grey (white is preserved).
            CHECK(near(image.rgba[8 + c], 0.5, 1.0e-6));
        }
        CHECK(image.rgba[3] == 0.25f && image.rgba[7] == 1.0f && image.rgba[11] == 0.5f);
        // P3 red is outside Rec.709 but inside AP1: all three channels are positive.
        CHECK(image.rgba[0] > 0.0f && image.rgba[1] > 0.0f && image.rgba[2] > 0.0f);

        // Stored in Rec.709 instead, P3 red clips: red at 1, the others at 0.
        FloatRgbaImage clipped{ 1, 1, { 1.0f, 0.0f, 0.0f, 1.0f } };
        settings.storage = TextureColorGamut::Rec709;
        convertTextureGamut(clipped, settings, true);
        CHECK(clipped.rgba[0] == 1.0f && clipped.rgba[1] == 0.0f && clipped.rgba[2] == 0.0f);

        // A linear view converts without the curve.
        FloatRgbaImage linear{ 1, 1, { 0.25f, 0.5f, 0.75f, 1.0f } };
        settings.storage = TextureColorGamut::AcesCg;
        convertTextureGamut(linear, settings, false);
        CHECK(near(linear.rgba[0], m[0] * 0.25 + m[1] * 0.5 + m[2] * 0.75, 1.0e-6));

        // A pure-gamma source is decoded with its gamma and encoded with the sRGB curve.
        FloatRgbaImage gamma{ 1, 1, { 0.5f, 0.5f, 0.5f, 1.0f } };
        TextureGamutSettings gammaSettings;
        gammaSettings.sourceGamma = 2.2f;
        convertTextureGamut(gamma, gammaSettings, true);
        CHECK(near(gamma.rgba[0], Color::encodeSrgb(std::pow(0.5, 2.2)), 1.0e-6));

        // The default does nothing at all.
        FloatRgbaImage untouched{ 1, 1, { 0.1f, 0.2f, 0.3f, 0.4f } };
        const FloatRgbaImage before = untouched;
        convertTextureGamut(untouched, {}, true);
        CHECK(untouched == before);
        return true;
    }

    bool testManifest() {
        CookedTextureManifest manifest;
        manifest.width = 4;
        manifest.height = 4;
        manifest.storageFormat = TextureFormat::BC7_sRGB;
        manifest.viewColorSpace = TextureViewColorSpace::sRGB;
        manifest.semantic = TextureSemantic::Color;
        manifest.codecId = "test";
        manifest.mips.push_back({ 4, 4, 0, 16 });
        // Rec.709 is not written, so earlier manifests and products are unchanged.
        const std::vector<std::byte> plain = serializeTextureManifest(manifest);
        CHECK(text(plain).find("color_gamut") == std::string::npos);
        std::vector<CookDiagnostic> diagnostics;
        const auto readPlain = readTextureManifest(plain, diagnostics);
        CHECK(readPlain && readPlain->colorGamut == TextureColorGamut::Rec709);

        manifest.colorGamut = TextureColorGamut::AcesCg;
        const std::vector<std::byte> wide = serializeTextureManifest(manifest);
        CHECK(text(wide).find("\"color_gamut\":\"acescg\"") != std::string::npos);
        const auto readWide = readTextureManifest(wide, diagnostics);
        CHECK(readWide && *readWide == manifest);

        // A gamut texels are never stored in is rejected.
        Json bad = Json::parse(text(wide));
        bad["color_gamut"] = "display-p3";
        const std::string badText = bad.dump();
        const std::vector<std::byte> badBytes(
            reinterpret_cast<const std::byte*>(badText.data()),
            reinterpret_cast<const std::byte*>(badText.data() + badText.size()));
        CHECK(!readTextureManifest(badBytes, diagnostics));
        return true;
    }

    // ------------------------------------------------------------ embedded tags

    void be32(std::vector<std::byte>& out, uint32_t value) {
        for (int shift = 24; shift >= 0; shift -= 8)
            out.push_back(static_cast<std::byte>((value >> shift) & 0xFFu));
    }
    void be16(std::vector<std::byte>& out, uint32_t value) {
        out.push_back(static_cast<std::byte>((value >> 8u) & 0xFFu));
        out.push_back(static_cast<std::byte>(value & 0xFFu));
    }
    void tag(std::vector<std::byte>& out, const char* four) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::byte>(four[i]));
    }
    void fixed(std::vector<std::byte>& out, double value) {
        be32(out, static_cast<uint32_t>(static_cast<int32_t>(std::lround(value * 65536.0))));
    }

    enum class TestCurve { Srgb, Linear, Gamma22, Table };

    // A minimal matrix RGB ICC profile: header, tag table, the three colorants, one
    // tone curve and a description.
    std::vector<std::byte> makeIcc(const Color::Mat3& toXyzD50, TestCurve curve,
        const char* description, bool version4 = false) {
        struct Element {
            const char* signature;
            std::vector<std::byte> data;
        };
        std::vector<Element> elements;
        const char* colorants[3] = { "rXYZ", "gXYZ", "bXYZ" };
        for (size_t column = 0; column < 3; ++column) {
            std::vector<std::byte> data;
            tag(data, "XYZ ");
            be32(data, 0);
            for (size_t row = 0; row < 3; ++row) fixed(data, toXyzD50.rows[row][column]);
            elements.push_back({ colorants[column], std::move(data) });
        }
        std::vector<std::byte> trc;
        if (curve == TestCurve::Srgb) {
            tag(trc, "para");
            be32(trc, 0);
            be16(trc, 3);
            be16(trc, 0);
            for (const double p : { 2.4, 1.0 / 1.055, 0.055 / 1.055, 1.0 / 12.92, 0.04045 })
                fixed(trc, p);
        }
        else {
            tag(trc, "curv");
            be32(trc, 0);
            if (curve == TestCurve::Linear) be32(trc, 0);
            else if (curve == TestCurve::Gamma22) { be32(trc, 1); be16(trc, 0x0233); }
            else { be32(trc, 3); be16(trc, 0); be16(trc, 30000); be16(trc, 65535); }
            while (trc.size() % 4 != 0) trc.push_back(std::byte{ 0 });
        }
        elements.push_back({ "rTRC", std::move(trc) });
        std::vector<std::byte> desc;
        const size_t length = std::strlen(description);
        if (version4) {
            tag(desc, "mluc");
            be32(desc, 0);
            be32(desc, 1);
            be32(desc, 12);
            tag(desc, "enUS");
            be32(desc, static_cast<uint32_t>(length * 2));
            be32(desc, 28);
            for (size_t i = 0; i < length; ++i)
                be16(desc, static_cast<uint8_t>(description[i]));
        }
        else {
            tag(desc, "desc");
            be32(desc, 0);
            be32(desc, static_cast<uint32_t>(length + 1));
            for (size_t i = 0; i <= length; ++i)
                desc.push_back(static_cast<std::byte>(description[i]));
        }
        while (desc.size() % 4 != 0) desc.push_back(std::byte{ 0 });
        elements.push_back({ "desc", std::move(desc) });

        std::vector<std::byte> profile(128, std::byte{ 0 });
        std::memcpy(profile.data() + 16, "RGB ", 4);
        std::memcpy(profile.data() + 20, "XYZ ", 4);
        std::memcpy(profile.data() + 36, "acsp", 4);
        be32(profile, static_cast<uint32_t>(elements.size()));
        size_t offset = 128 + 4 + elements.size() * 12;
        for (const Element& element : elements) {
            tag(profile, element.signature);
            be32(profile, static_cast<uint32_t>(offset));
            be32(profile, static_cast<uint32_t>(element.data.size()));
            offset += element.data.size();
        }
        for (const Element& element : elements)
            profile.insert(profile.end(), element.data.begin(), element.data.end());
        const uint32_t size = static_cast<uint32_t>(profile.size());
        for (int i = 0; i < 4; ++i)
            profile[i] = static_cast<std::byte>((size >> (24 - 8 * i)) & 0xFFu);
        return profile;
    }

    Color::Mat3 toXyzD50(const Color::ColorPrimaries& primaries) {
        return Color::multiply(
            Color::chromaticAdaptationMatrix(primaries.white, Color::Whites::D50,
                Color::AdaptationMethod::Bradford),
            Color::rgbToXyzMatrix(primaries));
    }

    void pngChunk(std::vector<std::byte>& png, const char* type,
        const std::vector<std::byte>& data) {
        be32(png, static_cast<uint32_t>(data.size()));
        tag(png, type);
        png.insert(png.end(), data.begin(), data.end());
        be32(png, 0);   // the reader does not check the CRC
    }

    std::vector<std::byte> pngStart() {
        std::vector<std::byte> png;
        constexpr unsigned char signature[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
        for (const unsigned char c : signature) png.push_back(static_cast<std::byte>(c));
        pngChunk(png, "IHDR", std::vector<std::byte>(13, std::byte{ 0 }));
        return png;
    }

    std::vector<std::byte> cicp(uint8_t primaries, uint8_t transfer) {
        return { std::byte{ primaries }, std::byte{ transfer }, std::byte{ 0 }, std::byte{ 1 } };
    }

    void idat(std::vector<std::byte>& png) {
        pngChunk(png, "IDAT", std::vector<std::byte>(4, std::byte{ 0 }));
    }

    // zlib with one stored (uncompressed) deflate block.
    std::vector<std::byte> zlibStored(const std::vector<std::byte>& data) {
        std::vector<std::byte> out{ std::byte{ 0x78 }, std::byte{ 0x01 }, std::byte{ 0x01 } };
        const uint32_t length = static_cast<uint32_t>(data.size());
        out.push_back(static_cast<std::byte>(length & 0xFFu));
        out.push_back(static_cast<std::byte>((length >> 8u) & 0xFFu));
        out.push_back(static_cast<std::byte>(~length & 0xFFu));
        out.push_back(static_cast<std::byte>((~length >> 8u) & 0xFFu));
        out.insert(out.end(), data.begin(), data.end());
        uint32_t a = 1, b = 0;
        for (const std::byte byte : data) {
            a = (a + static_cast<uint32_t>(byte)) % 65521u;
            b = (b + a) % 65521u;
        }
        be32(out, (b << 16u) | a);
        return out;
    }

    std::vector<std::byte> iccChunk(const std::vector<std::byte>& profile) {
        std::vector<std::byte> data;
        for (const char c : std::string("profile")) data.push_back(static_cast<std::byte>(c));
        data.push_back(std::byte{ 0 });
        data.push_back(std::byte{ 0 });   // compression method: deflate
        const std::vector<std::byte> compressed = zlibStored(profile);
        data.insert(data.end(), compressed.begin(), compressed.end());
        return data;
    }

    const Color::ColorPrimaries AdobeRgb{ { 0.64, 0.33 }, { 0.21, 0.71 }, { 0.15, 0.06 },
        Color::Whites::D65 };

    bool testIccProfiles() {
        // A Display P3 profile is recognised by its colorants and given the name.
        TextureSourceColorInfo info = readIccColorInfo(
            makeIcc(toXyzD50(Color::Primaries::P3D65), TestCurve::Srgb, "Display P3"));
        CHECK(info.origin == TextureSourceColorInfo::Origin::IccProfile && info.usable);
        CHECK(info.gamut.source == TextureColorGamut::DisplayP3);
        CHECK(info.gamut.sourceGamma == 0.0f && info.note.empty());
        CHECK(info.description == "Display P3 (ICC profile \"Display P3\")");
        // Likewise sRGB, Rec.2020 and ACEScg, with an ICC v4 description.
        info = readIccColorInfo(
            makeIcc(toXyzD50(Color::Primaries::Rec709), TestCurve::Srgb, "sRGB IEC61966-2.1"));
        CHECK(info.usable && info.gamut.source == TextureColorGamut::Rec709);
        info = readIccColorInfo(
            makeIcc(toXyzD50(Color::Primaries::Rec2020), TestCurve::Srgb, "Rec2020", true));
        CHECK(info.usable && info.gamut.source == TextureColorGamut::Rec2020);
        CHECK(info.description == "Rec.2020 (ICC profile \"Rec2020\")");
        info = readIccColorInfo(
            makeIcc(toXyzD50(Color::Primaries::Ap1), TestCurve::Linear, "ACEScg"));
        CHECK(info.usable && info.gamut.source == TextureColorGamut::AcesCg);
        CHECK(info.gamut.sourceGamma == 1.0f);

        // Adobe RGB is no named gamut: its matrix and its 2.2 gamma are carried.
        const Color::Mat3 adobe = toXyzD50(AdobeRgb);
        info = readIccColorInfo(makeIcc(adobe, TestCurve::Gamma22, "Adobe RGB (1998)"));
        CHECK(info.usable && info.gamut.source == TextureColorGamut::Custom);
        CHECK(near(info.gamut.sourceGamma, 2.19921875, 1.0e-6));
        for (size_t row = 0; row < 3; ++row) {
            for (size_t column = 0; column < 3; ++column)
                CHECK(near(info.gamut.sourceToXyzD50[row * 3 + column],
                    adobe.rows[row][column], 2.0e-5));
        }
        // The matrix then converts Adobe RGB green to the right ACEScg colour.
        info.gamut.storage = TextureColorGamut::AcesCg;
        const std::array<double, 9> m = textureGamutMatrix(info.gamut);
        const Color::Mat3 reference = Color::rgbToRgbMatrix(AdobeRgb, Color::Primaries::Ap1,
            Color::AdaptationMethod::Bradford);
        for (size_t row = 0; row < 3; ++row)
            CHECK(near(m[row * 3 + 1], reference.rows[row][1], 1.0e-4));

        // A sampled tone curve is read as the sRGB curve, and says so.
        info = readIccColorInfo(
            makeIcc(toXyzD50(Color::Primaries::P3D65), TestCurve::Table, "Table"));
        CHECK(info.usable && info.gamut.sourceGamma == 0.0f && !info.note.empty());

        // Not a matrix RGB profile: reported, not usable. Garbage: nothing.
        std::vector<std::byte> cmyk =
            makeIcc(toXyzD50(Color::Primaries::P3D65), TestCurve::Srgb, "CMYK");
        std::memcpy(cmyk.data() + 16, "CMYK", 4);
        info = readIccColorInfo(cmyk);
        CHECK(info.origin == TextureSourceColorInfo::Origin::IccProfile && !info.usable);
        CHECK(!info.note.empty());
        CHECK(readIccColorInfo(std::vector<std::byte>(200, std::byte{ 7 })).origin ==
            TextureSourceColorInfo::Origin::None);
        CHECK(readIccColorInfo({}).origin == TextureSourceColorInfo::Origin::None);
        // A tag table that points outside the profile is not followed.
        std::vector<std::byte> truncated =
            makeIcc(toXyzD50(Color::Primaries::P3D65), TestCurve::Srgb, "Cut");
        truncated.resize(160);
        CHECK(!readIccColorInfo(truncated).usable);
        return true;
    }

    bool testPngAndJpeg() {
        const std::vector<std::byte> p3Profile =
            makeIcc(toXyzD50(Color::Primaries::P3D65), TestCurve::Srgb, "Display P3");

        // No colour chunks: nothing declared.
        std::vector<std::byte> png = pngStart();
        idat(png);
        CHECK(probeTextureSourceColor(png).origin == TextureSourceColorInfo::Origin::None);

        // cICP: primaries 12 (P3-D65), transfer 13 (sRGB).
        png = pngStart();
        pngChunk(png, "cICP", cicp(12, 13));
        idat(png);
        TextureSourceColorInfo info = probeTextureSourceColor(png);
        CHECK(info.origin == TextureSourceColorInfo::Origin::PngCicp && info.usable);
        CHECK(info.gamut.source == TextureColorGamut::DisplayP3 && info.note.empty());
        // Rec.2020, and a linear transfer.
        png = pngStart();
        pngChunk(png, "cICP", cicp(9, 8));
        idat(png);
        info = probeTextureSourceColor(png);
        CHECK(info.usable && info.gamut.source == TextureColorGamut::Rec2020);
        CHECK(info.gamut.sourceGamma == 1.0f);
        // PQ is HDR: declared but not usable for a colour texture.
        png = pngStart();
        pngChunk(png, "cICP", cicp(9, 16));
        idat(png);
        info = probeTextureSourceColor(png);
        CHECK(info.origin == TextureSourceColorInfo::Origin::PngCicp && !info.usable);
        // Unknown primaries likewise.
        png = pngStart();
        pngChunk(png, "cICP", cicp(11, 13));
        idat(png);
        CHECK(!probeTextureSourceColor(png).usable);

        // iCCP: the profile is inflated and read.
        png = pngStart();
        pngChunk(png, "iCCP", iccChunk(p3Profile));
        idat(png);
        info = probeTextureSourceColor(png);
        CHECK(info.origin == TextureSourceColorInfo::Origin::IccProfile && info.usable);
        CHECK(info.gamut.source == TextureColorGamut::DisplayP3);
        // cICP outranks iCCP; iCCP outranks sRGB.
        png = pngStart();
        pngChunk(png, "iCCP", iccChunk(p3Profile));
        pngChunk(png, "cICP", cicp(9, 13));
        idat(png);
        CHECK(probeTextureSourceColor(png).gamut.source == TextureColorGamut::Rec2020);
        png = pngStart();
        pngChunk(png, "sRGB", { std::byte{ 0 } });
        pngChunk(png, "iCCP", iccChunk(p3Profile));
        idat(png);
        CHECK(probeTextureSourceColor(png).gamut.source == TextureColorGamut::DisplayP3);
        // The sRGB chunk alone.
        png = pngStart();
        pngChunk(png, "sRGB", { std::byte{ 0 } });
        idat(png);
        info = probeTextureSourceColor(png);
        CHECK(info.origin == TextureSourceColorInfo::Origin::PngSrgb && info.usable);
        CHECK(info.gamut.isDefault());
        // Chunks after the image data are not colour information for it.
        png = pngStart();
        idat(png);
        pngChunk(png, "cICP", cicp(12, 13));
        CHECK(probeTextureSourceColor(png).origin == TextureSourceColorInfo::Origin::None);
        // A chunk length running past the file ends the scan.
        png = pngStart();
        be32(png, 5000);
        tag(png, "cICP");
        CHECK(probeTextureSourceColor(png).origin == TextureSourceColorInfo::Origin::None);

        // JPEG: an ICC profile split over two APP2 segments, given out of order.
        const auto app2 = [&](std::vector<std::byte>& jpeg, uint8_t sequence, uint8_t count,
                size_t begin, size_t end) {
            jpeg.push_back(std::byte{ 0xFF });
            jpeg.push_back(std::byte{ 0xE2 });
            be16(jpeg, static_cast<uint32_t>(2 + 14 + (end - begin)));
            for (const char c : std::string("ICC_PROFILE"))
                jpeg.push_back(static_cast<std::byte>(c));
            jpeg.push_back(std::byte{ 0 });
            jpeg.push_back(static_cast<std::byte>(sequence));
            jpeg.push_back(static_cast<std::byte>(count));
            jpeg.insert(jpeg.end(), p3Profile.begin() + static_cast<std::ptrdiff_t>(begin),
                p3Profile.begin() + static_cast<std::ptrdiff_t>(end));
        };
        std::vector<std::byte> jpeg{ std::byte{ 0xFF }, std::byte{ 0xD8 } };
        // An APP0 segment first, to exercise the walk.
        jpeg.push_back(std::byte{ 0xFF });
        jpeg.push_back(std::byte{ 0xE0 });
        be16(jpeg, 6);
        jpeg.insert(jpeg.end(), 4, std::byte{ 0 });
        const size_t half = p3Profile.size() / 2;
        app2(jpeg, 2, 2, half, p3Profile.size());
        app2(jpeg, 1, 2, 0, half);
        jpeg.push_back(std::byte{ 0xFF });
        jpeg.push_back(std::byte{ 0xDA });
        info = probeTextureSourceColor(jpeg);
        CHECK(info.origin == TextureSourceColorInfo::Origin::IccProfile && info.usable);
        CHECK(info.gamut.source == TextureColorGamut::DisplayP3);
        // A missing piece: nothing is used.
        std::vector<std::byte> partial{ std::byte{ 0xFF }, std::byte{ 0xD8 } };
        app2(partial, 2, 2, half, p3Profile.size());
        partial.push_back(std::byte{ 0xFF });
        partial.push_back(std::byte{ 0xDA });
        CHECK(probeTextureSourceColor(partial).origin == TextureSourceColorInfo::Origin::None);
        // Neither PNG nor JPEG.
        CHECK(probeTextureSourceColor(std::vector<std::byte>(64, std::byte{ 1 })).origin ==
            TextureSourceColorInfo::Origin::None);
        return true;
    }

    // ------------------------------------------------------------ glTF setting

    bool testGltfSetting() {
        using namespace gltf_import;
        const AssetGuid image = *AssetGuid::parse("11111111-2222-4333-8444-555555555555");
        const AssetGuid other = *AssetGuid::parse("aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee");
        std::vector<CookDiagnostic> diagnostics;

        // Only entries that change something survive; none leaves no setting at all.
        CHECK(!normalizeTextureColorSpaces(Json::object(), diagnostics));
        CHECK(!normalizeTextureColorSpaces({ { image.toString(), "srgb" } }, diagnostics));
        CHECK(diagnostics.empty());
        const auto normalized = normalizeTextureColorSpaces({
            { image.toString(), "from-file" }, { other.toString(), "srgb" },
            { "not-a-guid", "display-p3" } }, diagnostics);
        CHECK(normalized && normalized->size() == 1);
        CHECK(normalized->at(image.toString()) == "from-file");
        CHECK(hasCode(diagnostics, "GLTF_TEXTURE_COLOR_SPACE_TARGET"));
        diagnostics.clear();
        CHECK(!normalizeTextureColorSpaces({ { image.toString(), "adobe" } }, diagnostics));
        CHECK(hasCode(diagnostics, "GLTF_TEXTURE_COLOR_SPACE_UNKNOWN"));
        diagnostics.clear();
        CHECK(!normalizeTextureColorSpaces(Json::array(), diagnostics));
        CHECK(hasCode(diagnostics, "GLTF_TEXTURE_COLOR_SPACES_TYPE"));
        diagnostics.clear();

        std::vector<std::byte> p3Png = pngStart();
        pngChunk(p3Png, "cICP", cicp(12, 13));
        idat(p3Png);
        std::vector<std::byte> plainPng = pngStart();
        idat(plainPng);
        std::vector<AssetGuid> reported;

        // Default: glTF's rule. The embedded gamut is ignored and reported once.
        Json settings = Json::object();
        TextureGamutSettings gamut = imageColorGamut(settings, image, p3Png,
            SourceTextureSemantic::BaseColor, "images/0", reported, diagnostics);
        CHECK(gamut.isDefault());
        CHECK(diagnostics.size() == 1 &&
            diagnostics[0].code == "GLTF_IMAGE_COLOR_PROFILE_IGNORED" &&
            diagnostics[0].severity == CookDiagnosticSeverity::Info);
        gamut = imageColorGamut(settings, image, p3Png, SourceTextureSemantic::Emissive,
            "images/0", reported, diagnostics);
        CHECK(gamut.isDefault() && diagnostics.size() == 1);
        // An image that declares nothing is not mentioned.
        gamut = imageColorGamut(settings, other, plainPng, SourceTextureSemantic::BaseColor,
            "images/1", reported, diagnostics);
        CHECK(gamut.isDefault() && diagnostics.size() == 1);
        diagnostics.clear();
        reported.clear();

        // "from-file": used. Base colour, emissive and diffuse store ACEScg; other
        // colour inputs store Rec.709.
        settings["texture_color_spaces"] = { { image.toString(), "from-file" } };
        gamut = imageColorGamut(settings, image, p3Png, SourceTextureSemantic::BaseColor,
            "images/0", reported, diagnostics);
        CHECK(gamut.source == TextureColorGamut::DisplayP3 &&
            gamut.storage == TextureColorGamut::AcesCg);
        for (const SourceTextureSemantic semantic : { SourceTextureSemantic::Emissive,
                SourceTextureSemantic::Diffuse }) {
            CHECK(imageColorGamut(settings, image, p3Png, semantic, "images/0", reported,
                diagnostics).storage == TextureColorGamut::AcesCg);
        }
        gamut = imageColorGamut(settings, image, p3Png, SourceTextureSemantic::SheenColor,
            "images/0", reported, diagnostics);
        CHECK(gamut.source == TextureColorGamut::DisplayP3 &&
            gamut.storage == TextureColorGamut::Rec709);
        CHECK(diagnostics.empty());
        // The block it becomes in the texture view's settings is valid.
        const Json view{ { "semantic", "color" }, { "view_color_space", "srgb" },
            { "color_gamut", textureGamutSettingsJson(gamut) } };
        CHECK(canonicalizeTextureSettings(view).valid());

        // "from-file" on an image that declares nothing warns and stays sRGB.
        settings["texture_color_spaces"] = { { other.toString(), "from-file" } };
        gamut = imageColorGamut(settings, other, plainPng, SourceTextureSemantic::BaseColor,
            "images/1", reported, diagnostics);
        CHECK(gamut.isDefault());
        CHECK(hasCode(diagnostics, "GLTF_IMAGE_COLOR_PROFILE_UNUSABLE"));
        diagnostics.clear();

        // A named choice needs nothing from the file, and applies only to its image.
        settings["texture_color_spaces"] = { { image.toString(), "rec2020" } };
        gamut = imageColorGamut(settings, image, plainPng, SourceTextureSemantic::BaseColor,
            "images/0", reported, diagnostics);
        CHECK(gamut.source == TextureColorGamut::Rec2020 &&
            gamut.storage == TextureColorGamut::AcesCg);
        CHECK(imageColorGamut(settings, other, plainPng, SourceTextureSemantic::BaseColor,
            "images/1", reported, diagnostics).isDefault());
        // "from-file" on a file that says sRGB is the default: no new cook key.
        std::vector<std::byte> srgbPng = pngStart();
        pngChunk(srgbPng, "sRGB", { std::byte{ 0 } });
        idat(srgbPng);
        settings["texture_color_spaces"] = { { image.toString(), "from-file" } };
        CHECK(imageColorGamut(settings, image, srgbPng, SourceTextureSemantic::BaseColor,
            "images/0", reported, diagnostics).isDefault());
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    constexpr Test tests[] = {
        { "settings and cook keys", testSettings },
        { "conversion matrices", testMatrices },
        { "texel conversion", testConversion },
        { "manifest", testManifest },
        { "ICC profiles", testIccProfiles },
        { "PNG and JPEG", testPngAndJpeg },
        { "glTF per-image setting", testGltfSetting },
    };
    bool passed = true;
    for (const Test& test : tests) {
        const bool ok = test.run();
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << test.name << '\n';
        passed = passed && ok;
    }
    return passed ? 0 : 1;
}
