// Shared helpers of the glTF model importer translation units (M7.9.1c.3).
#include "assets/model/GltfImporterInternal.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Iridium::gltf_import {

    namespace {

        constexpr uint32_t kGlbMagic = 0x46546c67;
        constexpr uint32_t kGlbJsonChunk = 0x4e4f534a;

        uint32_t readLe32(std::span<const std::byte> bytes, size_t offset) {
            if (offset > bytes.size() || 4 > bytes.size() - offset) {
                throw std::runtime_error("GLB header is truncated.");
            }
            return static_cast<uint32_t>(
                std::to_integer<uint8_t>(bytes[offset])) |
                (static_cast<uint32_t>(
                    std::to_integer<uint8_t>(bytes[offset + 1])) << 8) |
                (static_cast<uint32_t>(
                    std::to_integer<uint8_t>(bytes[offset + 2])) << 16) |
                (static_cast<uint32_t>(
                    std::to_integer<uint8_t>(bytes[offset + 3])) << 24);
        }

    } // namespace

    void addDiagnostic(std::vector<CookDiagnostic>& diagnostics,
        CookDiagnosticSeverity severity, std::string code,
        std::string field, std::string message) {
        diagnostics.push_back({
            .severity = severity,
            .code = std::move(code),
            .field = std::move(field),
            .message = std::move(message),
        });
    }

    void addError(std::vector<CookDiagnostic>& diagnostics,
        std::string code, std::string field, std::string message) {
        addDiagnostic(diagnostics, CookDiagnosticSeverity::Error,
            std::move(code), std::move(field), std::move(message));
    }

    std::string hexEncode(std::span<const std::byte> bytes) {
        constexpr std::string_view digits = "0123456789abcdef";
        std::string result;
        result.resize(bytes.size() * 2);
        for (size_t index = 0; index < bytes.size(); ++index) {
            const uint8_t value =
                std::to_integer<uint8_t>(bytes[index]);
            result[index * 2] = digits[value >> 4];
            result[index * 2 + 1] = digits[value & 0x0f];
        }
        return result;
    }

    nlohmann::json sourceJson(
        std::span<const std::byte> bytes,
        std::stop_token stopToken) {
        const nlohmann::json::parser_callback_t
            callback =
                [stopToken](
                    int,
                    nlohmann::json::parse_event_t,
                    nlohmann::json&) {
                    if (stopToken.stop_requested()) {
                        throw std::runtime_error(
                            "Asset import cancelled.");
                    }
                    return true;
                };
        if (bytes.size() >= 4 && readLe32(bytes, 0) == kGlbMagic) {
            if (bytes.size() < 20 || readLe32(bytes, 16) != kGlbJsonChunk) {
                throw std::runtime_error(
                    "GLB does not begin with a JSON chunk.");
            }
            const uint32_t length = readLe32(bytes, 12);
            if (20ull + length > bytes.size()) {
                throw std::runtime_error("GLB JSON chunk is truncated.");
            }
            return nlohmann::json::parse(
                reinterpret_cast<const char*>(bytes.data() + 20),
                reinterpret_cast<const char*>(bytes.data() + 20 + length),
                callback);
        }
        return nlohmann::json::parse(
            reinterpret_cast<const char*>(bytes.data()),
            reinterpret_cast<const char*>(bytes.data() + bytes.size()),
            callback);
    }

    bool finite(const WorkingVertex& vertex) {
        const auto finiteValue = [](float value) {
            return std::isfinite(value);
        };
        return std::ranges::all_of(
                std::span<const float>(&vertex.pos.x, 3), finiteValue) &&
            std::ranges::all_of(
                std::span<const float>(&vertex.color.x, 4), finiteValue) &&
            std::ranges::all_of(
                std::span<const float>(&vertex.normal.x, 3), finiteValue) &&
            std::ranges::all_of(
                std::span<const float>(&vertex.uv0.x, 2), finiteValue) &&
            std::ranges::all_of(
                std::span<const float>(&vertex.tangent.x, 4), finiteValue) &&
            std::ranges::all_of(
                std::span<const float>(&vertex.uv1.x, 2), finiteValue);
    }

    ModelCoverage sourceCoverage(SourceAlphaMode value) {
        switch (value) {
        case SourceAlphaMode::Opaque: return ModelCoverage::Opaque;
        case SourceAlphaMode::Mask: return ModelCoverage::Masked;
        case SourceAlphaMode::Blend: return ModelCoverage::Transparent;
        }
        return ModelCoverage::Opaque;
    }

    void reportCookProgress(
        const AssetCookContext& context,
        std::string stage,
        uint64_t completed,
        uint64_t total,
        std::string detail) noexcept {
        if (!context.progress) return;
        try {
            context.progress({
                .stage = std::move(stage),
                .completed = completed,
                .total = total,
                .detail = std::move(detail),
            });
        }
        catch (...) {
            // Diagnostics must never alter deterministic cook behavior.
        }
    }

} // namespace Iridium::gltf_import
