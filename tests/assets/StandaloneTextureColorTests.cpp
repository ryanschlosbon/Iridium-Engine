// M9d D3e: a standalone colour texture uses the gamut its file declares, through the
// real importer: a PNG with and without a Display P3 cICP chunk is parsed, cooked
// and turned into a thumbnail.
#include "assets/texture/TextureImporter.h"
#include "assets/texture/TextureProduct.h"
#include "assets/thumbnail/AssetThumbnail.h"
#include "renderer/color/ColorScience.h"
#include "renderer/color/SceneColor.h"
#include "utils/Sha256.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <optional>
#include <span>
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

    // ------------------------------------------------------------ a real PNG

    uint32_t crc32(const std::vector<std::byte>& bytes, size_t begin) {
        uint32_t crc = 0xFFFFFFFFu;
        for (size_t i = begin; i < bytes.size(); ++i) {
            crc ^= static_cast<uint32_t>(bytes[i]);
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1u) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
        return ~crc;
    }

    void be32(std::vector<std::byte>& out, uint32_t value) {
        for (int shift = 24; shift >= 0; shift -= 8)
            out.push_back(static_cast<std::byte>((value >> shift) & 0xFFu));
    }

    void chunk(std::vector<std::byte>& png, const char* type,
        const std::vector<std::byte>& data) {
        be32(png, static_cast<uint32_t>(data.size()));
        const size_t begin = png.size();
        for (int i = 0; i < 4; ++i) png.push_back(static_cast<std::byte>(type[i]));
        png.insert(png.end(), data.begin(), data.end());
        be32(png, crc32(png, begin));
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

    constexpr uint32_t Size = 32;
    constexpr std::array<uint8_t, 3> Code{ 200, 100, 50 };

    // A flat 32 x 32 RGB PNG of `Code`, optionally declaring Display P3 (cICP 12, 13).
    std::vector<std::byte> makePng(bool displayP3) {
        std::vector<std::byte> png;
        constexpr unsigned char signature[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
        for (const unsigned char c : signature) png.push_back(static_cast<std::byte>(c));
        std::vector<std::byte> header;
        be32(header, Size);
        be32(header, Size);
        for (const uint8_t v : { 8, 2, 0, 0, 0 }) header.push_back(static_cast<std::byte>(v));
        chunk(png, "IHDR", header);
        if (displayP3)
            chunk(png, "cICP", { std::byte{ 12 }, std::byte{ 13 }, std::byte{ 0 }, std::byte{ 1 } });
        std::vector<std::byte> rows;
        for (uint32_t y = 0; y < Size; ++y) {
            rows.push_back(std::byte{ 0 });   // filter: none
            for (uint32_t x = 0; x < Size; ++x) {
                for (const uint8_t v : Code) rows.push_back(static_cast<std::byte>(v));
            }
        }
        chunk(png, "IDAT", zlibStored(rows));
        chunk(png, "IEND", {});
        return png;
    }

    // ------------------------------------------------------------ helpers

    struct Cooked {
        ParsedSourceAsset parsed;
        std::optional<CookedTextureManifest> manifest;
        std::vector<std::byte> payload;
    };

    std::optional<Cooked> cook(const std::vector<std::byte>& png, Json extraSettings) {
        const TextureImporter importer;
        Json values{ { "semantic", "color" }, { "view_color_space", "srgb" },
            { "quality", "iteration" }, { "mip_policy", "full_chain" },
            { "alpha_mode", "opaque" } };
        values.update(extraSettings);
        const NormalizedImportSettings settings = importer.normalizeSettings(1, values, true);
        if (!settings.valid()) return std::nullopt;
        Cooked result;
        result.parsed = importer.parse({ .relativePath = "standalone.png",
            .resolvedPath = "standalone.png", .bytes = png }, settings);
        if (hasCookErrors(result.parsed.diagnostics)) return std::nullopt;
        const CookTarget target{ .platform = "windows-x64", .profile = "release",
            .qualityPolicy = "reference" };
        const CookProduct product = importer.cook(result.parsed, settings, target, {});
        if (hasCookErrors(product.diagnostics)) return std::nullopt;
        std::vector<CookDiagnostic> diagnostics;
        for (const CookSection& section : product.sections) {
            if (section.id == kCookedTextureManifestSection)
                result.manifest = readTextureManifest(section.bytes, diagnostics);
            else if (section.id == kCookedTexturePayloadSection)
                result.payload = section.bytes;
        }
        if (!result.manifest) return std::nullopt;
        return result;
    }

    bool usesEmbeddedColor(const ParsedSourceAsset& parsed) {
        return std::any_of(parsed.dependencies.begin(), parsed.dependencies.end(),
            [](const AssetDependency& d) {
                return d.type == AssetDependencyType::Tool &&
                    d.location == kTextureEmbeddedColorToolId &&
                    d.contentHash == kTextureEmbeddedColorContentHash;
            });
    }

    bool hasCode(const std::vector<CookDiagnostic>& diagnostics, std::string_view code) {
        return std::any_of(diagnostics.begin(), diagnostics.end(),
            [code](const CookDiagnostic& d) { return d.code == code; });
    }

    // The centre pixel of the texture's thumbnail (an sRGB image).
    std::optional<std::array<int, 3>> thumbnail(const Cooked& cooked) {
        const AssetGuid guid = *AssetGuid::parse("11111111-2222-4333-8444-555555555555");
        const AssetThumbnailPixels pixels =
            makeCookedTextureThumbnail(guid, *cooked.manifest, cooked.payload, Size);
        if (!pixels.valid()) {
            std::cerr << "  thumbnail: " << pixels.diagnostic << '\n';
            return std::nullopt;
        }
        const size_t offset = (static_cast<size_t>(Size / 2) * pixels.width + Size / 2) * 4;
        return std::array<int, 3>{ std::to_integer<int>(pixels.rgba8[offset]),
            std::to_integer<int>(pixels.rgba8[offset + 1]),
            std::to_integer<int>(pixels.rgba8[offset + 2]) };
    }

    bool closeTo(const std::array<int, 3>& actual, const std::array<int, 3>& expected,
        int tolerance) {
        for (size_t c = 0; c < 3; ++c) {
            if (std::abs(actual[c] - expected[c]) > tolerance) {
                std::cerr << "  pixel (" << actual[0] << ", " << actual[1] << ", " << actual[2]
                    << ") expected (" << expected[0] << ", " << expected[1] << ", "
                    << expected[2] << ") within " << tolerance << '\n';
                return false;
            }
        }
        return true;
    }

    // What `Code` read as Display P3 looks like on an sRGB display.
    std::array<int, 3> displayP3AsSrgb() {
        const Color::Mat3 toRec709 = Color::rgbToRgbMatrix(Color::Primaries::P3D65,
            Color::Primaries::Rec709, Color::AdaptationMethod::Bradford);
        const Color::Vec3 authored{ Color::decodeSrgb(Code[0] / 255.0),
            Color::decodeSrgb(Code[1] / 255.0), Color::decodeSrgb(Code[2] / 255.0) };
        const Color::Vec3 linear = Color::multiply(toRec709, authored);
        std::array<int, 3> result{};
        for (size_t c = 0; c < 3; ++c)
            result[c] = static_cast<int>(std::lround(
                255.0 * Color::encodeSrgb(std::clamp(linear[c], 0.0, 1.0))));
        return result;
    }

    // ------------------------------------------------------------ tests

    bool testIdentity() {
        // The pinned identity is the hash of its documented text, and the importer
        // declares it (a declared identity is what re-parses standalone textures once).
        const std::string text = "iridium.texture.embedded-color;version=1";
        CHECK(sha256(std::as_bytes(std::span<const char>(text))) ==
            kTextureEmbeddedColorContentHash);
        const TextureImporter importer;
        const auto& tools = importer.descriptor().pinnedTools;
        CHECK(std::find(tools.begin(), tools.end(), PinnedToolIdentity{
            kTextureEmbeddedColorToolId, kTextureEmbeddedColorContentHash }) != tools.end());
        // The setting is written only when it is turned off.
        const auto bytes = [&importer](Json extra) {
            Json values{ { "semantic", "color" }, { "view_color_space", "srgb" } };
            values.update(extra);
            const NormalizedImportSettings s = importer.normalizeSettings(1, values, true);
            return std::string(reinterpret_cast<const char*>(s.canonicalBytes.data()),
                s.canonicalBytes.size());
        };
        CHECK(bytes(Json::object()).find("use_embedded_color") == std::string::npos);
        CHECK(bytes({ { "use_embedded_color", true } }) == bytes(Json::object()));
        CHECK(bytes({ { "use_embedded_color", false } }).find("\"use_embedded_color\":false") !=
            std::string::npos);
        return true;
    }

    bool testAutomaticGamut() {
        const std::array<int, 3> asAuthored{ Code[0], Code[1], Code[2] };

        // No tag: nothing changes. The usual two tool identities, Rec.709 storage.
        const auto plain = cook(makePng(false), Json::object());
        CHECK(plain);
        CHECK(plain->parsed.dependencies.size() == 2 && !usesEmbeddedColor(plain->parsed));
        CHECK(plain->manifest->colorGamut == TextureColorGamut::Rec709);
        const auto plainPixel = thumbnail(*plain);
        CHECK(plainPixel && closeTo(*plainPixel, asAuthored, 3));

        // A Display P3 tag: used automatically. The extra identity gives this texture
        // (and only such textures) a new cook key; it is stored in ACEScg; the import
        // says so; and its thumbnail shows the colour as an sRGB display would.
        const auto wide = cook(makePng(true), Json::object());
        CHECK(wide);
        CHECK(wide->parsed.dependencies.size() == 3 && usesEmbeddedColor(wide->parsed));
        CHECK(hasCode(wide->parsed.diagnostics, "TEXTURE_EMBEDDED_COLOR_USED"));
        CHECK(wide->manifest->colorGamut == TextureColorGamut::AcesCg);
        CHECK(wide->manifest->storageFormat == plain->manifest->storageFormat);
        const auto widePixel = thumbnail(*wide);
        CHECK(widePixel && closeTo(*widePixel, displayP3AsSrgb(), 3));
        // The same code values mean a different colour in Display P3.
        CHECK(!closeTo(displayP3AsSrgb(), asAuthored, 3));

        // Turned off: the tag is ignored and the texture cooks as if it had none.
        const auto ignored = cook(makePng(true), { { "use_embedded_color", false } });
        CHECK(ignored);
        CHECK(!usesEmbeddedColor(ignored->parsed));
        CHECK(ignored->manifest->colorGamut == TextureColorGamut::Rec709);
        CHECK(ignored->payload == plain->payload);

        // An explicit gamut wins over the file, with no extra identity: the settings
        // are already in the cook key.
        const auto explicitGamut = cook(makePng(false), { { "color_gamut",
            { { "source", "display-p3" }, { "storage", "acescg" } } } });
        CHECK(explicitGamut);
        CHECK(!usesEmbeddedColor(explicitGamut->parsed));
        CHECK(explicitGamut->manifest->colorGamut == TextureColorGamut::AcesCg);
        // Tagged by hand or by the file, the cooked texels are the same.
        CHECK(explicitGamut->payload == wide->payload);

        // A texture that is not colour never looks at the file's colour information.
        const TextureImporter importer;
        const NormalizedImportSettings data = importer.normalizeSettings(1, {
            { "semantic", "data" }, { "view_color_space", "linear" } }, true);
        CHECK(data.valid());
        const std::vector<std::byte> png = makePng(true);
        const ParsedSourceAsset parsed = importer.parse({ .relativePath = "data.png",
            .resolvedPath = "data.png", .bytes = png }, data);
        CHECK(!hasCookErrors(parsed.diagnostics) && !usesEmbeddedColor(parsed));
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    constexpr Test tests[] = {
        { "identity and setting", testIdentity },
        { "automatic gamut", testAutomaticGamut },
    };
    bool passed = true;
    for (const Test& test : tests) {
        const bool ok = test.run();
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << test.name << '\n';
        passed = passed && ok;
    }
    return passed ? 0 : 1;
}
