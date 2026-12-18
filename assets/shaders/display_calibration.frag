#version 450

// M9d D2c: display calibration patterns (renderer/rhi/DisplayCalibrationPattern.h).
//
// Replaces the output transform while the calibration screen is open. It draws a
// neutral test pattern in absolute nits, with no operator, exposure, grade or peak
// clamp in the way, so the screen shows exactly the luminance asked for:
//   - a background field,
//   - a centred patch covering a given fraction of the screen (same aspect as the
//     screen, so the fraction is exact),
//   - a plus-shaped symbol in the middle of the patch.
// The output convention is the output transform's: SDR writes linear light into the
// sRGB target (1.0 = SDR white); HDR writes nits / paper white, which the HDR path
// scales back. The pattern is neutral (D65), so one value serves both HDR encodings.

layout(location = 0) in vec2 fragTexCoord;
layout(location = 0) out vec4 outColor;

layout(push_constant) uniform CalibrationPushConstants {
    // x background nits, y patch nits, z symbol nits, w patch area as a fraction of
    // the screen (0 to 1).
    vec4 levels;
    // x transport (0 SDR, 1 scRGB, 2 HDR10), y paper white nits, z the nits SDR white
    // is taken as, w width / height.
    vec4 display;
} push;

void main() {
    float nits = push.levels.x;
    float halfExtent = 0.5 * sqrt(clamp(push.levels.w, 0.0, 1.0));
    vec2 fromCentre = fragTexCoord - vec2(0.5);
    if (halfExtent > 0.0 && abs(fromCentre.x) <= halfExtent && abs(fromCentre.y) <= halfExtent) {
        nits = push.levels.y;
        // Patch-local coordinates in [-1, 1], x stretched by the aspect so the bars of
        // the plus are equally thick in pixels.
        vec2 q = fromCentre / halfExtent * vec2(max(push.display.w, 1.0e-3), 1.0);
        const float barHalfThickness = 0.07;
        const float barHalfLength = 0.45;
        bool horizontal = abs(q.y) < barHalfThickness && abs(q.x) < barHalfLength;
        bool vertical = abs(q.x) < barHalfThickness && abs(q.y) < barHalfLength;
        if (horizontal || vertical) nits = push.levels.z;
    }
    nits = clamp(nits, 0.0, 10000.0);
    float value = push.display.x < 0.5
        ? clamp(nits / max(push.display.z, 1.0), 0.0, 1.0)
        : nits / max(push.display.y, 1.0);
    outColor = vec4(vec3(value), 1.0);
}
