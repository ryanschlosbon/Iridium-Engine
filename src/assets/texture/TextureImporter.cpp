#include "assets/texture/TextureImporter.h"
#include "assets/texture/TextureColorGamut.h"
#include "assets/texture/TextureSourceColor.h"

#include "assets/texture/TextureRoughnessVariance.h"

#include "assets/AssetSourceValidation.h"
#include "assets/texture/TextureMipGenerator.h"
#include "assets/texture/TextureProduct.h"
#include "assets/cooker/CookJobs.h"
#include "core/tasks/TaskSystem.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <exception>
#include <limits>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <DirectXTex.h>
#include <objbase.h>
#endif

namespace Iridium {

    namespace {
        constexpr uint32_t ParsedTextureMagic = 0x31585449; // ITX1
        constexpr uint32_t ParsedTextureSchema = 1;

        void addError(std::vector<CookDiagnostic>& diagnostics,
            std::string code, std::string field, std::string message) {
            diagnostics.push_back({
                .severity = CookDiagnosticSeverity::Error,
                .code = std::move(code),
                .field = std::move(field),
                .message = std::move(message),
            });
        }

        std::string lowerExtension(const std::filesystem::path& path) {
            std::string extension = path.extension().string();
            std::transform(extension.begin(), extension.end(), extension.begin(),
                [](unsigned char value) {
                    return static_cast<char>(std::tolower(value));
                });
            return extension;
        }

        void appendU32(std::vector<std::byte>& bytes, uint32_t value) {
            for (uint32_t shift = 0; shift < 32; shift += 8) {
                bytes.push_back(static_cast<std::byte>((value >> shift) & 0xffu));
            }
        }

        uint32_t readU32(std::span<const std::byte> bytes, size_t& cursor) {
            if (cursor + 4 > bytes.size()) {
                throw std::runtime_error("parsed texture document is truncated");
            }
            uint32_t value = 0;
            for (uint32_t shift = 0; shift < 32; shift += 8) {
                value |= static_cast<uint32_t>(
                    std::to_integer<uint8_t>(bytes[cursor++])) << shift;
            }
            return value;
        }

        static_assert(std::endian::native == std::endian::little,
            "parsed texture documents store little-endian floats");

        bool allFinite(const float* values, size_t count) noexcept {
            bool finite = true;
            for (size_t index = 0; index < count; ++index) {
                // Exponent all ones is infinity or NaN.
                finite &= (std::bit_cast<uint32_t>(values[index]) &
                    0x7f800000u) != 0x7f800000u;
            }
            return finite;
        }

        // M7.9.2d: the float arrays are copied in bulk; the bytes are the
        // little-endian floats the per-value writer produced.
        // M9d D3e: the parsed document's flags word (zero before D3e).
        constexpr uint32_t ParsedTextureFlagAcesCg = 1u << 0u;

        std::vector<std::byte> serializeParsedImages(
            std::span<const FloatRgbaImage> images, uint32_t flags = 0) {
            uint64_t floatCount = 0;
            for (const FloatRgbaImage& image : images) {
                floatCount += image.rgba.size();
            }
            if (floatCount >
                ((std::numeric_limits<size_t>::max)() - 16) / 4) {
                throw std::overflow_error("parsed texture document is too large");
            }
            std::vector<std::byte> bytes;
            bytes.reserve(static_cast<size_t>(16 + floatCount * 4 +
                images.size() * 8));
            appendU32(bytes, ParsedTextureMagic);
            appendU32(bytes, ParsedTextureSchema);
            appendU32(bytes, static_cast<uint32_t>(images.size()));
            appendU32(bytes, flags);
            for (const FloatRgbaImage& image : images) {
                appendU32(bytes, image.width);
                appendU32(bytes, image.height);
                const auto* first =
                    reinterpret_cast<const std::byte*>(image.rgba.data());
                bytes.insert(bytes.end(), first, first + image.rgba.size() * 4);
            }
            return bytes;
        }

        std::vector<FloatRgbaImage> deserializeParsedImages(
            std::span<const std::byte> bytes, uint32_t* flags = nullptr) {
            size_t cursor = 0;
            if (readU32(bytes, cursor) != ParsedTextureMagic ||
                readU32(bytes, cursor) != ParsedTextureSchema) {
                throw std::runtime_error(
                    "parsed texture document has an unsupported header");
            }
            const uint32_t imageCount = readU32(bytes, cursor);
            const uint32_t documentFlags = readU32(bytes, cursor);
            if (flags) *flags = documentFlags;
            if (imageCount == 0 || imageCount > 32) {
                throw std::runtime_error(
                    "parsed texture document has an invalid mip count");
            }
            std::vector<FloatRgbaImage> result;
            result.reserve(imageCount);
            for (uint32_t index = 0; index < imageCount; ++index) {
                FloatRgbaImage image;
                image.width = readU32(bytes, cursor);
                image.height = readU32(bytes, cursor);
                if (image.width == 0 || image.height == 0 ||
                    image.width > 65536 || image.height > 65536) {
                    throw std::runtime_error(
                        "parsed texture document has invalid dimensions");
                }
                const uint64_t count =
                    static_cast<uint64_t>(image.width) * image.height * 4;
                if (count > (bytes.size() - cursor) / 4) {
                    throw std::runtime_error(
                        "parsed texture pixels are truncated");
                }
                image.rgba.resize(static_cast<size_t>(count));
                std::memcpy(image.rgba.data(), bytes.data() + cursor,
                    static_cast<size_t>(count) * 4);
                cursor += static_cast<size_t>(count) * 4;
                if (!allFinite(image.rgba.data(), image.rgba.size())) {
                    throw std::runtime_error(
                        "parsed texture contains non-finite pixels");
                }
                result.push_back(std::move(image));
            }
            if (cursor != bytes.size()) {
                throw std::runtime_error(
                    "parsed texture document contains trailing bytes");
            }
            return result;
        }

#if defined(_WIN32)
        std::string hresultMessage(HRESULT result) {
            std::ostringstream output;
            output << "DirectXTex failed with HRESULT 0x" << std::hex
                << static_cast<uint32_t>(result);
            return output.str();
        }

