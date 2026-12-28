#include "renderer/rhi/CompactVertex.h"

#include <cmath>
#include <iostream>
#include <random>

namespace {
    using namespace Iridium;

    #define CHECK(condition) do { if (!(condition)) { \
        std::cerr << "check failed: " #condition " at line " << __LINE__ << '\n'; \
        return false; } } while (false)

    glm::vec3 randomDirection(std::mt19937& generator) {
        std::normal_distribution<float> normal(0.0f, 1.0f);
        return glm::normalize(glm::vec3(normal(generator), normal(generator),
            normal(generator)));
    }

    bool positionAndUv0AreExact() {
        Vertex vertex{};
        vertex.pos = { 12345.678f, -0.000123f, 9.5e7f };
        vertex.uv0 = { 173.25f, -4096.125f };
        vertex.normal = { 0.0f, 1.0f, 0.0f };
        vertex.tangent = { 1.0f, 0.0f, 0.0f, 1.0f };
        const Vertex decoded = decodeCompactVertex(encodeCompactVertex(vertex));
        CHECK(decoded.pos == vertex.pos);
        CHECK(decoded.uv0 == vertex.uv0);
        return true;
    }

    bool directionsStayWithinTolerance() {
        std::mt19937 generator(8u);
        float worstNormal = 0.0f;
        float worstTangent = 0.0f;
        for (uint32_t sample = 0; sample < 100'000u; ++sample) {
            Vertex vertex{};
            vertex.normal = randomDirection(generator);
            vertex.tangent = glm::vec4(randomDirection(generator),
                (sample & 1u) != 0u ? -1.0f : 1.0f);
            const Vertex decoded = decodeCompactVertex(encodeCompactVertex(vertex));
            // The angle between unit vectors, from the cross product (the
            // arc cosine has no precision this close to zero).
            worstNormal = (std::max)(worstNormal,
                glm::length(glm::cross(decoded.normal, vertex.normal)));
            worstTangent = (std::max)(worstTangent, glm::length(glm::cross(
                glm::vec3(decoded.tangent), glm::vec3(vertex.tangent))));
            CHECK(decoded.tangent.w == vertex.tangent.w);
        }
        // Octahedral at 16 bits: under a hundredth of a degree (1.7e-4
        // radians); the tangent's second coordinate has 15 bits.
        std::cout << "worst normal " << worstNormal << " rad, worst tangent "
            << worstTangent << " rad\n";
        CHECK(worstNormal < 1.0e-4f);
        CHECK(worstTangent < 2.0e-4f);
        return true;
    }

    bool axesAndDegenerateDirections() {
        for (const glm::vec3 axis : { glm::vec3(1, 0, 0), glm::vec3(-1, 0, 0),
                glm::vec3(0, 1, 0), glm::vec3(0, -1, 0), glm::vec3(0, 0, 1),
                glm::vec3(0, 0, -1) }) {
            Vertex vertex{};
            vertex.normal = axis;
            vertex.tangent = glm::vec4(axis, 1.0f);
            const Vertex decoded = decodeCompactVertex(encodeCompactVertex(vertex));
            CHECK(glm::dot(decoded.normal, axis) > 0.999999f);
            CHECK(glm::dot(glm::vec3(decoded.tangent), axis) > 0.999999f);
        }
        // A missing normal or tangent decodes to +Z, and a zero handedness to +1.
        Vertex empty{};
        empty.normal = glm::vec3(0.0f);
        empty.tangent = glm::vec4(0.0f);
        const Vertex decoded = decodeCompactVertex(encodeCompactVertex(empty));
        CHECK(decoded.normal == glm::vec3(0.0f, 0.0f, 1.0f));
        CHECK(decoded.tangent.w == 1.0f);
        return true;
    }

    bool colourAndUv1Quantize() {
        Vertex vertex{};
        vertex.normal = { 0.0f, 0.0f, 1.0f };
        vertex.tangent = { 1.0f, 0.0f, 0.0f, 1.0f };
        vertex.color = { 0.25f, 1.0f, 0.0f, 2.0f };   // alpha clamps to 1
        vertex.uv1 = { 0.3337f, 0.9991f };
        const Vertex decoded = decodeCompactVertex(encodeCompactVertex(vertex));
        CHECK(std::abs(decoded.color.r - 0.25f) <= 0.5f / 255.0f);
        CHECK(decoded.color.g == 1.0f && decoded.color.b == 0.0f && decoded.color.a == 1.0f);
        CHECK(std::abs(decoded.uv1.x - vertex.uv1.x) < 2.5e-4f);
        CHECK(std::abs(decoded.uv1.y - vertex.uv1.y) < 2.5e-4f);
        return true;
    }
}

int main() {
    struct Test { const char* name; bool (*run)(); };
    const Test tests[]{
        { "position and uv0 are exact", positionAndUv0AreExact },
        { "directions stay within tolerance", directionsStayWithinTolerance },
        { "axes and degenerate directions", axesAndDegenerateDirections },
        { "colour and uv1 quantize", colourAndUv1Quantize },
    };
    size_t passed = 0;
    for (const Test& test : tests) {
        if (!test.run()) {
            std::cerr << "[FAIL] " << test.name << '\n';
            return 1;
        }
        std::cout << "[PASS] " << test.name << '\n';
        ++passed;
    }
    std::cout << passed << '/' << std::size(tests) << " tests passed\n";
    return 0;
}
