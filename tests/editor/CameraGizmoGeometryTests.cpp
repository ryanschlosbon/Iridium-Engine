// M9c C1e: camera gizmo geometry (frustum from the lens, focus range, aperture).
#include "editor/CameraGizmoGeometry.h"
#include "scene/components/CameraComponent.h"

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <cmath>
#include <iostream>
#include <numbers>

namespace {

#define CHECK(value) do { if (!(value)) { std::cerr << "check failed at " \
    << __LINE__ << ": " #value "\n"; return false; } } while (false)

    [[nodiscard]] bool near(float a, float b, float tolerance) {
        return std::abs(a - b) <= tolerance;
    }

    bool thinLensLimits() {
        // 50 mm f/2.8 on 36x24 (c = 43.27 / 1500 = 0.02884 mm), focused at 5 m:
        // H = 50^2 / (2.8 * 0.02884) + 50 = 31007 mm; near = 5 (H - f) / (H + s - 2f)
        // = 4.311 m; far = 5 (H - f) / (H - s) = 5.952 m.
        float nearLimit = 0.0f, farLimit = 0.0f;
        Iridium::thinLensFocusLimits(50.0f, 2.8f, 36.0f, 24.0f, 5.0f, nearLimit, farLimit);
        CHECK(near(nearLimit, 4.311f, 0.005f));
        CHECK(near(farLimit, 5.952f, 0.005f));
        // At or beyond the hyperfocal distance the far limit is infinite and the near
        // limit approaches H / 2.
        Iridium::thinLensFocusLimits(50.0f, 2.8f, 36.0f, 24.0f, 40.0f, nearLimit, farLimit);
        CHECK(std::isinf(farLimit));
        CHECK(nearLimit > 15.0f && nearLimit < 31.0f);
        // Stopping down widens the in-focus range.
        float nearStopped = 0.0f, farStopped = 0.0f;
        Iridium::thinLensFocusLimits(50.0f, 11.0f, 36.0f, 24.0f, 5.0f, nearStopped, farStopped);
        CHECK(nearStopped < 4.311f && farStopped > 5.952f);
        return true;
    }

    bool apertureShape() {
        constexpr float Pi = std::numbers::pi_v<float>;
        CHECK(Iridium::apertureRadius(0, 0.0f, 0.0f, 1.234f) == 1.0f);   // circular
        // Six blades: vertices on the circle, edge midpoints at cos(30 degrees).
        CHECK(near(Iridium::apertureRadius(6, 0.0f, 0.0f, 0.0f), 1.0f, 1.0e-5f));
        CHECK(near(Iridium::apertureRadius(6, 0.0f, 0.0f, Pi / 6.0f),
            std::cos(Pi / 6.0f), 1.0e-5f));
        // Rotation moves the vertices; full curvature is a circle.
        CHECK(near(Iridium::apertureRadius(6, 0.0f, Pi / 6.0f, Pi / 6.0f), 1.0f, 1.0e-5f));
        CHECK(near(Iridium::apertureRadius(6, 1.0f, 0.0f, Pi / 6.0f), 1.0f, 1.0e-5f));
        CHECK(near(Iridium::apertureRadius(6, 0.5f, 0.0f, Pi / 6.0f),
            0.5f * (1.0f + std::cos(Pi / 6.0f)), 1.0e-5f));
        return true;
    }

    bool frustumFollowsLens() {
        Iridium::CameraComponent wide{};
        wide.focalLengthMm = 18.0f;
        Iridium::CameraComponent tele = wide;
        tele.focalLengthMm = 200.0f;
        tele.farMeters = 20.0f;
        Iridium::CameraGizmoGeometry a{}, b{};
        const glm::mat4 world = glm::translate(glm::mat4(1.0f), glm::vec3(0, 1, 0));
        CHECK(Iridium::cameraGizmoGeometry(wide, world, 2.0f, 0.5f, 30.0f, a));
        CHECK(Iridium::cameraGizmoGeometry(tele, world, 2.0f, 0.5f, 30.0f, b));
        // Looks down -Z with +Y up.
        CHECK(near(a.forward.z, -1.0f, 1.0e-6f) && near(a.up.y, 1.0f, 1.0e-6f));
        // Rectangle aspect is the render aspect.
        const float width = glm::length(a.body[1] - a.body[0]);
        const float height = glm::length(a.body[1] - a.body[2]);
        CHECK(near(width / height, 2.0f, 1.0e-4f));
        // A long lens is narrower: height at 0.5 m is 0.5 * 24 / f.
        CHECK(near(height, 24.0f / 18.0f * 0.5f, 1.0e-4f));
        CHECK(near(glm::length(b.body[1] - b.body[2]), 24.0f / 200.0f * 0.5f, 1.0e-5f));
        // The extent is capped for a far plane beyond the cap and is the far plane
        // when it is close enough.
        CHECK(!a.extentIsFarPlane && near(a.extentDistance, 30.0f, 1.0e-6f));
        CHECK(b.extentIsFarPlane && near(b.extentDistance, 20.0f, 1.0e-6f));
        // Focus planes only with the true settings on.
        CHECK(!a.physical);
        wide.physicalEnabled = true;
        wide.focusDistanceMeters = 3.0f;
        CHECK(Iridium::cameraGizmoGeometry(wide, world, 2.0f, 0.5f, 30.0f, a));
        const glm::vec3 focusCentre = 0.25f * (a.focusPlane[0] + a.focusPlane[1] +
            a.focusPlane[2] + a.focusPlane[3]);
        CHECK(near(glm::length(focusCentre - a.position), 3.0f, 1.0e-4f));
        CHECK(a.nearFocusLimit < 3.0f && a.farFocusLimit > 3.0f);
        CHECK(!Iridium::cameraGizmoGeometry(wide, glm::mat4(0.0f), 2.0f, 0.5f, 30.0f, a));
        return true;
    }

} // namespace

int main() {
    const std::array tests{
        std::pair{ "thin lens limits", thinLensLimits },
        std::pair{ "aperture shape", apertureShape },
        std::pair{ "frustum follows lens", frustumFollowsLens },
    };
    for (const auto& [name, run] : tests) {
        if (!run()) { std::cerr << "[FAIL] " << name << '\n'; return 1; }
        std::cout << "[PASS] " << name << '\n';
    }
    return 0;
}
