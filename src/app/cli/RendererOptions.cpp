#include "app/cli/ApplicationCliOptions.h"

#include "app/ApplicationConfig.h"
#include "app/cli/CliValueParsers.h"
#include "app/DisplayCalibrationFile.h"
#include "app/ProjectSettingsFile.h"
#include "renderer/color/OutputOperator.h"

#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <system_error>

namespace Iridium::AppCli {

    namespace {

        double parseExposure(std::string_view text) {
            double value = 0.0;
            const auto [end, error] = std::from_chars(
                text.data(), text.data() + text.size(), value);
            if (error != std::errc{} || end != text.data() + text.size() ||
                !std::isfinite(value) || value < -16.0 || value > 16.0) {
                throw std::invalid_argument(
                    "--exposure-ev requires a finite value in [-16, 16]");
            }
            return value;
        }

        // Shadow/GPU/probe LOD caps share one shape: "<name> requires 0..15".
        uint32_t parseLodLevel(std::string_view text, const char* option) {
            const uint64_t level = parseUnsigned(text, option);
            if (level > 15u) {
                throw std::invalid_argument(std::string(option) + " requires 0..15");
            }
            return static_cast<uint32_t>(level);
        }

        // Exactly N finite comma-separated numbers (nothing before, between
        // or after them), or `message`.
        template <size_t N>
        std::array<float, N> parseNumberList(std::string_view value, const char* message) {
            std::array<float, N> numbers{};
            for (size_t index = 0; index < N; ++index) {
                const size_t comma = value.find(',');
                if ((comma == std::string_view::npos) != (index + 1 == N))
                    throw std::invalid_argument(message);
                const std::string_view part = value.substr(0, comma);
                const auto [end, error] = std::from_chars(part.data(),
                    part.data() + part.size(), numbers[index]);
                if (error != std::errc{} || end != part.data() + part.size() ||
                    !std::isfinite(numbers[index]))
                    throw std::invalid_argument(message);
                if (comma != std::string_view::npos) value.remove_prefix(comma + 1);
            }
            return numbers;
        }

    } // namespace