        struct ComApartment {
            HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            ~ComApartment() {
                if (result == S_OK || result == S_FALSE) {
                    CoUninitialize();
                }
            }
        };

        // Keeps the process multithreaded apartment alive for the process
        // lifetime (the usage is never released) and creates the WIC factory DirectXTex caches (M7R R5b.2,
        // ADR-0015: replaces the parked MTA owner thread). CoIncrementMTAUsage
        // holds the MTA without a thread, so the cached factory stays valid
        // however task-system threads come and go; each decoding thread still
        // joins the MTA through its thread-local ComApartment.
        class WicFactoryLifetime {
        public:
            WicFactoryLifetime() {
                result_ = CoIncrementMTAUsage(&cookie_);
                if (SUCCEEDED(result_)) {
                    bool wic2 = false;
                    if (!DirectX::GetWICFactory(wic2)) {
                        result_ = E_FAIL;
                    }
                }
            }

            WicFactoryLifetime(const WicFactoryLifetime&) = delete;
            WicFactoryLifetime& operator=(const WicFactoryLifetime&) = delete;

            [[nodiscard]] HRESULT result() const {
                return result_;
            }

        private:
            CO_MTA_USAGE_COOKIE cookie_ = nullptr;
            HRESULT result_ = E_FAIL;
        };

        WicFactoryLifetime& wicFactoryLifetime() {
            static WicFactoryLifetime lifetime;
            return lifetime;
        }

        struct ComScope {
            ComScope()
                : result(apartment().result) {
                if (SUCCEEDED(result) ||
                    result ==
                        RPC_E_CHANGED_MODE) {
                    const HRESULT factory =
                        wicFactoryLifetime().result();
                    if (FAILED(factory)) {
                        result = factory;
                    }
                }
            }

            HRESULT result;

            [[nodiscard]] bool usable() const noexcept {
                return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE;
            }

        private:
            static ComApartment& apartment() {
                // DirectXTex/WIC retains process-level decoder state. Keep the
                // calling worker thread's COM apartment alive across repeated
                // imports instead of tearing it down after every image.
                static thread_local ComApartment value;
                return value;
            }
        };

        HRESULT decodeSource(const std::filesystem::path& relativePath,
            std::span<const std::byte> sourceBytes,
            DirectX::TexMetadata& metadata, DirectX::ScratchImage& image) {
            const std::string extension = lowerExtension(relativePath);
            if (extension == ".dds") {
                return DirectX::LoadFromDDSMemory(sourceBytes.data(),
                    sourceBytes.size(), DirectX::DDS_FLAGS_NONE, &metadata, image);
            }
            if (extension == ".hdr") {
                return DirectX::LoadFromHDRMemory(sourceBytes.data(),
                    sourceBytes.size(), &metadata, image);
            }
            if (extension == ".tga") {
                return DirectX::LoadFromTGAMemory(sourceBytes.data(),
                    sourceBytes.size(), DirectX::TGA_FLAGS_NONE, &metadata, image);
            }
            return DirectX::LoadFromWICMemory(sourceBytes.data(), sourceBytes.size(),
                static_cast<DirectX::WIC_FLAGS>(
                    DirectX::WIC_FLAGS_FORCE_RGB |
                    DirectX::WIC_FLAGS_IGNORE_SRGB),
                &metadata, image);
        }

