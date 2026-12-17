#include "renderer/color/ColorLut.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <utility>

namespace Iridium::Color {

    namespace {

        [[nodiscard]] std::string_view trim(std::string_view s) noexcept {
            while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
            while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
                s.remove_suffix(1);
            return s;
        }

        // Splits on spaces/tabs into at most `count` floats; false if the count differs.
        bool readFloats(std::string_view s, float* out, int count) noexcept {
            int read = 0;
            while (true) {
                s = trim(s);
                if (s.empty()) break;
                size_t end = 0;
                while (end < s.size() && s[end] != ' ' && s[end] != '\t') ++end;
                if (read == count) return false;
                const std::string_view token = s.substr(0, end);
                const auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(),
                    out[read]);
                if (ec != std::errc{} || ptr != token.data() + token.size() ||
                    !std::isfinite(out[read]))
                    return false;
                ++read;
                s.remove_prefix(end);
            }
            return read == count;
        }

        bool readUnsigned(std::string_view s, uint32_t& out) noexcept {
            s = trim(s);
            const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
            return ec == std::errc{} && ptr == s.data() + s.size();
        }

        [[nodiscard]] float sample1D(const std::vector<glm::vec3>& table, int channel,
            float t) noexcept {
            const float x = std::clamp(t, 0.0f, 1.0f) * static_cast<float>(table.size() - 1);
            const size_t i = std::min(static_cast<size_t>(x), table.size() - 2);
            const float f = x - static_cast<float>(i);
            return table[i][channel] + (table[i + 1][channel] - table[i][channel]) * f;
        }

    } // namespace

    bool ColorLut::valid() const noexcept {
        return size >= 2 && size <= MaxStoredSize &&
            nodes.size() == static_cast<size_t>(size) * size * size &&
            glm::all(glm::lessThan(domainMin, domainMax));
    }

    glm::vec3 ColorLut::sample(glm::vec3 value) const noexcept {
        const float scale = static_cast<float>(size - 1);
        const glm::vec3 p = glm::clamp((value - domainMin) / (domainMax - domainMin),
            glm::vec3(0.0f), glm::vec3(1.0f)) * scale;
        const glm::uvec3 base = glm::min(glm::uvec3(p), glm::uvec3(size - 2));
        const glm::vec3 f = p - glm::vec3(base);
        const auto at = [&](uint32_t dr, uint32_t dg, uint32_t db) -> const glm::vec3& {
            return node(base.x + dr, base.y + dg, base.z + db);
        };
        const glm::vec3& c000 = at(0, 0, 0);
        const glm::vec3& c111 = at(1, 1, 1);
        // The tetrahedron of the unit cube containing f (ordering of its components).
        if (f.x >= f.y) {
            if (f.y >= f.z)   // r >= g >= b
                return c000 + f.x * (at(1, 0, 0) - c000) + f.y * (at(1, 1, 0) - at(1, 0, 0)) +
                    f.z * (c111 - at(1, 1, 0));
            if (f.x >= f.z)   // r >= b > g
                return c000 + f.x * (at(1, 0, 0) - c000) + f.z * (at(1, 0, 1) - at(1, 0, 0)) +
                    f.y * (c111 - at(1, 0, 1));
            // b > r >= g
            return c000 + f.z * (at(0, 0, 1) - c000) + f.x * (at(1, 0, 1) - at(0, 0, 1)) +
                f.y * (c111 - at(1, 0, 1));
        }
        if (f.z >= f.y)       // b >= g > r
            return c000 + f.z * (at(0, 0, 1) - c000) + f.y * (at(0, 1, 1) - at(0, 0, 1)) +
                f.x * (c111 - at(0, 1, 1));
        if (f.z >= f.x)       // g > b >= r
            return c000 + f.y * (at(0, 1, 0) - c000) + f.z * (at(0, 1, 1) - at(0, 1, 0)) +
                f.x * (c111 - at(0, 1, 1));
        // g > r > b
        return c000 + f.y * (at(0, 1, 0) - c000) + f.x * (at(1, 1, 0) - at(0, 1, 0)) +
            f.z * (c111 - at(1, 1, 0));
    }

    CubeLutParseResult parseCubeLut(std::string_view text) {
        CubeLutParseResult result;
        uint32_t size1D = 0, size3D = 0;
        glm::vec3 domainMin{ 0.0f }, domainMax{ 1.0f };
        bool domainGiven = false;
        float range1D[2] = { 0.0f, 1.0f };
        float range3D[2] = { 0.0f, 1.0f };
        bool range1DGiven = false, range3DGiven = false;
        std::vector<glm::vec3> data;
        size_t lineNumber = 0;
        const auto fail = [&](std::string message) {
            result.error = "line " + std::to_string(lineNumber) + ": " + std::move(message);
            return result;
        };
        size_t cursor = 0;
        if (text.starts_with("\xEF\xBB\xBF")) cursor = 3;
        while (cursor < text.size()) {
            const size_t end = std::min(text.find('\n', cursor), text.size());
            std::string_view line = text.substr(cursor, end - cursor);
            cursor = end + 1;
            ++lineNumber;
            if (const size_t hash = line.find('#'); hash != std::string_view::npos)
                line = line.substr(0, hash);
            line = trim(line);
            if (line.empty()) continue;
            const size_t space = line.find_first_of(" \t");
            const std::string_view keyword = line.substr(0, space);
            const std::string_view rest = space == std::string_view::npos
                ? std::string_view{} : line.substr(space);
            const bool isData = (keyword[0] >= '0' && keyword[0] <= '9') ||
                keyword[0] == '-' || keyword[0] == '+' || keyword[0] == '.';
            if (isData) {
                glm::vec3 v;
                if (!readFloats(line, &v.x, 3)) return fail("expected three finite numbers");
                data.push_back(v);
                continue;
            }
            if (!data.empty()) return fail("keyword after the table data");
            if (keyword == "TITLE") {
                const std::string_view t = trim(rest);
                result.title = std::string(t.size() >= 2 && t.front() == '"' && t.back() == '"'
                    ? t.substr(1, t.size() - 2) : t);
            } else if (keyword == "LUT_3D_SIZE") {
                if (!readUnsigned(rest, size3D) || size3D < 2 || size3D > 256)
                    return fail("LUT_3D_SIZE must be 2 to 256");
            } else if (keyword == "LUT_1D_SIZE") {
                if (!readUnsigned(rest, size1D) || size1D < 2 || size1D > 65536)
                    return fail("LUT_1D_SIZE must be 2 to 65536");
            } else if (keyword == "DOMAIN_MIN") {
                if (!readFloats(rest, &domainMin.x, 3)) return fail("DOMAIN_MIN needs three numbers");
                domainGiven = true;
            } else if (keyword == "DOMAIN_MAX") {
                if (!readFloats(rest, &domainMax.x, 3)) return fail("DOMAIN_MAX needs three numbers");
                domainGiven = true;
            } else if (keyword == "LUT_1D_INPUT_RANGE") {
                if (!readFloats(rest, range1D, 2)) return fail("LUT_1D_INPUT_RANGE needs two numbers");
                range1DGiven = true;
            } else if (keyword == "LUT_3D_INPUT_RANGE") {
                if (!readFloats(rest, range3D, 2)) return fail("LUT_3D_INPUT_RANGE needs two numbers");
                range3DGiven = true;
            } else {
                return fail("unknown keyword " + std::string(keyword));
            }
        }
        lineNumber = 0;
        if (size1D == 0 && size3D == 0) return fail("no LUT_3D_SIZE or LUT_1D_SIZE");
        const size_t count1D = size1D;
        const size_t count3D = static_cast<size_t>(size3D) * size3D * size3D;
        if (data.size() != count1D + count3D)
            return fail("expected " + std::to_string(count1D + count3D) + " table rows, found " +
                std::to_string(data.size()));
        if (range1DGiven && !(range1D[0] < range1D[1])) return fail("empty LUT_1D_INPUT_RANGE");
        if (range3DGiven && !(range3D[0] < range3D[1])) return fail("empty LUT_3D_INPUT_RANGE");
        if (!glm::all(glm::lessThan(domainMin, domainMax))) return fail("DOMAIN_MIN must be below DOMAIN_MAX");

        ColorLut source3D;
        if (size3D > 0) {
            source3D.size = size3D;
            source3D.nodes.assign(data.begin() + static_cast<std::ptrdiff_t>(count1D), data.end());
            if (range3DGiven) {
                source3D.domainMin = glm::vec3(range3D[0]);
                source3D.domainMax = glm::vec3(range3D[1]);
            } else if (domainGiven && size1D == 0) {
                source3D.domainMin = domainMin;
                source3D.domainMax = domainMax;
            }
        }
        if (size1D == 0 && size3D <= ColorLut::MaxStoredSize) {
            result.lut = std::move(source3D);
            return result;
        }
        // Evaluate the whole chain (1D shaper, then the 3D table) on a uniform grid.
        std::vector<glm::vec3> table1D(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(count1D));
        glm::vec3 min1D = domainMin, max1D = domainMax;
        if (range1DGiven) { min1D = glm::vec3(range1D[0]); max1D = glm::vec3(range1D[1]); }
        // A shaperless oversized 3D table resamples over its own domain.
        const glm::vec3 lo = size1D > 0 ? min1D : source3D.domainMin;
        const glm::vec3 hi = size1D > 0 ? max1D : source3D.domainMax;
        ColorLut out;
        out.size = ColorLut::ResampledSize;
        out.domainMin = lo;
        out.domainMax = hi;
        out.nodes.resize(static_cast<size_t>(out.size) * out.size * out.size);
        const float step = 1.0f / static_cast<float>(out.size - 1);
        for (uint32_t b = 0; b < out.size; ++b)
            for (uint32_t g = 0; g < out.size; ++g)
                for (uint32_t r = 0; r < out.size; ++r) {
                    const glm::vec3 t(r * step, g * step, b * step);
                    glm::vec3 v = lo + t * (hi - lo);
                    if (size1D > 0) {
                        for (int c = 0; c < 3; ++c) v[c] = sample1D(table1D, c, t[c]);
                    }
                    if (size3D > 0) v = source3D.sample(v);
                    out.nodes[(static_cast<size_t>(b) * out.size + g) * out.size + r] = v;
                }
        result.lut = std::move(out);
        result.resampled = true;
        return result;
    }

} // namespace Iridium::Color