    void registerRendererOptions(Cli::CliOptionRegistry& registry,
        ApplicationConfig& config) {
        const std::string_view owner = kRendererOwner;
        ApplicationConfig& c = config;

        addValueOption(registry, owner, "--cluster-tile-size", "SIZE",
            "Diagnostic bake-off: 16 or 32 (default) pixels",
            "--cluster-tile-size requires 16 or 32",
            [&c](std::string_view value) {
                const uint64_t size = parseUnsigned(value, "--cluster-tile-size");
                if (size != 16 && size != 32) {
                    throw std::invalid_argument("--cluster-tile-size requires 16 or 32");
                }
                c.clusterTileSize = static_cast<uint32_t>(size);
            });
        addValueOption(registry, owner, "--cluster-depth-slices", "COUNT",
            "Diagnostic bake-off: 24 (default) or 32 logarithmic slices",
            "--cluster-depth-slices requires 24 or 32",
            [&c](std::string_view value) {
                const uint64_t slices = parseUnsigned(value, "--cluster-depth-slices");
                if (slices != 24 && slices != 32) {
                    throw std::invalid_argument("--cluster-depth-slices requires 24 or 32");
                }
                c.clusterDepthSlices = static_cast<uint32_t>(slices);
            });
        addValueOption(registry, owner, "--shadow-directional-resolution", "SIZE",
            "Directional map size: 512, 1024, 2048, or 4096",
            "--shadow-directional-resolution requires 512, 1024, 2048, or 4096",
            [&c](std::string_view value) {
                const uint64_t resolution =
                    parseUnsigned(value, "--shadow-directional-resolution");
                if (resolution != 512 && resolution != 1024 &&
                    resolution != 2048 && resolution != 4096) {
                    throw std::invalid_argument(
                        "--shadow-directional-resolution requires 512, 1024, 2048, or 4096");
                }
                c.shadowSettings.directionalResolution = static_cast<uint32_t>(resolution);
            });
        addValueOption(registry, owner, "--shadow-directional-lights", "COUNT",
            "Concurrent shadowed directional lights: 1 or 2",
            "--shadow-directional-lights requires 1 or 2",
            [&c](std::string_view value) {
                const uint64_t count = parseUnsigned(value, "--shadow-directional-lights");
                if (count == 0 || count > kDirectionalShadowLightCapacity) {
                    throw std::invalid_argument("--shadow-directional-lights requires 1 or 2");
                }
                c.shadowSettings.maximumDirectionalLights = static_cast<uint32_t>(count);
            });
        addValueOption(registry, owner, "--shadow-directional-source-diameter", "DEGREES",
            "Directional emitter diameter: 0 to 5 degrees",
            "--shadow-directional-source-diameter requires degrees in [0, 5]",
            [&c](std::string_view value) {
                c.shadowSettings.directionalSourceAngularDiameterDegrees =
                    static_cast<float>(parseFiniteRange(value,
                        "--shadow-directional-source-diameter", 0.0, 5.0));
            });
        addValueOption(registry, owner, "--shadow-directional-distance", "METRES",
            "Maximum camera-relative directional shadow coverage",
            "--shadow-directional-distance requires metres in [1, 100000]",
            [&c](std::string_view value) {
                c.shadowSettings.directionalMaximumDistanceMeters =
                    static_cast<float>(parseFiniteRange(value,
                        "--shadow-directional-distance", 1.0, 100'000.0));
            });
        addValueOption(registry, owner, "--shadow-directional-receiver-bias", "TEXELS",
            "Constant receiver-depth bias: 0 to 8 shadow texels",
            "--shadow-directional-receiver-bias requires shadow texels in [0, 8]",
            [&c](std::string_view value) {
                c.shadowSettings.directionalReceiverDepthBiasTexels =
                    static_cast<float>(parseFiniteRange(value,
                        "--shadow-directional-receiver-bias", 0.0, 8.0));
            });
        addValueOption(registry, owner, "--shadow-directional-receiver-plane-clamp", "TEXELS",
            "Receiver-plane correction clamp: 0 to 8 shadow texels",
            "--shadow-directional-receiver-plane-clamp requires shadow texels in [0, 8]",
            [&c](std::string_view value) {
                c.shadowSettings.directionalReceiverPlaneClampTexels =
                    static_cast<float>(parseFiniteRange(value,
                        "--shadow-directional-receiver-plane-clamp", 0.0, 8.0));
            });
        addValueOption(registry, owner, "--shadow-directional-normal-offset", "TEXELS",
            "Geometric-normal receiver offset: 0 to 4 shadow texels",
            "--shadow-directional-normal-offset requires shadow texels in [0, 4]",
            [&c](std::string_view value) {
                c.shadowSettings.directionalNormalOffsetTexels =
                    static_cast<float>(parseFiniteRange(value,
                        "--shadow-directional-normal-offset", 0.0, 4.0));
            });
        addValueOption(registry, owner, "--shadow-filter", "NAME",
            "fixed or pcss (default)",
            "--shadow-filter requires fixed or pcss",
            [&c](std::string_view value) {
                if (value == "fixed") {
                    c.shadowSettings.filterMode = ShadowFilterMode::FixedPcf;
                }
                else if (value == "pcss") {
                    c.shadowSettings.filterMode = ShadowFilterMode::ContactHardeningPcss;
                }
                else {
                    throw std::invalid_argument("--shadow-filter requires fixed or pcss");
                }
            });
        addValueOption(registry, owner, "--shadow-representation", "NAME",
            "conventional (default) or virtual (virtual shadow maps, ADR-0022)",
            "--shadow-representation requires conventional or virtual",
            [&c](std::string_view value) {
                if (value == "conventional") {
                    c.shadowSettings.virtualMaps.representation =
                        ShadowRepresentation::ConventionalMap;
                }
                else if (value == "virtual") {
                    c.shadowSettings.virtualMaps.representation =
                        ShadowRepresentation::VirtualMap;
                }
                else {
                    throw std::invalid_argument(
                        "--shadow-representation requires conventional or virtual");
                }
            });
        addValueOption(registry, owner, "--shadow-virtual-pool-pages", "PAGES",
            "Virtual shadow pool: 2048, 4096, 8192 (default), or 16384 pages of 128 texels",
            "--shadow-virtual-pool-pages requires 2048, 4096, 8192, or 16384",
            [&c](std::string_view value) {
                const uint64_t pages = parseUnsigned(value, "--shadow-virtual-pool-pages");
                if (pages != 2048 && pages != 4096 && pages != 8192 && pages != 16384) {
                    throw std::invalid_argument(
                        "--shadow-virtual-pool-pages requires 2048, 4096, 8192, or 16384");
                }
                c.shadowSettings.virtualMaps.poolPages = static_cast<uint32_t>(pages);
            });
        addValueOption(registry, owner, "--shadow-virtual-raster-pages", "PAGES",
            "Virtual shadow pages drawn per frame (fallback pages are exempt): 16 to 16384",
            "--shadow-virtual-raster-pages requires pages in [16, 16384]",
            [&c](std::string_view value) {
                const uint64_t pages = parseUnsigned(value, "--shadow-virtual-raster-pages");
                if (pages < 16 || pages > 16384) {
                    throw std::invalid_argument(
                        "--shadow-virtual-raster-pages requires pages in [16, 16384]");
                }
                c.shadowSettings.virtualMaps.rasterPagesPerFrame = static_cast<uint32_t>(pages);
            });
        addValueOption(registry, owner, "--shadow-virtual-caster-triangles", "COUNT",
            "Triangles of indexed casters drawn into virtual shadow pages per frame "
            "(default 4000000); pages past it wait for a later frame",
            "--shadow-virtual-caster-triangles requires a count in [100000, 4000000000]",
            [&c](std::string_view value) {
                const uint64_t count = parseUnsigned(value, "--shadow-virtual-caster-triangles");
                if (count < 100'000 || count > 4'000'000'000ull) {
                    throw std::invalid_argument("--shadow-virtual-caster-triangles requires "
                        "a count in [100000, 4000000000]");
                }
                c.shadowSettings.virtualMaps.casterTrianglesPerFrame =
                    static_cast<uint32_t>(count);
            });
        addValueOption(registry, owner, "--shadow-virtual-resolution-bias", "LEVELS",
            "Virtual shadow density: 0 (default) is one shadow texel per output pixel, "
            "-1 doubles the shadow resolution, +1 halves it; [-2, 4]",
            "--shadow-virtual-resolution-bias requires levels in [-2, 4]",
            [&c](std::string_view value) {
                c.shadowSettings.virtualMaps.resolutionBias = static_cast<float>(
                    parseFiniteRange(value, "--shadow-virtual-resolution-bias", -2.0, 4.0));
            });
        addValueOption(registry, owner, "--shadow-spot-atlas-resolution", "SIZE",
            "Persistent spot atlas size: 2048, 4096, or 8192",
            "--shadow-spot-atlas-resolution requires 2048, 4096, or 8192",
            [&c](std::string_view value) {
                const uint64_t resolution =
                    parseUnsigned(value, "--shadow-spot-atlas-resolution");
                if (resolution != 2048 && resolution != 4096 && resolution != 8192) {
                    throw std::invalid_argument(
                        "--shadow-spot-atlas-resolution requires 2048, 4096, or 8192");
                }
                c.shadowSettings.spotAtlasResolution = static_cast<uint32_t>(resolution);
            });
        addValueOption(registry, owner, "--gbuffer-layout", "NAME",
            "reference (production) or quality/compact experiments",
            "--gbuffer-layout requires reference, quality, or compact",
            [&c](std::string_view value) {
                const auto layout = parseGBufferLayout(value);
                if (!layout) throw std::invalid_argument("unknown GBuffer layout");
                c.gBufferLayout = *layout;
            });
        addValueOption(registry, owner, "--opaque-path", "NAME",
            "auto (default: visibility when supported), visibility or gbuffer",
            "--opaque-path requires auto, gbuffer or visibility",
            [&c](std::string_view value) {
                const auto path = parseOpaquePath(value);
                if (!path) throw std::invalid_argument("unknown opaque path");
                c.opaquePath = *path;
            });
        addValueOption(registry, owner, "--geometry-path", "NAME",
            "auto (default: virtualized when supported), indexed, or virtualized "
            "(models cooked with clusters are drawn through mesh shaders)",
            "--geometry-path requires auto, indexed or virtualized",
            [&c](std::string_view value) {
                const auto path = parseGeometryPath(value);
                if (!path) throw std::invalid_argument("unknown geometry path");
                c.geometryPath = *path;
            });
        addValueOption(registry, owner, "--mesh-shaders", "STATE",
            "on (default) or off: off leaves VK_EXT_mesh_shader disabled, as on a "
            "device without it (clustered models then draw through the indexed path)",
            "--mesh-shaders requires on or off",
            [&c](std::string_view value) {
                if (value == "on") c.meshShaders = true;
                else if (value == "off") c.meshShaders = false;
                else throw std::invalid_argument("unknown mesh shader state");
            });
        addValueOption(registry, owner, "--geometry-error-pixels", "PIXELS",
            "Virtualized geometry detail: allowed error in pixels, 0.25 to 16 (default 1)",
            "--geometry-error-pixels requires a value in [0.25,16]",
            [&c](std::string_view value) {
                const float pixels = std::stof(std::string(value));
                if (!(pixels >= 0.25f && pixels <= 16.0f))
                    throw std::invalid_argument("geometry error pixels out of range");
                c.geometryErrorPixels = pixels;
            });
        addValueOption(registry, owner, "--geometry-occlusion", "STATE",
            "on (default) or off: two-pass occlusion culling of virtualized geometry",
            "--geometry-occlusion requires on or off",
            [&c](std::string_view value) {
                if (value == "on") c.geometryOcclusion = true;
                else if (value == "off") c.geometryOcclusion = false;
                else throw std::invalid_argument("unknown geometry occlusion state");
            });
        addValueOption(registry, owner, "--geometry-traversal", "STATE",
            "on (default) or off: select clusters through the hierarchy, or test every "
            "cluster (the reference; same result)",
            "--geometry-traversal requires on or off",
            [&c](std::string_view value) {
                if (value == "on") c.geometryTraversal = true;
                else if (value == "off") c.geometryTraversal = false;
                else throw std::invalid_argument("unknown geometry traversal state");
            });
        addValueOption(registry, owner, "--geometry-page-budget-mb", "MIB",
            "the cluster page pool in MiB, at most 4096; 0 (default) keeps "
            "everything resident",
            "--geometry-page-budget-mb requires a size in MiB",
            [&c](std::string_view value) {
                const uint64_t size = parseUnsigned(value, "--geometry-page-budget-mb");
                if (size > GeometryClusterPoolMaximumMiB)
                    throw std::invalid_argument("geometry page budget out of range");
                c.geometryPageBudgetMiB = static_cast<uint32_t>(size);
            });
        addValueOption(registry, owner, "--geometry-shadow-casters", "STATE",
            "on (default) or off: virtualized geometry casts shadows and is captured "
            "by reflection probes as clusters, or through the indexed paths",
            "--geometry-shadow-casters requires on or off",
            [&c](std::string_view value) {
                if (value == "on") c.geometryShadowCasters = true;
                else if (value == "off") c.geometryShadowCasters = false;
                else throw std::invalid_argument("unknown geometry shadow caster state");
            });
        addValueOption(registry, owner, "--geometry-shadow-one-sided", "STATE",
            "on (default) or off: cluster shadow casters of one-sided materials cull "
            "their back faces, or every cluster caster is drawn two-sided",
            "--geometry-shadow-one-sided requires on or off",
            [&c](std::string_view value) {
                if (value == "on") c.geometryShadowOneSided = true;
                else if (value == "off") c.geometryShadowOneSided = false;
                else throw std::invalid_argument("unknown geometry shadow sidedness state");
            });
        addValueOption(registry, owner, "--geometry-shadow-error-texels", "TEXELS",
            "Virtualized shadow caster detail: allowed error in shadow texels, 0.1 to 16 "
            "(default 1)",
            "--geometry-shadow-error-texels requires a value in [0.1,16]",
            [&c](std::string_view value) {
                const float texels = std::stof(std::string(value));
                if (!(texels >= 0.1f && texels <= 16.0f))
                    throw std::invalid_argument("geometry shadow error texels out of range");
                c.geometryShadowErrorTexels = texels;
            });
        addValueOption(registry, owner, "--geometry-raster", "NAME",
            "hybrid (default) or mesh: rasterize clusters of small triangles in "
            "compute, or draw every cluster through mesh shaders (ADR-0019)",
            "--geometry-raster requires mesh or hybrid",
            [&c](std::string_view value) {
                if (value == "hybrid") c.geometrySoftwareRaster = true;
                else if (value == "mesh") c.geometrySoftwareRaster = false;
                else throw std::invalid_argument("unknown geometry rasterizer");
            });
        addValueOption(registry, owner, "--geometry-shadow-raster", "NAME",
            "mesh (default) or hybrid: cluster shadow casters all through mesh shaders, "
            "or those of small triangles rasterized in compute (directional cascades)",
            "--geometry-shadow-raster requires mesh or hybrid",
            [&c](std::string_view value) {
                if (value == "hybrid") c.geometryShadowSoftwareRaster = true;
                else if (value == "mesh") c.geometryShadowSoftwareRaster = false;
                else throw std::invalid_argument("unknown geometry shadow rasterizer");
            });
        addValueOption(registry, owner, "--geometry-raster-pixels", "PIXELS",
            "Hybrid rasterizers: clusters whose triangles are at most this many pixels "
            "(shadow texels) across take the compute path, 0.5 to 32 (default 4)",
            "--geometry-raster-pixels requires a value in [0.5,32]",
            [&c](std::string_view value) {
                const float pixels = std::stof(std::string(value));
                if (!(pixels >= 0.5f && pixels <= 32.0f))
                    throw std::invalid_argument("geometry raster pixels out of range");
                c.geometrySoftwareTrianglePixels = pixels;
            });
        addValueOption(registry, owner, "--indexed-occlusion", "STATE",
            "off (default) or on: two-pass occlusion culling of indexed opaque "
            "geometry (visibility path)",
            "--indexed-occlusion requires on or off",
            [&c](std::string_view value) {
                if (value == "on") c.indexedOcclusion = true;
                else if (value == "off") c.indexedOcclusion = false;
                else throw std::invalid_argument("unknown indexed occlusion state");
            });
        addValueOption(registry, owner, "--geometry-debug", "NAME",
            "off (default), triangles (colour every opaque triangle), or clusters, "
            "levels, pages (colour virtualized geometry by cluster, DAG level or "
            "streamed page)",
            "--geometry-debug requires off, triangles, clusters, levels or pages",
            [&c](std::string_view value) {
                const auto view = parseGeometryDebugView(value);
                if (!view) throw std::invalid_argument("unknown geometry debug view");
                c.geometryDebug = *view;
            });
        addValueOption(registry, owner, "--geometry-freeze-culling-frame", "FRAME",
            "Debug aid: from this frame on, cluster culling keeps the camera it had "
            "while the camera moves on (0 = never, the default)",
            "--geometry-freeze-culling-frame requires a frame number",
            [&c](std::string_view value) {
                c.geometryFreezeCullingFrame =
                    static_cast<uint32_t>(std::stoul(std::string(value)));
            });
        addValueOption(registry, owner, "--exposure-ev", "EV",
            "Manual output exposure in [-16,+16] stops",
            "--exposure-ev requires a value",
            [&c](std::string_view value) { c.manualExposureEv = parseExposure(value); });
        addValueOption(registry, owner, "--output-operator", "NAME",
            "neutral (Iridium Neutral, default), aces2, agx, pbr-neutral (Khronos PBR "
            "Neutral), legacy, or identity",
            "--output-operator requires aces2, neutral, agx, pbr-neutral, legacy, or identity",
            [&c](std::string_view value) {
                if (value == "aces2") {
                    c.outputOperator = OutputTransformOperator::Aces2;
                }
                else if (value == "neutral") {
                    c.outputOperator = OutputTransformOperator::IridiumNeutral;
                }
                else if (value == "agx") {
                    c.outputOperator = OutputTransformOperator::AgX;
                }
                else if (value == "pbr-neutral") {
                    c.outputOperator = OutputTransformOperator::KhronosPbrNeutral;
                }
                else if (value == "legacy") {
                    c.outputOperator = OutputTransformOperator::AcesFittedLegacy;
                }
                else if (value == "identity") {
                    c.outputOperator = OutputTransformOperator::IdentityClampDiagnostic;
                }
                else {
                    throw std::invalid_argument(
                        "--output-operator requires aces2, neutral, agx, pbr-neutral, legacy, or identity");
                }
            });
        addValueOption(registry, owner, "--output-lut", "MODE",
            "generated (default: engine ACES 2 fitted to the display) or pinned (the Academy-baked LUTs)",
            "--output-lut requires pinned or generated",
            [&c](std::string_view value) {
                if (value == "pinned") c.outputLutMode = OutputLutMode::Pinned;
                else if (value == "generated") c.outputLutMode = OutputLutMode::Generated;
                else throw std::invalid_argument("--output-lut requires pinned or generated");
            });
        addValueOption(registry, owner, "--output-dither", "MODE",
            "on (default: triangular dither at the final 8-bit SDR / 10-bit PQ write) or off",
            "--output-dither requires on or off",
            [&c](std::string_view value) {
                if (value == "on") c.outputDither.enabled = true;
                else if (value == "off") c.outputDither.enabled = false;
                else throw std::invalid_argument("--output-dither requires on or off");
            });
        addValueOption(registry, owner, "--output-dither-strength", "STEPS",
            "dither amplitude in code steps (default 1, 0 to 2)",
            "--output-dither-strength requires a value",
            [&c](std::string_view value) {
                c.outputDither.strength = static_cast<float>(
                    parseFiniteRange(value, "--output-dither-strength", 0.0, 2.0));
            });
        addValueOption(registry, owner, "--volume-grade-fold", "MODE",
            "on (default: a settled volume / camera grade is baked into the output table) or off (always per pixel)",
            "--volume-grade-fold requires on or off",
            [&c](std::string_view value) {
                if (value == "on") c.volumeGradeFold = true;
                else if (value == "off") c.volumeGradeFold = false;
                else throw std::invalid_argument("--volume-grade-fold requires on or off");
            });
        addValueOption(registry, owner, "--display-peak-source", "SOURCE",
            "windows (default: Windows' value, the display's colour profile or EDID), edid (the monitor's EDID), or setting (--peak-nits / project)",
            "--display-peak-source requires setting, windows, or edid",
            [&c](std::string_view value) {
                if (value == "setting") c.peakSource = DisplayPeakSource::Setting;
                else if (value == "windows" || value == "display")
                    c.peakSource = DisplayPeakSource::WindowsProfile;
                else if (value == "edid") c.peakSource = DisplayPeakSource::MonitorEdid;
                else throw std::invalid_argument(
                    "--display-peak-source requires setting, windows, or edid");
            });
        addValueOption(registry, owner, "--aces2-gamut-edge", "MODE",
            "smooth (default) or academy (the reference's hard switch, for interchange checks)",
            "--aces2-gamut-edge requires smooth or academy",
            [&c](std::string_view value) {
                if (value == "smooth") c.aces2AcademyExactGamutEdge = false;
                else if (value == "academy") c.aces2AcademyExactGamutEdge = true;
                else throw std::invalid_argument("--aces2-gamut-edge requires smooth or academy");
            });
        addValueOption(registry, owner, "--output-transport", "NAME",
            "auto, sdr (default), scrgb, or hdr10",
            "--output-transport requires auto, sdr, scrgb, or hdr10",
            [&c](std::string_view value) {
                if (value == "auto") {
                    c.outputTransport = Color::OutputTransport::Automatic;
                }
                else if (value == "sdr") {
                    c.outputTransport = Color::OutputTransport::SdrSrgb;
                }
                else if (value == "scrgb") {
                    c.outputTransport = Color::OutputTransport::ScRgb;
                }
                else if (value == "hdr10") {
                    c.outputTransport = Color::OutputTransport::Hdr10Pq;
                }
                else {
                    throw std::invalid_argument(
                        "--output-transport requires auto, sdr, scrgb, or hdr10");
                }
            });
        addValueOption(registry, owner, "--paper-white-nits", "NITS",
            "HDR UI/reference-white luminance (default 203)",
            "--paper-white-nits requires a value",
            [&c](std::string_view value) {
                c.paperWhiteNits = parseLuminance(value, "--paper-white-nits", 80.0, 1000.0);
            });
        addValueOption(registry, owner, "--reference-white-nits", "NITS",
            "Iridium Neutral: luminance of scene 1.0 in HDR (default 203; SDR caps it at 100)",
            "--reference-white-nits requires a value",
            [&c](std::string_view value) {
                c.neutral.referenceWhiteNits = static_cast<float>(
                    parseLuminance(value, "--reference-white-nits", 80.0, 1000.0));
                c.displayCommandLine.referenceWhite = true;
            });
        addValueOption(registry, owner, "--display-black-nits", "NITS",
            "Darkest level the display shows, counting room light on the screen "
            "(default 0: no black-level lift)",
            "--display-black-nits requires a value",
            [&c](std::string_view value) {
                c.displayAdaptation.minimumNits = static_cast<float>(
                    parseFiniteRange(value, "--display-black-nits", 0.0, 20.0));
                c.displayCommandLine.black = true;
            });
        addValueOption(registry, owner, "--display-full-frame-nits", "NITS",
            "Brightest full white frame the display holds without dimming; caps the "
            "reference white (default 0: no cap)",
            "--display-full-frame-nits requires a value",
            [&c](std::string_view value) {
                c.displayFullFrameNits = static_cast<float>(
                    parseFiniteRange(value, "--display-full-frame-nits", 0.0, 10000.0));
                c.displayCommandLine.fullFrame = true;
            });
        addValueOption(registry, owner, "--display-test-pattern", "BG,PATCH,PLUS,AREA",
            "Show a neutral test pattern in absolute nits instead of the scene: background, "
            "centred patch and plus-sign levels, and the patch's share of the screen (0-1)",
            "--display-test-pattern requires BG,PATCH,PLUS,AREA",
            [&c](std::string_view value) {
                std::array<float, 4> numbers{};
                size_t begin = 0;
                for (size_t index = 0; index < numbers.size(); ++index) {
                    const size_t comma = value.find(',', begin);
                    const bool last = index + 1 == numbers.size();
                    if ((comma == std::string_view::npos) != last)
                        throw std::invalid_argument(
                            "--display-test-pattern requires BG,PATCH,PLUS,AREA");
                    const std::string_view part = value.substr(begin,
                        last ? std::string_view::npos : comma - begin);
                    numbers[index] = static_cast<float>(parseFiniteRange(part,
                        "--display-test-pattern", 0.0, index == 3 ? 1.0 : 10000.0));
                    begin = comma + 1;
                }
                c.displayTestPattern = { .active = true, .backgroundNits = numbers[0],
                    .patchNits = numbers[1], .symbolNits = numbers[2],
                    .patchAreaFraction = numbers[3] };
            });
        addValueOption(registry, owner, "--display-profile", "NAME",
            "Calibration profile for this display: a profile name, or none (default: "
            "the saved choice, else the profile matching the reported peak)",
            "--display-profile requires a profile name or none",
            [&c](std::string_view value) {
                if (value.empty())
                    throw std::invalid_argument("--display-profile requires a profile name or none");
                c.displayProfile = std::string(value);
            });
        addValueOption(registry, owner, "--display-calibration-file", "PATH",
            "Read display calibration from this file (read-only). Interactive runs "
            "otherwise use display.calibration.json; benchmark and capture runs use none",
            "--display-calibration-file requires a path",
            [&c](std::string_view value) {
                std::string diagnostic;
                const std::filesystem::path path(value);
                std::error_code error;
                if (!std::filesystem::exists(path, error))
                    throw std::invalid_argument("Cannot open display calibration file " +
                        std::string(value));
                if (!loadDisplayCalibration(path, c.displayCalibration, diagnostic))
                    throw std::invalid_argument(diagnostic);
                c.displayCalibrationFile = path;
            });
        addValueOption(registry, owner, "--surround", "ROOM",
            "Room the display is viewed in: dark, dim (default: the reference, no change) or bright",
            "--surround requires dark, dim, or bright",
            [&c](std::string_view value) {
                if (value == "dark") c.displayAdaptation.surround = Color::Surround::Dark;
                else if (value == "dim") c.displayAdaptation.surround = Color::Surround::Dim;
                else if (value == "bright")
                    c.displayAdaptation.surround = Color::Surround::Bright;
                else throw std::invalid_argument("--surround requires dark, dim, or bright");
                c.displayCommandLine.surround = true;
            });
        addValueOption(registry, owner, "--surround-strength", "FRACTION",
            "How much of the surround change is applied, 0 to 1 (default 1)",
            "--surround-strength requires a value",
            [&c](std::string_view value) {
                c.displayAdaptation.surroundStrength = static_cast<float>(
                    parseFiniteRange(value, "--surround-strength", 0.0, 1.0));
                c.displayCommandLine.surroundStrength = true;
            });
        addValueOption(registry, owner, "--surround-model", "MODEL",
            "appearance (default: the appearance model's surround constants) or bt2390 "
            "(the gentler ITU-R BT.2390 ambient rule)",
            "--surround-model requires appearance or bt2390",
            [&c](std::string_view value) {
                if (value == "appearance")
                    c.displayAdaptation.surroundModel = Color::SurroundModel::AppearanceModel;
                else if (value == "bt2390")
                    c.displayAdaptation.surroundModel = Color::SurroundModel::Bt2390;
                else throw std::invalid_argument(
                    "--surround-model requires appearance or bt2390");
                c.displayCommandLine.surroundModel = true;
            });
        addValueOption(registry, owner, "--color-observer", "OBSERVER",
            "the standard observer that turns spectra into colour: cie2015 (default; CIE "
            "170-2 cone fundamentals, aligned to CIE 1931 at D65) or cie1931 (the "
            "observer every RGB colour space is defined by)",
            "--color-observer requires cie1931 or cie2015",
            [&c](std::string_view value) {
                const auto observer = Color::parseStandardObserver(value);
                if (!observer) throw std::invalid_argument(
                    "--color-observer requires cie1931 or cie2015");
                c.colorObserver = *observer;
            });
        addValueOption(registry, owner, "--thin-film", "MODE",
            "thin-film interference (iridescence): on (default) or off",
            "--thin-film requires on or off",
            [&c](std::string_view value) {
                if (value == "on") c.thinFilm = true;
                else if (value == "off") c.thinFilm = false;
                else throw std::invalid_argument("--thin-film requires on or off");
            });
        addValueOption(registry, owner, "--thin-film-strength", "FRACTION",
            "thin-film interference strength, 0-1: scales every material's iridescence "
            "factor (default 1)",
            "--thin-film-strength requires a value",
            [&c](std::string_view value) {
                c.thinFilmStrength = static_cast<float>(
                    parseFiniteRange(value, "--thin-film-strength", 0.0, 1.0));
            });
        addValueOption(registry, owner, "--thin-film-model", "MODEL",
            "spectral (default: interference over the whole spectrum) or cosine (the "
            "three-cosine tint it replaced; a diagnostic)",
            "--thin-film-model requires spectral or cosine",
            [&c](std::string_view value) {
                if (value == "spectral") c.thinFilmLegacyCosine = false;
                else if (value == "cosine") c.thinFilmLegacyCosine = true;
                else throw std::invalid_argument(
                    "--thin-film-model requires spectral or cosine");
            });
        addValueOption(registry, owner, "--dispersion", "MODE",
            "dispersion in glass (colour fringes from refraction): on (default) or off",
            "--dispersion requires on or off",
            [&c](std::string_view value) {
                if (value == "on") c.dispersion = true;
                else if (value == "off") c.dispersion = false;
                else throw std::invalid_argument("--dispersion requires on or off");
            });
        addValueOption(registry, owner, "--dispersion-strength", "FRACTION",
            "dispersion strength, 0-1: scales every material's dispersion (default 1)",
            "--dispersion-strength requires a value",
            [&c](std::string_view value) {
                c.dispersionStrength = static_cast<float>(
                    parseFiniteRange(value, "--dispersion-strength", 0.0, 1.0));
            });
        addValueOption(registry, owner, "--dispersion-samples", "COUNT",
            "wavelengths looked up per pixel of dispersive glass with temporal "
            "anti-aliasing, 1-64 (default 8)",
            "--dispersion-samples requires a count from 1 to 64",
            [&c](std::string_view value) {
                const uint64_t count = value.empty() ? 0u
                    : parseUnsigned(value, "--dispersion-samples");
                if (count < 1u || count > 64u) throw std::invalid_argument(
                    "--dispersion-samples requires a count from 1 to 64");
                c.dispersionSamples = static_cast<int>(count);
            });
        addValueOption(registry, owner, "--dispersion-static-samples", "COUNT",
            "wavelengths looked up per pixel of dispersive glass without temporal "
            "anti-aliasing, 1-64 (default 8)",
            "--dispersion-static-samples requires a count from 1 to 64",
            [&c](std::string_view value) {
                const uint64_t count = value.empty() ? 0u
                    : parseUnsigned(value, "--dispersion-static-samples");
                if (count < 1u || count > 64u) throw std::invalid_argument(
                    "--dispersion-static-samples requires a count from 1 to 64");
                c.dispersionStaticSamples = static_cast<int>(count);
            });
        addValueOption(registry, owner, "--emissive-balance", "FRACTION",
            "emissive balance, 0-1: dims each emitter by how much brighter its colour "
            "looks than a grey of the same luminance (default 0: as authored)",
            "--emissive-balance requires a value",
            [&c](std::string_view value) {
                c.emissiveBalance = static_cast<float>(
                    parseFiniteRange(value, "--emissive-balance", 0.0, 1.0));
            });
        addValueOption(registry, owner, "--exposure-perceived-brightness", "FRACTION",
            "auto exposure meters perceived brightness, 0-1: saturated colours count "
            "for more than a grey of the same luminance (default 0: luminance)",
            "--exposure-perceived-brightness requires a value",
            [&c](std::string_view value) {
                AutoExposureSettings settings =
                    c.autoExposureSettings.value_or(AutoExposureSettings{});
                settings.perceivedBrightness = static_cast<float>(parseFiniteRange(
                    value, "--exposure-perceived-brightness", 0.0, 1.0));
                c.autoExposureSettings = settings;
            });
        addValueOption(registry, owner, "--neutral-gamut-start", "FRACTION",
            "Iridium Neutral: where gamut compression starts, 0-0.99 of the way to the "
            "display gamut boundary (default 0.8)",
            "--neutral-gamut-start requires a value",
            [&c](std::string_view value) {
                c.neutral.gamutCompressionStart = static_cast<float>(
                    parseFiniteRange(value, "--neutral-gamut-start", 0.0, 0.99));
            });
        addValueOption(registry, owner, "--neutral-gamut-focus", "FRACTION",
            "Iridium Neutral: 0 compresses out-of-gamut colours at constant lightness, "
            "1 toward the display gamut cusp's lightness (keeps more chroma; default)",
            "--neutral-gamut-focus requires a value",
            [&c](std::string_view value) {
                c.neutral.gamutCompressionFocus = static_cast<float>(
                    parseFiniteRange(value, "--neutral-gamut-focus", 0.0, 1.0));
            });
        addValueOption(registry, owner, "--grade-file", "PATH",
            "Scene grade from a JSON file with the project file's \"grading\" fields "
            "(white balance, contrast, CDL, lift/gamma/gain)",
            "--grade-file requires a path",
            [&c](std::string_view value) {
                std::string diagnostic;
                std::shared_ptr<const Color::ColorLut> lut;   // M9c C5c: "lut_file"
                if (!loadColorGradeFile(std::filesystem::path(value), c.grade, diagnostic, &lut))
                    throw std::invalid_argument(diagnostic);
                if (lut) c.fileColorLuts[c.grade.lut] = std::move(lut);
            });
        addValueOption(registry, owner, "--peak-nits", "NITS",
            "HDR mastering/display peak (default 1000)",
            "--peak-nits requires a value",
            [&c](std::string_view value) {
                c.peakNits = parseLuminance(value, "--peak-nits", 100.0, 10000.0);
                c.displayCommandLine.peak = true;
            });
        addValueOption(registry, owner, "--debug-view", "NAME",
            "final, base-color, normal, roughness, metallic, emissive, depth, ao, f0, f90, "
            "material-id, material-flags, closure-class, cluster-occupancy, cluster-overflow, "
            "direct-lighting, shadow-cascade, shadow-visibility, transparency-class, "
            "transparency-fallback, transparency-interval, transparency-pyramid-mip, "
            "transparency-layers, transparency-overflow, motion-vectors, "
            "shadow-penumbra, shadow-texel-density, albedo-check, shadow-virtual, or "
            "shadow-virtual-pages",
            "--debug-view requires a view name",
            [&c](std::string_view value) {
                const auto view = parseRenderDebugView(value);
                if (!view) {
                    throw std::invalid_argument("Unknown debug view: " + std::string(value));
                }
                c.debugView = *view;
            });
        addValueOption(registry, owner, "--experimental-shadow-lod-error-texels", "N",
            "Opt-in directional/spot/point shadow-map LOD (0.01..64 texels)",
            "--experimental-shadow-lod-error-texels requires a texel threshold",
            [&c](std::string_view value) {
                c.experimentalShadowLodErrorTexels = static_cast<float>(parseFiniteRange(
                    value, "--experimental-shadow-lod-error-texels", 0.01, 64.0));
            });
        addValueOption(registry, owner, "--shadow-lod-max-level", "N",
            "Shadow-map LOD cap 0..15; zero pins LOD0",
            "--shadow-lod-max-level requires 0..15 (zero pins LOD0)",
            [&c](std::string_view value) {
                c.shadowLodMaximumLevel = parseLodLevel(value, "--shadow-lod-max-level");
            });
        addValueOption(registry, owner, "--experimental-gpu-lod-error-pixels", "N",
            "Opt-in main-GBuffer LOD (0.01..64 pixels)",
            "--experimental-gpu-lod-error-pixels requires a pixel threshold",
            [&c](std::string_view value) {
                c.experimentalGpuLodErrorPixels = static_cast<float>(parseFiniteRange(
                    value, "--experimental-gpu-lod-error-pixels", 0.01, 64.0));
            });
        addValueOption(registry, owner, "--gpu-lod-max-level", "N",
            "Experimental LOD cap 0..15; zero pins LOD0",
            "--gpu-lod-max-level requires 0..15 (zero pins LOD0)",
            [&c](std::string_view value) {
                c.gpuLodMaximumLevel = parseLodLevel(value, "--gpu-lod-max-level");
            });
        addValueOption(registry, owner, "--gpu-lod-hysteresis-fraction", "N",
            "Coarsening margin 0..0.5 (default 0.15)",
            "--gpu-lod-hysteresis-fraction requires 0..0.5",
            [&c](std::string_view value) {
                c.gpuLodHysteresisFraction = static_cast<float>(parseFiniteRange(
                    value, "--gpu-lod-hysteresis-fraction", 0.0, 0.5));
            });
        addValueOption(registry, owner, "--experimental-probe-lod-error-pixels", "N",
            "Opt-in face-invariant probe-capture LOD (0.01..64 pixels)",
            "--experimental-probe-lod-error-pixels requires a pixel threshold",
            [&c](std::string_view value) {
                c.experimentalProbeLodErrorPixels = static_cast<float>(parseFiniteRange(
                    value, "--experimental-probe-lod-error-pixels", 0.01, 64.0));
            });
        addValueOption(registry, owner, "--probe-lod-max-level", "N",
            "Probe-capture LOD cap 0..15; zero pins LOD0",
            "--probe-lod-max-level requires 0..15 (zero pins LOD0)",
            [&c](std::string_view value) {
                c.probeLodMaximumLevel = parseLodLevel(value, "--probe-lod-max-level");
            });
        addSwitch(registry, owner, "--experimental-depth-pyramid",
            "Build scene-depth mips for M7.6 qualification (no culling)",
            [&c] { c.experimentalDepthPyramid = true; });
        addSwitch(registry, owner, "--experimental-depth-occlusion-query",
            "Query eligible history without rejecting draws",
            [&c] {
                c.experimentalDepthPyramid = true;
                c.experimentalDepthOcclusionQuery = true;
            });
        addSwitch(registry, owner, "--experimental-depth-occlusion-rejection",
            "Experimental qualified Hi-Z indirect rejection",
            [&c] {
                c.experimentalDepthPyramid = true;
                c.experimentalDepthOcclusionQuery = true;
                c.experimentalDepthOcclusionRejection = true;
            });

        addValueOption(registry, owner, "--pipeline-cache", "DIR|off",
            "Pipeline cache directory (default: user cache), or off",
            "--pipeline-cache requires a directory or off",
            [&c](std::string_view value) {
                if (value.empty()) {
                    throw std::invalid_argument(
                        "--pipeline-cache requires a directory or off");
                }
                if (value == "off") {
                    c.pipelineCacheEnabled = false;
                    c.pipelineCacheDirectory.clear();
                }
                else {
                    c.pipelineCacheEnabled = true;
                    c.pipelineCacheDirectory = std::filesystem::path(value);
                }
            });

        addValueOption(registry, owner, "--render-graph-aliasing", "on|off",
            "Share memory between transient graph images (default on)",
            "--render-graph-aliasing requires on or off",
            [&c](std::string_view value) {
                if (value == "on") c.renderGraphAliasing = true;
                else if (value == "off") c.renderGraphAliasing = false;
                else throw std::invalid_argument("--render-graph-aliasing requires on or off");
            });

        addValueOption(registry, owner, "--anti-aliasing", "none|taa",
            "Main-view anti-aliasing: none or native temporal AA (default taa)",
            "--anti-aliasing requires none or taa",
            [&c](std::string_view value) {
                if (value == "none") c.antiAliasing = AntiAliasingMode::None;
                else if (value == "taa") c.antiAliasing = AntiAliasingMode::Taa;
                else throw std::invalid_argument("--anti-aliasing requires none or taa");
            });

        addValueOption(registry, owner, "--taa-settings", "MIN,MAX,MOTIONPX,GAMMA,SHARP,STATICGAMMA,STILLWEIGHT",
            "TAA tuning for evidence runs: history weights, motion, clip, reconstruction",
            "--taa-settings requires seven comma-separated numbers",
            [&c](std::string_view value) {
                std::array<float, 7> v{};
                size_t index = 0;
                while (index < v.size()) {
                    const size_t comma = value.find(',');
                    const std::string_view part = value.substr(0, comma);
                    const auto [end, error] = std::from_chars(part.data(),
                        part.data() + part.size(), v[index]);
                    if (error != std::errc{} || end != part.data() + part.size() ||
                        !std::isfinite(v[index]))
                        throw std::invalid_argument(
                            "--taa-settings requires seven comma-separated numbers");
                    ++index;
                    if (comma == std::string_view::npos) { value = {}; break; }
                    value.remove_prefix(comma + 1);
                }
                // Exactly seven numbers: nothing may follow the seventh.
                if (index != v.size() || !value.empty() ||
                    v[0] < 0.0f || v[1] > 1.0f || v[0] > v[1])
                    throw std::invalid_argument(
                        "--taa-settings requires seven comma-separated numbers");
                c.taaTuning = TemporalAntiAliasingTuning{ v[0], v[1], v[2], v[3], v[4], v[5], v[6] };
            });

        addValueOption(registry, owner, "--exposure", "manual|auto",
            "Exposure: the manual EV, or GPU auto-exposure with it as compensation (default auto)",
            "--exposure requires manual or auto",
            [&c](std::string_view value) {
                if (value == "manual") c.exposureMode = ExposureMode::Manual;
                else if (value == "auto") c.exposureMode = ExposureMode::Auto;
                else throw std::invalid_argument("--exposure requires manual or auto");
            });

        addValueOption(registry, owner, "--auto-exposure-settings",
            "HMIN,HMAX,PLOW,PHIGH,EVMIN,EVMAX,UP,DOWN,CENTRE",
            "Auto-exposure tuning for evidence runs: histogram EV100 range, percentiles, EV100 limits, EV/s speeds, centre weight",
            "--auto-exposure-settings requires nine comma-separated numbers",
            [&c](std::string_view value) {
                constexpr const char* message =
                    "--auto-exposure-settings requires nine comma-separated numbers";
                const std::array<float, 9> v = parseNumberList<9>(value, message);
                const AutoExposureSettings settings{ v[0], v[1], v[2], v[3], v[4], v[5],
                    v[6], v[7], v[8] };
                if (settings.histogramMinEv100 >= settings.histogramMaxEv100 ||
                    settings.lowPercentile < 0.0f ||
                    settings.lowPercentile >= settings.highPercentile ||
                    settings.highPercentile > 1.0f ||
                    settings.minimumEv100 > settings.maximumEv100 ||
                    settings.speedUpEvPerSecond < 0.0f ||
                    settings.speedDownEvPerSecond < 0.0f ||
                    settings.centreWeight < 0.0f || settings.centreWeight > 1.0f)
                    throw std::invalid_argument(message);
                c.autoExposureSettings = settings;
            });

        addValueOption(registry, owner, "--bloom", "off|on",
            "Bloom: energy-conserving scatter of the resolved colour (default on)",
            "--bloom requires off or on",
            [&c](std::string_view value) {
                if (value == "on") c.bloom.enabled = true;
                else if (value == "off") c.bloom.enabled = false;
                else throw std::invalid_argument("--bloom requires off or on");
            });

        // M9c C7.
        addValueOption(registry, owner, "--motion-blur", "off|on",
            "Motion blur from the per-pixel velocity and the shutter (default off)",
            "--motion-blur requires off or on",
            [&c](std::string_view value) {
                if (value == "on") c.motionBlur.enabled = true;
                else if (value == "off") c.motionBlur.enabled = false;
                else throw std::invalid_argument("--motion-blur requires off or on");
            });
        addValueOption(registry, owner, "--motion-blur-settings",
            "STRENGTH,SHUTTER_ANGLE,MAX_RADIUS,SAMPLES",
            "Motion blur tuning: strength 0-2, shutter angle 0-360 degrees (without a physical camera), maximum blur radius 8-128 px, 4-64 samples",
            "--motion-blur-settings requires four comma-separated numbers",
            [&c](std::string_view value) {
                constexpr const char* message =
                    "--motion-blur-settings requires four comma-separated numbers";
                const std::array<float, 4> v = parseNumberList<4>(value, message);
                if (v[0] < 0.0f || v[0] > 2.0f || v[1] < 0.0f || v[1] > 360.0f ||
                    v[2] < 8.0f || v[2] > 128.0f || v[2] != std::floor(v[2]) ||
                    v[3] < 4.0f || v[3] > 64.0f || v[3] != std::floor(v[3]))
                    throw std::invalid_argument(message);
                c.motionBlur.strength = v[0];
                c.motionBlur.shutterAngleDegrees = v[1];
                c.motionBlur.maxRadiusPixels = static_cast<uint32_t>(v[2]);
                c.motionBlur.samples = static_cast<uint32_t>(v[3]);
            });

        // M9c C7c.
        addValueOption(registry, owner, "--motion-blur-quality", "full|optimized",
            "Motion blur reconstruction: optimized (default; a plain average where the neighbourhood moves as one, taps by blur length) or full everywhere",
            "--motion-blur-quality requires full or optimized",
            [&c](std::string_view value) {
                if (value == "full") c.motionBlur.quality = MotionBlurQuality::Full;
                else if (value == "optimized") c.motionBlur.quality = MotionBlurQuality::Optimized;
                else throw std::invalid_argument(
                    "--motion-blur-quality requires full or optimized");
            });
        // M9c C7b (D-C7a).
        addValueOption(registry, owner, "--motion-blur-order", "after-taa|before-taa",
            "Where motion blur runs: on the TAA-resolved colour (default) or on the scene colour before the TAA resolve (TAA integrates its noise; no effect without TAA)",
            "--motion-blur-order requires after-taa or before-taa",
            [&c](std::string_view value) {
                if (value == "after-taa") c.motionBlur.beforeTemporalAa = false;
                else if (value == "before-taa") c.motionBlur.beforeTemporalAa = true;
                else throw std::invalid_argument(
                    "--motion-blur-order requires after-taa or before-taa");
            });

        // M9c C8.
        addValueOption(registry, owner, "--depth-of-field", "off|on",
            "Depth of field through a camera whose true settings drive it (default off)",
            "--depth-of-field requires off or on",
            [&c](std::string_view value) {
                if (value == "on") c.depthOfField.enabled = true;
                else if (value == "off") c.depthOfField.enabled = false;
                else throw std::invalid_argument("--depth-of-field requires off or on");
            });
        addValueOption(registry, owner, "--depth-of-field-settings", "STRENGTH,MAX_RADIUS,RINGS",
            "Depth of field tuning: strength 0-2 (scales the circle of confusion), maximum blur radius 8-128 px, 2-16 gather rings",
            "--depth-of-field-settings requires three comma-separated numbers",
            [&c](std::string_view value) {
                constexpr const char* message =
                    "--depth-of-field-settings requires three comma-separated numbers";
                const std::array<float, 3> v = parseNumberList<3>(value, message);
                if (v[0] < 0.0f || v[0] > 2.0f ||
                    v[1] < 8.0f || v[1] > 128.0f || v[1] != std::floor(v[1]) ||
                    v[2] < 2.0f || v[2] > 16.0f || v[2] != std::floor(v[2]))
                    throw std::invalid_argument(message);
                c.depthOfField.strength = v[0];
                c.depthOfField.maxRadiusPixels = static_cast<uint32_t>(v[1]);
                c.depthOfField.rings = static_cast<uint32_t>(v[2]);
            });

        // M9c C8b (D-C8a).
        addValueOption(registry, owner, "--depth-of-field-order", "after-taa|before-taa",
            "Where depth of field runs: on the scene colour before the TAA resolve (default; TAA integrates its noise and keeps highlight energy) or on the TAA-resolved colour (no effect without TAA)",
            "--depth-of-field-order requires after-taa or before-taa",
            [&c](std::string_view value) {
                if (value == "after-taa") c.depthOfField.beforeTemporalAa = false;
                else if (value == "before-taa") c.depthOfField.beforeTemporalAa = true;
                else throw std::invalid_argument(
                    "--depth-of-field-order requires after-taa or before-taa");
            });

        // M9c C8c.
        addValueOption(registry, owner, "--depth-of-field-quality", "full|optimized",
            "Depth of field gather: optimized (default; strongly defocused pixels gathered at half resolution and upsampled by circle of confusion) or full resolution everywhere",
            "--depth-of-field-quality requires full or optimized",
            [&c](std::string_view value) {
                if (value == "full") c.depthOfField.quality = DepthOfFieldQuality::Full;
                else if (value == "optimized") c.depthOfField.quality = DepthOfFieldQuality::Optimized;
                else throw std::invalid_argument(
                    "--depth-of-field-quality requires full or optimized");
            });

        // M9c C9: lens effects (each off by default).
        addValueOption(registry, owner, "--lens-vignette", "off|INTENSITY,FALLOFF,ROUNDNESS",
            "Stylistic vignette: stops of darkening at the corner 0-4, radial falloff 0.5-8, roundness 0-1 (0 follows the frame's aspect); default off",
            "--lens-vignette requires off or three comma-separated numbers",
            [&c](std::string_view value) {
                constexpr const char* message =
                    "--lens-vignette requires off or three comma-separated numbers";
                if (value == "off") { c.lensEffects.vignette = false; return; }
                const std::array<float, 3> v = parseNumberList<3>(value, message);
                if (v[0] < 0.0f || v[0] > 4.0f || v[1] < 0.5f || v[1] > 8.0f ||
                    v[2] < 0.0f || v[2] > 1.0f)
                    throw std::invalid_argument(message);
                c.lensEffects.vignette = true;
                c.lensEffects.vignetteIntensity = v[0];
                c.lensEffects.vignetteFalloff = v[1];
                c.lensEffects.vignetteRoundness = v[2];
            });
        addValueOption(registry, owner, "--lens-chromatic-aberration", "off|STRENGTH,SAMPLES",
            "Lateral chromatic aberration: strength 0-2 (1 = the spectrum's ends 0.6% of the half-diagonal apart at the corner), 3-16 spectral samples; default off",
            "--lens-chromatic-aberration requires off or two comma-separated numbers",
            [&c](std::string_view value) {
                constexpr const char* message =
                    "--lens-chromatic-aberration requires off or two comma-separated numbers";
                if (value == "off") { c.lensEffects.chromaticAberration = false; return; }
                const std::array<float, 2> v = parseNumberList<2>(value, message);
                if (v[0] < 0.0f || v[0] > 2.0f || v[1] < 3.0f || v[1] > 16.0f ||
                    v[1] != std::floor(v[1]))
                    throw std::invalid_argument(message);
                c.lensEffects.chromaticAberration = true;
                c.lensEffects.chromaticAberrationStrength = v[0];
                c.lensEffects.chromaticAberrationSamples = static_cast<uint32_t>(v[1]);
            });
        addValueOption(registry, owner, "--lens-grain", "off|INTENSITY,SIZE,COLOUR,RESPONSE",
            "Film grain: intensity 0-1 (x 0.5 stops), size 0.5-8 px at 1080 lines, colour 0-1 (0 monochrome), highlight response 0-2; default off",
            "--lens-grain requires off or four comma-separated numbers",
            [&c](std::string_view value) {
                constexpr const char* message =
                    "--lens-grain requires off or four comma-separated numbers";
                if (value == "off") { c.lensEffects.filmGrain = false; return; }
                const std::array<float, 4> v = parseNumberList<4>(value, message);
                if (v[0] < 0.0f || v[0] > 1.0f || v[1] < 0.5f || v[1] > 8.0f ||
                    v[2] < 0.0f || v[2] > 1.0f || v[3] < 0.0f || v[3] > 2.0f)
                    throw std::invalid_argument(message);
                c.lensEffects.filmGrain = true;
                c.lensEffects.grainIntensity = v[0];
                c.lensEffects.grainSize = v[1];
                c.lensEffects.grainColour = v[2];
                c.lensEffects.grainResponse = v[3];
            });

        // M9c C9b.
        addValueOption(registry, owner, "--lens-flare",
            "off|INTENSITY,THRESHOLD,GHOSTS,GHOST_SIZE,STARBURST,LENGTH,BLADES,ROTATION",
            "Lens flare from the bloom chain: intensity 0-4, threshold 0-64 (exposed units; 0: all light), 0-8 ghosts, ghost size 0.25-4, starburst 0-4, starburst length 0.25-4, and the aperture's 0-16 blades and rotation in degrees when the camera's true settings are off; default off",
            "--lens-flare requires off or eight comma-separated numbers",
            [&c](std::string_view value) {
                constexpr const char* message =
                    "--lens-flare requires off or eight comma-separated numbers";
                if (value == "off") { c.lensEffects.flare = false; return; }
                const std::array<float, 8> v = parseNumberList<8>(value, message);
                if (v[0] < 0.0f || v[0] > 4.0f || v[1] < 0.0f || v[1] > 64.0f ||
                    v[2] < 0.0f || v[2] > 8.0f || v[2] != std::floor(v[2]) ||
                    v[3] < 0.25f || v[3] > 4.0f || v[4] < 0.0f || v[4] > 4.0f ||
                    v[5] < 0.25f || v[5] > 4.0f ||
                    v[6] < 0.0f || v[6] > 16.0f || v[6] != std::floor(v[6]))
                    throw std::invalid_argument(message);
                c.lensEffects.flare = true;
                c.lensEffects.flareIntensity = v[0];
                c.lensEffects.flareThreshold = v[1];
                c.lensEffects.flareGhosts = static_cast<uint32_t>(v[2]);
                c.lensEffects.flareGhostSize = v[3];
                c.lensEffects.flareStarburst = v[4];
                c.lensEffects.flareStarburstLength = v[5];
                c.lensEffects.flareBlades = static_cast<int32_t>(v[6]);
                c.lensEffects.flareBladeRotationDegrees = v[7];
            });

        addValueOption(registry, owner, "--texture-anisotropy", "1|2|4|8|16",
            "Anisotropic filtering of material textures, clamped to the device (default 16; measurement tools pin 1)",
            "--texture-anisotropy requires 1, 2, 4, 8 or 16",
            [&c](std::string_view value) {
                uint32_t level = 0;
                const auto [end, error] =
                    std::from_chars(value.data(), value.data() + value.size(), level);
                if (error != std::errc{} || end != value.data() + value.size() ||
                    !validTextureAnisotropy(level))
                    throw std::invalid_argument("--texture-anisotropy requires 1, 2, 4, 8 or 16");
                c.textureAnisotropy = level;
            });

        addValueOption(registry, owner, "--bloom-settings", "INTENSITY,THRESHOLD,KNEE,LEVELS,KARIS",
            "Bloom tuning for evidence runs: scatter 0-1, scene-linear threshold and knee (0: none), 1-8 levels, Karis prefilter 0 off|1 on|2 auto (off with TAA)",
            "--bloom-settings requires five comma-separated numbers",
            [&c](std::string_view value) {
                constexpr const char* message =
                    "--bloom-settings requires five comma-separated numbers";
                const std::array<float, 5> v = parseNumberList<5>(value, message);
                if (v[0] < 0.0f || v[0] > 1.0f || v[1] < 0.0f || v[2] < 0.0f ||
                    v[3] < 1.0f || v[3] > 8.0f || v[3] != std::floor(v[3]) ||
                    (v[4] != 0.0f && v[4] != 1.0f && v[4] != 2.0f))
                    throw std::invalid_argument(message);
                c.bloom.intensity = v[0];
                c.bloom.threshold = v[1];
                c.bloom.knee = v[2];
                c.bloom.levels = static_cast<uint32_t>(v[3]);
                c.bloom.karis = v[4] == 2.0f ? BloomKarisMode::Auto
                    : v[4] == 1.0f ? BloomKarisMode::On : BloomKarisMode::Off;
            });

        addValueOption(registry, owner, "--temporal-jitter", "on|off",
            "Sub-pixel raster jitter (default: on with TAA, off otherwise)",
            "--temporal-jitter requires on or off",
            [&c](std::string_view value) {
                if (value == "on") c.temporalJitter = true;
                else if (value == "off") c.temporalJitter = false;
                else throw std::invalid_argument("--temporal-jitter requires on or off");
            });

        addValueOption(registry, owner, "--temporal-jitter-sequence", "N",
            "Jitter phases before the sequence repeats, 1-4096 (default 8)",
            "--temporal-jitter-sequence requires a phase count from 1 to 4096",
            [&c](std::string_view value) {
                uint32_t parsed = 0;
                const auto [end, error] = std::from_chars(value.data(),
                    value.data() + value.size(), parsed);
                if (error != std::errc{} || end != value.data() + value.size() ||
                    parsed == 0 || parsed > 4096)
                    throw std::invalid_argument(
                        "--temporal-jitter-sequence requires a phase count from 1 to 4096");
                c.temporalJitterSequenceLength = parsed;
            });

        addValueOption(registry, owner, "--upload-queue", "auto|graphics|legacy-blocking",
            "Upload queue: transfer queue + timelines, graphics only, or pre-R4d blocking",
            "--upload-queue requires auto, graphics or legacy-blocking",
            [&c](std::string_view value) {
                if (value == "auto") c.uploadQueue = UploadQueueMode::Auto;
                else if (value == "graphics") c.uploadQueue = UploadQueueMode::Graphics;
                else if (value == "legacy-blocking")
                    c.uploadQueue = UploadQueueMode::LegacyBlocking;
                else throw std::invalid_argument(
                    "--upload-queue requires auto, graphics or legacy-blocking");
            });

        addValueOption(registry, owner, "--gpu-crash-checkpoints", "on|off",
            "Per-pass GPU breadcrumbs for device-loss reports (default on)",
            "--gpu-crash-checkpoints requires on or off",
            [&c](std::string_view value) {
                if (value == "on") c.gpuCrashCheckpoints = true;
                else if (value == "off") c.gpuCrashCheckpoints = false;
                else throw std::invalid_argument("--gpu-crash-checkpoints requires on or off");
            });

        registry.addValidator(std::string(owner), [&c] {
            if (c.outputTransport != Color::OutputTransport::SdrSrgb &&
                !Color::bakesToOutputLut(c.outputOperator)) {
                throw std::invalid_argument(
                    "HDR output transports require a baked output operator (not legacy or identity)");
            }
        }, kValidateHdrOperator);
        registry.addValidator(std::string(owner), [&c] {
            if (c.peakNits < c.paperWhiteNits) {
                throw std::invalid_argument(
                    "--peak-nits must be greater than or equal to --paper-white-nits");
            }
        }, kValidateNitsOrdering);
    }

} // namespace Iridium::AppCli