        // M7.9.2d: converts one decoded image to RGBA32F in row bands on the
        // cook job system, copying each band into the result and checking it
        // is finite in the same pass. DirectXTex converts each scanline on
        // its own (no dithering at TEX_FILTER_DEFAULT), so the bands produce
        // the bytes of a whole-image conversion. Block-compressed and planar
        // sources convert whole.
        FloatRgbaImage convertToFloat(const DirectX::Image& source) {
            if (source.width > 65536 || source.height > 65536) {
                throw std::runtime_error("decoded source is too large");
            }
            FloatRgbaImage image{
                .width = static_cast<uint32_t>(source.width),
                .height = static_cast<uint32_t>(source.height),
                .rgba = std::vector<float>(source.width * source.height * 4),
            };
            const bool whole = DirectX::IsCompressed(source.format) ||
                DirectX::IsPlanar(source.format) ||
                DirectX::IsPacked(source.format);
            const size_t bandRows = whole ? source.height
                : (std::max<size_t>)(1, 262144 / source.width);
            const size_t bands = (source.height + bandRows - 1) / bandRows;
            std::vector<HRESULT> results(bands, S_OK);
            std::vector<uint8_t> layout(bands, 1);
            std::vector<uint8_t> finite(bands, 1);
            runCookBands(source.height, bandRows, [&](size_t first, size_t last) {
                const size_t band = first / bandRows;
                DirectX::Image view = source;
                view.height = last - first;
                view.slicePitch = source.rowPitch * view.height;
                view.pixels = source.pixels + first * source.rowPitch;
                DirectX::ScratchImage converted;
                HRESULT result = DirectX::IsCompressed(source.format)
                    ? DirectX::Decompress(view,
                        DXGI_FORMAT_R32G32B32A32_FLOAT, converted)
                    : DirectX::Convert(view, DXGI_FORMAT_R32G32B32A32_FLOAT,
                        DirectX::TEX_FILTER_DEFAULT, DirectX::TEX_THRESHOLD_DEFAULT,
                        converted);
                results[band] = result;
                if (FAILED(result)) return;
                const DirectX::Image* pixels = converted.GetImage(0, 0, 0);
                if (!pixels || pixels->format != DXGI_FORMAT_R32G32B32A32_FLOAT ||
                    pixels->width != source.width || pixels->height != view.height) {
                    layout[band] = 0;
                    return;
                }
                const size_t rowFloats = source.width * 4;
                bool bandFinite = true;
                for (size_t row = 0; row < view.height; ++row) {
                    const auto* sourceRow = reinterpret_cast<const float*>(
                        pixels->pixels + row * pixels->rowPitch);
                    float* target = image.rgba.data() + (first + row) * rowFloats;
                    std::memcpy(target, sourceRow, rowFloats * sizeof(float));
                    bandFinite &= allFinite(target, rowFloats);
                }
                finite[band] = bandFinite ? 1 : 0;
            }, "asset.texture.decode.convert");
            for (size_t band = 0; band < bands; ++band) {
                if (FAILED(results[band])) {
                    throw std::runtime_error(hresultMessage(results[band]));
                }
                if (!layout[band]) {
                    throw std::runtime_error(
                        "DirectXTex returned an unexpected float format");
                }
            }
            if (std::ranges::find(finite, uint8_t{ 0 }) != finite.end()) {
                throw std::runtime_error(
                    "decoded source contains non-finite pixels");
            }
            return image;
        }

        DXGI_FORMAT compressionFormat(TextureFormat format) {
            switch (format) {
            case TextureFormat::BC4_UNorm: return DXGI_FORMAT_BC4_UNORM;
            case TextureFormat::BC5_UNorm: return DXGI_FORMAT_BC5_UNORM;
            case TextureFormat::BC6H_UFloat: return DXGI_FORMAT_BC6H_UF16;
            default:
                return DXGI_FORMAT_UNKNOWN;
            }
        }

        DXGI_FORMAT uncompressedFormat(
            TextureFormat format) {
            switch (format) {
            case TextureFormat::RGBA8_UNorm:
            case TextureFormat::RGBA8_sRGB:
                // Float intermediates already contain the encoded view values.
                // The runtime sRGB image view supplies the transfer decode.
                return DXGI_FORMAT_R8G8B8A8_UNORM;
            case TextureFormat::RGBA16_SFloat:
                return DXGI_FORMAT_R16G16B16A16_FLOAT;
            case TextureFormat::RGBA32_SFloat:
                return DXGI_FORMAT_R32G32B32A32_FLOAT;
            default:
                return DXGI_FORMAT_UNKNOWN;
            }
        }

        // Encodes `height` rows of `width` RGBA32F pixels.
        HRESULT encodeImage(uint32_t width, uint32_t height, const float* rgba,
            TextureFormat format, TextureCompressionQuality quality,
            DirectX::ScratchImage& encoded) {
            DirectX::Image source{
                .width = width,
                .height = height,
                .format = DXGI_FORMAT_R32G32B32A32_FLOAT,
                .rowPitch = static_cast<size_t>(width) * 4 * sizeof(float),
                .slicePitch = static_cast<size_t>(width) * height *
                    4 * sizeof(float),
                .pixels = reinterpret_cast<uint8_t*>(const_cast<float*>(rgba)),
            };
            if (!isBlockCompressed(format)) {
                return DirectX::Convert(
                    source,
                    uncompressedFormat(format),
                    DirectX::TEX_FILTER_DEFAULT,
                    DirectX::TEX_THRESHOLD_DEFAULT,
                    encoded);
            }
            (void)quality;
            // BC7 goes through bc7e (runTextureEncodeJob), never DirectXTex.
            if (format == TextureFormat::BC7_UNorm ||
                format == TextureFormat::BC7_sRGB) {
                return E_INVALIDARG;
            }
            return DirectX::Compress(source, compressionFormat(format),
                DirectX::TEX_COMPRESS_DEFAULT, DirectX::TEX_THRESHOLD_DEFAULT,
                encoded);
        }
#endif

    } // namespace

