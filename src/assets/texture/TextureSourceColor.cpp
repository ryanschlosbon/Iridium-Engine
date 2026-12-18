#include "assets/texture/TextureSourceColor.h"

#include "assets/texture/TextureColorGamut.h"
#include "renderer/color/ColorScience.h"

#include <stb_image.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace Iridium {

    namespace {

        using Bytes = std::span<const std::byte>;

        [[nodiscard]] uint32_t be32(Bytes bytes, size_t offset) noexcept {
            return (static_cast<uint32_t>(bytes[offset]) << 24u) |
                (static_cast<uint32_t>(bytes[offset + 1]) << 16u) |
                (static_cast<uint32_t>(bytes[offset + 2]) << 8u) |
                static_cast<uint32_t>(bytes[offset + 3]);
        }

        [[nodiscard]] uint32_t be16(Bytes bytes, size_t offset) noexcept {
            return (static_cast<uint32_t>(bytes[offset]) << 8u) |
                static_cast<uint32_t>(bytes[offset + 1]);
        }

        [[nodiscard]] double s15Fixed16(Bytes bytes, size_t offset) noexcept {
            return static_cast<double>(static_cast<int32_t>(be32(bytes, offset))) / 65536.0;
        }

        [[nodiscard]] bool tagIs(Bytes bytes, size_t offset, const char* tag) noexcept {
            return offset + 4 <= bytes.size() &&
                std::memcmp(bytes.data() + offset, tag, 4) == 0;
        }

        // The named gamuts as an ICC matrix profile would carry them: linear RGB to
        // XYZ, adapted from the gamut's white to D50 with Bradford.
        struct NamedGamut {
            TextureColorGamut gamut;
            const char* name;
            Color::Mat3 toXyzD50;
        };

        [[nodiscard]] Color::Mat3 toXyzD50(const Color::ColorPrimaries& primaries) noexcept {
            return Color::multiply(
                Color::chromaticAdaptationMatrix(primaries.white, Color::Whites::D50,
                    Color::AdaptationMethod::Bradford),
                Color::rgbToXyzMatrix(primaries));
        }

        [[nodiscard]] const std::array<NamedGamut, 4>& namedGamuts() {
            static const std::array<NamedGamut, 4> gamuts{ {
                { TextureColorGamut::Rec709, "sRGB / Rec.709",
                    toXyzD50(Color::Primaries::Rec709) },
                { TextureColorGamut::DisplayP3, "Display P3",
                    toXyzD50(Color::Primaries::P3D65) },
                { TextureColorGamut::Rec2020, "Rec.2020",
                    toXyzD50(Color::Primaries::Rec2020) },
                { TextureColorGamut::AcesCg, "ACEScg", toXyzD50(Color::Primaries::Ap1) },
            } };
            return gamuts;
        }

        struct IccTag {
            size_t offset = 0;
            size_t size = 0;
        };

        [[nodiscard]] IccTag findTag(Bytes profile, const char* signature) noexcept {
            const uint32_t count = be32(profile, 128);
            for (uint32_t index = 0; index < count; ++index) {
                const size_t entry = 132 + static_cast<size_t>(index) * 12;
                if (entry + 12 > profile.size()) break;
                if (!tagIs(profile, entry, signature)) continue;
                const size_t offset = be32(profile, entry + 4);
                const size_t size = be32(profile, entry + 8);
                if (offset > profile.size() || size > profile.size() - offset) return {};
                return { offset, size };
            }
            return {};
        }

        [[nodiscard]] bool readXyz(Bytes profile, const char* signature,
            std::array<double, 3>& xyz) noexcept {
            const IccTag tag = findTag(profile, signature);
            if (tag.size < 20 || !tagIs(profile, tag.offset, "XYZ ")) return false;
            for (size_t i = 0; i < 3; ++i)
                xyz[i] = s15Fixed16(profile, tag.offset + 8 + i * 4);
            return true;
        }

        [[nodiscard]] std::string readDescription(Bytes profile) {
            const IccTag tag = findTag(profile, "desc");
            std::string text;
            if (tag.size >= 12 && tagIs(profile, tag.offset, "desc")) {   // ICC v2
                const size_t length = be32(profile, tag.offset + 8);
                for (size_t i = 0; i < length && tag.offset + 12 + i < tag.offset + tag.size;
                    ++i) {
                    const char c = static_cast<char>(profile[tag.offset + 12 + i]);
                    if (c == '\0') break;
                    text.push_back(c);
                }
            }
            else if (tag.size >= 28 && tagIs(profile, tag.offset, "mluc")) {   // ICC v4
                // The first record: UTF-16BE, reduced to ASCII here.
                const size_t length = be32(profile, tag.offset + 20);
                const size_t offset = be32(profile, tag.offset + 24);
                for (size_t i = 0; i + 1 < length && offset + i + 1 < tag.size; i += 2) {
                    const uint32_t unit = be16(profile, tag.offset + offset + i);
                    if (unit == 0) break;
                    text.push_back(unit < 128 ? static_cast<char>(unit) : '?');
                }
            }
            for (char& c : text) {
                if (static_cast<unsigned char>(c) < 32 || c == '"') c = ' ';
            }
            if (text.size() > 80) text.resize(80);
            return text;
        }

        enum class Curve : uint8_t { Srgb, Linear, Gamma, Other };

        // The red tone curve (matrix profiles use one curve shape for all three).
        [[nodiscard]] Curve readCurve(Bytes profile, float& gamma) noexcept {
            const IccTag tag = findTag(profile, "rTRC");
            if (tag.size < 12) return Curve::Other;
            if (tagIs(profile, tag.offset, "curv")) {
                const uint32_t count = be32(profile, tag.offset + 8);
                if (count == 0) return Curve::Linear;
                if (count == 1 && tag.size >= 14) {
                    gamma = static_cast<float>(be16(profile, tag.offset + 12)) / 256.0f;
                    return std::abs(gamma - 1.0f) < 1.0e-3f ? Curve::Linear : Curve::Gamma;
                }
                return Curve::Other;   // a sampled table
            }
            if (tagIs(profile, tag.offset, "para") && tag.size >= 16) {
                const uint32_t type = be16(profile, tag.offset + 8);
                const double g = s15Fixed16(profile, tag.offset + 12);
                if (type == 0) {
                    gamma = static_cast<float>(g);
                    return std::abs(g - 1.0) < 1.0e-3 ? Curve::Linear : Curve::Gamma;
                }
                // Types 3 and 4 with the sRGB constants (g 2.4, a 1/1.055).
                if ((type == 3 || type == 4) && tag.size >= 32 && std::abs(g - 2.4) < 0.01 &&
                    std::abs(s15Fixed16(profile, tag.offset + 16) - 1.0 / 1.055) < 0.01)
                    return Curve::Srgb;
            }
            return Curve::Other;
        }

        [[nodiscard]] TextureSourceColorInfo fromPrimaries(TextureColorGamut gamut,
            TextureSourceColorInfo::Origin origin, std::string description) {
            TextureSourceColorInfo info;
            info.origin = origin;
            info.usable = true;
            info.gamut.source = gamut;
            info.description = std::move(description);
            return info;
        }

        [[nodiscard]] TextureSourceColorInfo probePng(Bytes file) {
            TextureSourceColorInfo icc;
            bool srgbChunk = false;
            size_t offset = 8;
            while (offset + 12 <= file.size()) {
                const size_t length = be32(file, offset);
                const size_t data = offset + 8;
                if (length > file.size() - data) break;
                const Bytes chunk = file.subspan(data, length);
                if (tagIs(file, offset + 4, "IDAT") || tagIs(file, offset + 4, "IEND")) break;
                if (tagIs(file, offset + 4, "cICP") && length >= 4) {
                    const uint32_t primaries = static_cast<uint32_t>(chunk[0]);
                    const uint32_t transfer = static_cast<uint32_t>(chunk[1]);
                    TextureSourceColorInfo info;
                    info.origin = TextureSourceColorInfo::Origin::PngCicp;
                    const char* name = nullptr;
                    if (primaries == 1) { info.gamut.source = TextureColorGamut::Rec709; name = "Rec.709"; }
                    else if (primaries == 9) { info.gamut.source = TextureColorGamut::Rec2020; name = "Rec.2020"; }
                    else if (primaries == 12) { info.gamut.source = TextureColorGamut::DisplayP3; name = "Display P3"; }
                    info.description = std::string(name ? name : "unsupported primaries") +
                        " (PNG cICP, primaries " + std::to_string(primaries) + ", transfer " +
                        std::to_string(transfer) + ")";
                    if (name == nullptr) {
                        info.note = "The cICP primaries are not Rec.709, Rec.2020 or Display P3.";
                    }
                    else if (transfer == 16 || transfer == 18) {
                        info.note = "The image is HDR (PQ or HLG), which colour textures do not hold.";
                    }
                    else {
                        info.usable = true;
                        if (transfer == 8) info.gamut.sourceGamma = 1.0f;
                        else if (transfer != 13)
                            info.note = "The transfer function is read as the sRGB curve.";
                    }
                    return info;   // cICP outranks every other chunk
                }
                if (tagIs(file, offset + 4, "iCCP")) {
                    // Profile name, a null, the compression method, then zlib data.
                    size_t name = 0;
                    while (name < chunk.size() && chunk[name] != std::byte{ 0 }) ++name;
                    if (name + 2 < chunk.size()) {
                        int size = 0;
                        char* inflated = stbi_zlib_decode_malloc(
                            reinterpret_cast<const char*>(chunk.data() + name + 2),
                            static_cast<int>(chunk.size() - name - 2), &size);
                        if (inflated != nullptr) {
                            icc = readIccColorInfo(Bytes(
                                reinterpret_cast<const std::byte*>(inflated),
                                static_cast<size_t>(size)));
                            std::free(inflated);
                        }
                    }
                }
                if (tagIs(file, offset + 4, "sRGB")) srgbChunk = true;
                offset = data + length + 4;
            }
            if (icc.origin != TextureSourceColorInfo::Origin::None) return icc;
            if (srgbChunk)
                return fromPrimaries(TextureColorGamut::Rec709,
                    TextureSourceColorInfo::Origin::PngSrgb, "sRGB (PNG sRGB chunk)");
            return {};
        }

        [[nodiscard]] TextureSourceColorInfo probeJpeg(Bytes file) {
            static constexpr char Marker[] = "ICC_PROFILE";
            std::vector<std::vector<std::byte>> parts;
            size_t offset = 2;
            while (offset + 4 <= file.size()) {
                if (file[offset] != std::byte{ 0xFF }) break;
                const uint32_t marker = static_cast<uint32_t>(file[offset + 1]);
                if (marker == 0xDA || marker == 0xD9) break;   // start of scan, end
                const size_t length = be16(file, offset + 2);
                if (length < 2 || length > file.size() - offset - 2) break;
                const Bytes segment = file.subspan(offset + 4, length - 2);
                if (marker == 0xE2 && segment.size() > 14 &&
                    std::memcmp(segment.data(), Marker, 12) == 0) {
                    const size_t sequence = static_cast<size_t>(segment[12]);
                    const size_t count = static_cast<size_t>(segment[13]);
                    if (sequence >= 1 && sequence <= count) {
                        if (parts.size() < count) parts.resize(count);
                        parts[sequence - 1].assign(segment.begin() + 14, segment.end());
                    }
                }
                offset += 2 + length;
            }
            if (parts.empty()) return {};
            std::vector<std::byte> profile;
            for (const std::vector<std::byte>& part : parts) {
                if (part.empty()) return {};   // a missing piece
                profile.insert(profile.end(), part.begin(), part.end());
            }
            return readIccColorInfo(profile);
        }

    } // namespace

    TextureSourceColorInfo readIccColorInfo(Bytes profile) {
        TextureSourceColorInfo info;
        if (profile.size() < 132 || !tagIs(profile, 36, "acsp")) return info;
        info.origin = TextureSourceColorInfo::Origin::IccProfile;
        const std::string name = readDescription(profile);
        const std::string quoted = name.empty() ? std::string("ICC profile")
            : "ICC profile \"" + name + "\"";
        std::array<double, 3> red{}, green{}, blue{};
        if (!tagIs(profile, 16, "RGB ") || !tagIs(profile, 20, "XYZ ") ||
            !readXyz(profile, "rXYZ", red) || !readXyz(profile, "gXYZ", green) ||
            !readXyz(profile, "bXYZ", blue)) {
            info.description = quoted;
            info.note = "Only matrix RGB profiles are read; this one is table-based or "
                "not RGB.";
            return info;
        }
        const std::array<double, 9> matrix{ red[0], green[0], blue[0], red[1], green[1],
            blue[1], red[2], green[2], blue[2] };
        // A profile for a gamut the engine names is given that name.
        const NamedGamut* match = nullptr;
        for (const NamedGamut& named : namedGamuts()) {
            double worst = 0.0;
            for (size_t row = 0; row < 3; ++row) {
                for (size_t column = 0; column < 3; ++column)
                    worst = std::max(worst, std::abs(named.toXyzD50.rows[row][column] -
                        matrix[row * 3 + column]));
            }
            if (worst < 3.0e-3) match = &named;
        }
        if (match != nullptr) {
            info.gamut.source = match->gamut;
            info.description = std::string(match->name) + " (" + quoted + ")";
        }
        else {
            info.gamut.source = TextureColorGamut::Custom;
            for (size_t i = 0; i < 9; ++i)
                info.gamut.sourceToXyzD50[i] = static_cast<float>(matrix[i]);
            info.description = "Custom RGB (" + quoted + ")";
        }
        info.usable = true;
        float gamma = 0.0f;
        switch (readCurve(profile, gamma)) {
        case Curve::Srgb: break;
        case Curve::Linear: info.gamut.sourceGamma = 1.0f; break;
        case Curve::Gamma: info.gamut.sourceGamma = gamma; break;
        case Curve::Other:
            info.note = "The profile's tone curve is a table; it is read as the sRGB curve.";
            break;
        }
        return info;
    }

    TextureSourceColorInfo probeTextureSourceColor(Bytes fileBytes) {
        static constexpr unsigned char PngSignature[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A,
            0x1A, 0x0A };
        if (fileBytes.size() >= 8 &&
            std::memcmp(fileBytes.data(), PngSignature, 8) == 0)
            return probePng(fileBytes);
        if (fileBytes.size() >= 4 && fileBytes[0] == std::byte{ 0xFF } &&
            fileBytes[1] == std::byte{ 0xD8 })
            return probeJpeg(fileBytes);
        return {};
    }

} // namespace Iridium