    const ImporterDescriptor& TextureImporter::descriptor() const noexcept {
        static const ImporterDescriptor value{
            .id = "iridium.texture.directxtex",
            .implementationVersion = kTextureCodecVersion,
            .currentSettingsSchemaVersion = 1,
            .assetTypes = { "iridium.texture" },
            .extensions = {
                ".png", ".jpg", ".jpeg", ".bmp", ".tif", ".tiff",
                ".tga", ".dds",
            },
            .pinnedTools = {
                { kDirectXTexCodecId, kDirectXTexCodecContentHash },
                { kBc7eCodecId, kBc7eCodecContentHash },
                { kTextureEmbeddedColorToolId, kTextureEmbeddedColorContentHash },
            },
        };
        return value;
    }

    ImportProbeResult TextureImporter::probe(
        const std::filesystem::path& relativePath,
        std::span<const std::byte> sourceBytes) const {
        if (sourceBytes.empty()) {
            return ImportProbeResult::Unsupported;
        }
        const std::string extension = lowerExtension(relativePath);
        return std::find(descriptor().extensions.begin(),
            descriptor().extensions.end(), extension) !=
                descriptor().extensions.end()
            ? ImportProbeResult::Supported : ImportProbeResult::Unsupported;
    }

    NormalizedImportSettings TextureImporter::normalizeSettings(
        uint32_t sourceSchemaVersion, const nlohmann::json& settings,
        bool strict) const {
        NormalizedImportSettings result;
        result.schemaVersion = descriptor().currentSettingsSchemaVersion;
        if (sourceSchemaVersion != result.schemaVersion) {
            addError(result.diagnostics, "TEXTURE_SETTINGS_SCHEMA",
                "settings.schemaVersion",
                "Texture importer cannot migrate this settings schema version.");
            return result;
        }
        if (strict && settings.is_object()) {
            static const std::set<std::string> known{
                "alpha_coverage_threshold", "alpha_mode", "flip_green",
                "color_gamut", "mip_policy", "quality", "reconstruct_normal_z",
                "roughness_from_normal", "semantic", "use_embedded_color",
                "view_color_space",
            };
            for (const auto& [key, ignored] : settings.items()) {
                (void)ignored;
                if (!known.contains(key)) {
                    addError(result.diagnostics, "TEXTURE_SETTINGS_UNKNOWN",
                        "/" + key,
                        "Strict texture cooking rejects unknown settings.");
                }
            }
        }
        TextureSettingsResult canonical = canonicalizeTextureSettings(settings);
        result.diagnostics.insert(result.diagnostics.end(),
            canonical.diagnostics.begin(), canonical.diagnostics.end());
        if (!canonical.valid() || hasCookErrors(result.diagnostics)) {
            return result;
        }
        result.canonicalBytes = std::move(canonical.canonicalBytes);
        result.values = nlohmann::json::parse(
            reinterpret_cast<const char*>(result.canonicalBytes.data()),
            reinterpret_cast<const char*>(result.canonicalBytes.data() +
                result.canonicalBytes.size()));
        result.values.erase("schema");
        return result;
    }

    DecodedTextureSource decodeTextureSource(
        const ImportSource& input,
        const NormalizedImportSettings& settings) {
        DecodedTextureSource result;
        if (input.stopToken.stop_requested()) {
            addError(
                result.diagnostics,
                "TEXTURE_IMPORT_CANCELLED", "/",
                "Asset import cancelled.");
            return result;
        }
        if (!settings.valid()) {
            addError(result.diagnostics, "TEXTURE_SETTINGS_NOT_NORMALIZED", "/",
                "Texture source cannot parse with invalid settings.");
            return result;
        }
        if (isGitLfsPointer(input.bytes)) {
            addError(result.diagnostics,
                "TEXTURE_SOURCE_GIT_LFS_POINTER",
                input.relativePath.generic_string(),
                "The texture is an unresolved Git LFS pointer, not image data. "
                "Resolve the LFS object in the source package and import again.");
            return result;
        }
#if defined(_WIN32)
        ComScope com;
        if (!com.usable()) {
            addError(result.diagnostics, "TEXTURE_COM_INITIALIZATION", "/",
                hresultMessage(com.result));
            return result;
        }
        DirectX::TexMetadata metadata{};
        DirectX::ScratchImage decoded;
        const HRESULT decodeResult = decodeSource(
            input.relativePath, input.bytes, metadata, decoded);
        if (input.stopToken.stop_requested()) {
            addError(
                result.diagnostics,
                "TEXTURE_IMPORT_CANCELLED", "/",
                "Asset import cancelled.");
            return result;
        }
        if (FAILED(decodeResult)) {
            addError(result.diagnostics, "TEXTURE_SOURCE_DECODE",
                input.relativePath.generic_string(), hresultMessage(decodeResult));
            return result;
        }
        if (metadata.dimension != DirectX::TEX_DIMENSION_TEXTURE2D ||
            metadata.arraySize != 1 || metadata.depth != 1 ||
            metadata.width == 0 || metadata.height == 0 ||
            metadata.width > 65536 || metadata.height > 65536) {
            addError(result.diagnostics, "TEXTURE_SOURCE_SHAPE",
                input.relativePath.generic_string(),
                "Only one non-cube 2D texture up to 65536x65536 is supported.");
            return result;
        }

        try {
            result.images.reserve(metadata.mipLevels);
            for (size_t mip = 0; mip < metadata.mipLevels; ++mip) {
                const DirectX::Image* source = decoded.GetImage(mip, 0, 0);
                if (!source) {
                    throw std::runtime_error(
                        "DirectXTex returned a missing source mip");
                }
                result.images.push_back(convertToFloat(*source));
            }
        } catch (const std::exception& exception) {
            result.images.clear();
            addError(result.diagnostics, "TEXTURE_SOURCE_CONVERT",
                input.relativePath.generic_string(), exception.what());
        }
#else
        (void)input;
        addError(result.diagnostics, "TEXTURE_CODEC_PLATFORM", "/",
            "The pinned DirectXTex production importer is available on Windows.");
#endif
        return result;
    }

    ParsedSourceAsset TextureImporter::parse(
        const ImportSource& input,
        const NormalizedImportSettings& settings) const {
        ParsedSourceAsset result;
        DecodedTextureSource decoded = decodeTextureSource(input, settings);
        result.diagnostics = std::move(decoded.diagnostics);
        if (hasCookErrors(result.diagnostics)) return result;
        try {
            // M9d D3e: a standalone colour texture with no gamut setting uses the
            // gamut its file declares. The images are converted to ACEScg here, the
            // document says so, and the extra pinned identity gives exactly these
            // textures a new CookKey.
            uint32_t flags = 0;
            const TextureSettingsResult canonical =
                canonicalizeTextureSettings(settings.values);
            if (canonical.valid() && canonical.settings->useEmbeddedColor &&
                canonical.settings->gamut.isDefault() &&
                canonical.settings->semantic == TextureSemantic::Color &&
                canonical.settings->viewColorSpace == TextureViewColorSpace::sRGB) {
                const TextureSourceColorInfo info = probeTextureSourceColor(input.bytes);
                const bool wide = info.usable && !info.gamut.isDefault();
                if (wide) {
                    TextureGamutSettings gamut = info.gamut;
                    gamut.storage = TextureColorGamut::AcesCg;
                    for (FloatRgbaImage& image : decoded.images)
                        convertTextureGamut(image, gamut, true);
                    flags |= ParsedTextureFlagAcesCg;
                    result.dependencies.push_back({
                        .type = AssetDependencyType::Tool,
                        .location = kTextureEmbeddedColorToolId,
                        .contentHash = kTextureEmbeddedColorContentHash,
                    });
                    result.diagnostics.push_back({
                        .severity = CookDiagnosticSeverity::Info,
                        .code = "TEXTURE_EMBEDDED_COLOR_USED",
                        .field = input.relativePath.generic_string(),
                        .message = "The texture declares " + info.description +
                            " and is stored in ACEScg." +
                            (info.note.empty() ? std::string() : " " + info.note),
                    });
                }
                else if (info.origin != TextureSourceColorInfo::Origin::None &&
                    !info.usable) {
                    result.diagnostics.push_back({
                        .severity = CookDiagnosticSeverity::Warning,
                        .code = "TEXTURE_EMBEDDED_COLOR_UNUSABLE",
                        .field = input.relativePath.generic_string(),
                        .message = info.description + " cannot be used (" + info.note +
                            "); the texture is read as sRGB.",
                    });
                }
            }
            result.documentBytes = serializeParsedImages(decoded.images, flags);
            result.dependencies.push_back({
                .type = AssetDependencyType::Tool,
                .location = kDirectXTexCodecId,
                .contentHash =
                    kDirectXTexCodecContentHash,
            });
            result.dependencies.push_back({
                .type = AssetDependencyType::Tool,
                .location = kBc7eCodecId,
                .contentHash = kBc7eCodecContentHash,
            });
        } catch (const std::exception& exception) {
            addError(result.diagnostics, "TEXTURE_SOURCE_CONVERT",
                input.relativePath.generic_string(), exception.what());
        }
        return result;
    }

    CookProduct TextureImporter::cook(
        const ParsedSourceAsset& source,
        const NormalizedImportSettings& settings,
        const CookTarget& target,
        const AssetCookContext& context,
        std::stop_token stopToken) const {
        (void)target;
        (void)context;
        CookProduct failed{
            .artifactType = "iridium.texture",
            .artifactSchemaVersion = kCookedTextureSchemaVersion,
        };
        if (stopToken.stop_requested()) {
            addError(
                failed.diagnostics,
                "TEXTURE_COOK_CANCELLED", "/",
                "Texture cook was cancelled.");
            return failed;
        }
        if (hasCookErrors(source.diagnostics) || !settings.valid()) {
            addError(failed.diagnostics, "TEXTURE_COOK_INPUT", "/",
                "Texture cook input is invalid.");
            return failed;
        }
        PreparedTextureEncode prepared =
            prepareTextureEncode(source, settings, stopToken);
        if (hasCookErrors(prepared.diagnostics)) {
            failed.diagnostics = std::move(prepared.diagnostics);
            return failed;
        }
        // Strips only pay off when they can run in parallel; a thread without
        // a task system encodes whole mips (the same bytes).
        const std::vector<TextureEncodeJob> jobs = textureEncodeJobs(
            prepared, Tasks::TaskSystem::forCurrentThread() != nullptr);
        std::vector<std::exception_ptr> errors(jobs.size());
        runCookJobs(jobs.size(), [&](size_t index) {
            try {
                if (stopToken.stop_requested()) {
                    throw std::runtime_error("Texture cook was cancelled.");
                }
                runTextureEncodeJob(prepared, jobs[index]);
            }
            catch (...) {
                errors[index] = std::current_exception();
            }
        }, "asset.texture.encode");
        try {
            for (const std::exception_ptr& error : errors) {
                if (error) std::rethrow_exception(error);
            }
        }
        catch (const std::exception& exception) {
            addError(failed.diagnostics, "TEXTURE_COOK_EXCEPTION", "/",
                exception.what());
            return failed;
        }
        return finishTextureEncode(std::move(prepared));
    }

    std::optional<TextureSourceExtent> probeTextureSourceExtent(
        const std::filesystem::path& relativePath,
        std::span<const std::byte> sourceBytes) {
#if defined(_WIN32)
        if (sourceBytes.empty()) return std::nullopt;
        DirectX::TexMetadata metadata{};
        HRESULT result = E_FAIL;
        const std::string extension = lowerExtension(relativePath);
        if (extension == ".dds") {
            result = DirectX::GetMetadataFromDDSMemory(sourceBytes.data(),
                sourceBytes.size(), DirectX::DDS_FLAGS_NONE, metadata);
        } else if (extension == ".hdr") {
            result = DirectX::GetMetadataFromHDRMemory(sourceBytes.data(),
                sourceBytes.size(), metadata);
        } else if (extension == ".tga") {
            result = DirectX::GetMetadataFromTGAMemory(sourceBytes.data(),
                sourceBytes.size(), DirectX::TGA_FLAGS_NONE, metadata);
        } else {
            ComScope com;
            if (!com.usable()) return std::nullopt;
            result = DirectX::GetMetadataFromWICMemory(sourceBytes.data(),
                sourceBytes.size(), DirectX::WIC_FLAGS_NONE, metadata);
        }
        if (FAILED(result) || metadata.width == 0 || metadata.height == 0 ||
            metadata.width > std::numeric_limits<uint32_t>::max() ||
            metadata.height > std::numeric_limits<uint32_t>::max()) {
            return std::nullopt;
        }
        return TextureSourceExtent{
            .width = static_cast<uint32_t>(metadata.width),
            .height = static_cast<uint32_t>(metadata.height),
            .images = static_cast<uint32_t>((std::max<size_t>)(1,
                metadata.mipLevels * metadata.arraySize)),
        };
#else
        (void)relativePath;
        (void)sourceBytes;
        return std::nullopt;
#endif
    }

    PreparedTextureEncode prepareTextureEncode(
        const ParsedSourceAsset& source,
        const NormalizedImportSettings& settings,
        std::stop_token stopToken) {
        std::vector<FloatRgbaImage> images;
        uint32_t documentFlags = 0;
        try {
            if (stopToken.stop_requested()) {
                throw std::runtime_error("Texture cook was cancelled.");
            }
            images = deserializeParsedImages(source.documentBytes, &documentFlags);
        } catch (const std::exception& exception) {
            PreparedTextureEncode prepared;
            const TextureSettingsResult canonical =
                canonicalizeTextureSettings(settings.values);
            if (!canonical.valid()) {
                prepared.diagnostics = canonical.diagnostics;
                return prepared;
            }
            addError(prepared.diagnostics, "TEXTURE_COOK_EXCEPTION", "/",
                exception.what());
            return prepared;
        }
        return prepareTextureEncode(std::move(images), settings, stopToken, nullptr,
            (documentFlags & ParsedTextureFlagAcesCg) != 0 ? TextureColorGamut::AcesCg
                : TextureColorGamut::Rec709);
    }

    PreparedTextureEncode prepareTextureEncode(
        std::vector<FloatRgbaImage>&& parsed,
        const NormalizedImportSettings& settings,
        std::stop_token stopToken,
        const FloatRgbaImage* pairedNormal,
        TextureColorGamut imagesGamut) {
        PreparedTextureEncode prepared;
        const TextureSettingsResult canonical =
            canonicalizeTextureSettings(settings.values);
        if (!canonical.valid()) {
            prepared.diagnostics = canonical.diagnostics;
            return prepared;
        }
#if defined(_WIN32)
        const auto cancelled =
            [&stopToken] {
                if (stopToken.stop_requested()) {
                    throw std::runtime_error(
                        "Texture cook was cancelled.");
                }
            };
        try {
            cancelled();
            if (parsed.empty()) {
                throw std::runtime_error("Texture source has no images.");
            }
            // M9d D3: a tagged colour texture moves to its storage gamut before any
            // filtering, so mips are filtered in the gamut they are stored in.
            if (!canonical.settings->gamut.isDefault()) {
                for (FloatRgbaImage& image : parsed) {
                    cancelled();
                    convertTextureGamut(image, canonical.settings->gamut,
                        canonical.settings->viewColorSpace == TextureViewColorSpace::sRGB);
                }
            }
            std::vector<FloatRgbaImage> mips;
            const TextureRoughnessVarianceSettings& variance =
                canonical.settings->roughnessVariance;
            if (variance.source ==
                TextureRoughnessVarianceSource::GeneratedFromNormal) {
                // The source is the normal image; the view is the constant
                // roughness factor plus the normals' variance.
                const FloatRgbaImage& normal = parsed.front();
                mips = constantRoughnessChain(normal.width, normal.height);
                applyRoughnessVariance(mips, normal, variance);
            } else if (canonical.settings->mipPolicy == TextureMipPolicy::FullChain) {
                mips = generateTextureMipChain(std::move(parsed.front()),
                    *canonical.settings, stopToken);
                if (variance.source ==
                    TextureRoughnessVarianceSource::PairedNormal) {
                    if (!pairedNormal) {
                        throw std::runtime_error(
                            "Roughness variance needs its paired normal image.");
                    }
                    cancelled();
                    applyRoughnessVariance(mips, *pairedNormal, variance);
                }
            } else if (canonical.settings->mipPolicy ==
                TextureMipPolicy::PreserveSource) {
                TextureImportSettings perMip = *canonical.settings;
                perMip.mipPolicy = TextureMipPolicy::None;
                for (FloatRgbaImage& sourceMip : parsed) {
                    cancelled();
                    mips.push_back(std::move(generateTextureMipChain(
                        std::move(sourceMip), perMip, stopToken).front()));
                }
            } else {
                TextureImportSettings baseOnly = *canonical.settings;
                baseOnly.mipPolicy = TextureMipPolicy::None;
                mips = generateTextureMipChain(std::move(parsed.front()), baseOnly,
                    stopToken);
            }
            parsed.clear();
            if (canonical.settings->quality ==
                    TextureCompressionQuality::Preview &&
                canonical.settings->mipPolicy ==
                    TextureMipPolicy::FullChain) {
                const auto previewBase =
                    std::ranges::find_if(
                        mips,
                        [](const FloatRgbaImage&
                            mip) {
                            return mip.width <=
                                    kEditorPreviewTextureMaxDimension &&
                                mip.height <=
                                    kEditorPreviewTextureMaxDimension;
                        });
                if (previewBase != mips.end()) {
                    mips.erase(
                        mips.begin(),
                        previewBase);
                }
            }

            const TextureFormat format =
                selectTextureProductFormat(*canonical.settings);
            prepared.manifest = CookedTextureManifest{
                .width = mips.front().width,
                .height = mips.front().height,
                .storageFormat = format,
                .viewColorSpace = canonical.settings->viewColorSpace,
                .semantic = canonical.settings->semantic,
                .quality = canonical.settings->quality,
                .alphaMode = canonical.settings->alphaMode,
                .codecId = format == TextureFormat::BC7_UNorm ||
                        format == TextureFormat::BC7_sRGB
                    ? kBc7eCodecId : kDirectXTexCodecId,
                .codecVersion = kTextureCodecVersion,
            };
            prepared.manifest.colorGamut = canonical.settings->gamut.isDefault()
                ? imagesGamut : canonical.settings->gamut.storage;
            uint64_t payloadSize = 0;
            for (const FloatRgbaImage& mip : mips) {
                cancelled();
                if (format ==
                        TextureFormat::BC6H_UFloat &&
                    std::any_of(mip.rgba.begin(), mip.rgba.end(),
                        [](float value) { return value < 0.0f; })) {
                    throw std::runtime_error(
                        "BC6H unsigned-float products reject negative HDR values");
                }
                const uint64_t size =
                    textureMipDataSize(format, mip.width, mip.height);
                prepared.manifest.mips.push_back({
                    .width = mip.width,
                    .height = mip.height,
                    .byteOffset = payloadSize,
                    .byteSize = size,
                });
                payloadSize += size;
            }
            prepared.payload.resize(static_cast<size_t>(payloadSize));
            prepared.mips = std::move(mips);
            prepared.quality = canonical.settings->quality;
        } catch (const std::exception& exception) {
            addError(prepared.diagnostics, "TEXTURE_COOK_EXCEPTION", "/",
                exception.what());
        }
#else
        (void)parsed;
        (void)stopToken;
        addError(prepared.diagnostics, "TEXTURE_CODEC_PLATFORM", "/",
            "The pinned DirectXTex production cooker is available on Windows.");
#endif
        return prepared;
    }

    std::vector<TextureEncodeJob> textureEncodeJobs(
        const PreparedTextureEncode& prepared, bool splitMips) {
        // About this many 4x4 blocks per strip job (about 20 ms of BC7 at
        // iteration quality and 0.2 s at production on the reference CPU).
        constexpr uint64_t kEncodeStripBlocks = 16384;
        std::vector<TextureEncodeJob> jobs;
        const TextureFormat format = prepared.manifest.storageFormat;
        for (uint32_t mip = 0; mip < prepared.mips.size(); ++mip) {
            const uint64_t blocksWide = (static_cast<uint64_t>(
                prepared.mips[mip].width) + 3u) / 4u;
            const uint64_t blockRows = (static_cast<uint64_t>(
                prepared.mips[mip].height) + 3u) / 4u;
            if (!splitMips || !isBlockCompressed(format) ||
                blocksWide * blockRows <= kEncodeStripBlocks) {
                jobs.push_back({ .mip = mip });
                continue;
            }
            // The codecs encode every 4x4 block from its own pixels (no
            // dithering or other cross-block state at TEX_COMPRESS_DEFAULT;
            // bc7e is called once per block row either way), strips start on
            // block rows, and the layout is block-row major, so the strips
            // concatenate to the bytes of a whole-mip encode.
            const uint64_t rowsPerStrip =
                (std::max<uint64_t>)(1u, kEncodeStripBlocks / blocksWide);
            for (uint64_t first = 0; first < blockRows; first += rowsPerStrip) {
                jobs.push_back({
                    .mip = mip,
                    .firstBlockRow = static_cast<uint32_t>(first),
                    .blockRows = static_cast<uint32_t>(
                        (std::min)(rowsPerStrip, blockRows - first)),
                });
            }
        }
        return jobs;
    }

    void runTextureEncodeJob(PreparedTextureEncode& prepared,
        const TextureEncodeJob& job) {
#if defined(_WIN32)
        if (job.mip >= prepared.mips.size() ||
            job.mip >= prepared.manifest.mips.size()) {
            throw std::out_of_range("Texture encode job names no mip.");
        }
        const FloatRgbaImage& mip = prepared.mips[job.mip];
        const TextureFormat format = prepared.manifest.storageFormat;
        const auto& layout = prepared.manifest.mips[job.mip];
        uint32_t firstRow = 0;
        uint32_t rows = mip.height;
        uint64_t offset = layout.byteOffset;
        uint64_t size = layout.byteSize;
        if (job.blockRows != 0) {
            const uint64_t blocksWide = (static_cast<uint64_t>(mip.width) + 3u) / 4u;
            const uint64_t blockRows = (static_cast<uint64_t>(mip.height) + 3u) / 4u;
            if (!isBlockCompressed(format) || job.firstBlockRow >= blockRows ||
                job.blockRows > blockRows - job.firstBlockRow) {
                throw std::out_of_range("Texture encode strip is out of range.");
            }
            const uint64_t rowBytes = layout.byteSize / blockRows;
            firstRow = job.firstBlockRow * 4u;
            rows = (std::min)(job.blockRows * 4u, mip.height - firstRow);
            offset += job.firstBlockRow * rowBytes;
            size = job.blockRows * rowBytes;
            (void)blocksWide;
        }
        if (offset + size > prepared.payload.size()) {
            throw std::runtime_error("Texture encode job exceeds its payload.");
        }
        if (format == TextureFormat::BC7_UNorm ||
            format == TextureFormat::BC7_sRGB) {
            // BC7 UNORM and sRGB use identical block bits. The float values are
            // already the encoded view values; the runtime image view supplies
            // the sRGB decode.
            const uint32_t blockRows = (mip.height + 3u) / 4u;
            encodeBc7BlockRows(mip.rgba.data(), mip.width, mip.height,
                job.blockRows != 0 ? job.firstBlockRow : 0u,
                job.blockRows != 0 ? job.blockRows : blockRows,
                prepared.quality == TextureCompressionQuality::Production
                    ? Bc7EncodeEffort::Production : Bc7EncodeEffort::Iteration,
                std::span<std::byte>(prepared.payload.data() + offset,
                    static_cast<size_t>(size)));
            return;
        }
        DirectX::ScratchImage encoded;
        const HRESULT result = encodeImage(mip.width, rows,
            mip.rgba.data() + static_cast<size_t>(mip.width) * 4u * firstRow,
            format, prepared.quality, encoded);
        if (FAILED(result)) {
            throw std::runtime_error(hresultMessage(result));
        }
        const DirectX::Image* output = encoded.GetImage(0, 0, 0);
        if (!output || output->slicePitch != size ||
            offset + size > prepared.payload.size()) {
            throw std::runtime_error(
                "DirectXTex returned an unexpected texture mip layout");
        }
        std::memcpy(prepared.payload.data() + offset, output->pixels,
            static_cast<size_t>(size));
#else
        (void)prepared;
        (void)job;
        throw std::runtime_error(
            "The pinned DirectXTex production cooker is available on Windows.");
#endif
    }

    CookProduct finishTextureEncode(PreparedTextureEncode&& prepared) {
        prepared.mips.clear();
        prepared.mips.shrink_to_fit();
        return makeCookedTextureProduct(prepared.manifest, prepared.payload);
    }

} // namespace Iridium
