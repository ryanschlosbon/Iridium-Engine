#!/usr/bin/env python3
"""M9c C2 (lane L-colorfix): generates the engine-authored colour-evaluation fixtures.

Writes, under assets/benchmarks/m9c/:
  * one glTF 2.0 file per colour fixture (embedded base64 buffer, no textures), each
    with a deterministic .iridium.meta sidecar;
  * color-manifest.v1.json, the benchmark manifest (composition scene factory, camera,
    content_files SHA-256s) plus, per fixture, a "color_evaluation" record: the manual
    exposure, the pixel layout of every patch at native 3840x2160 and its scene-linear
    expectation (see docs/milestones/M9c-camera-and-post.md, "Colour-evaluation set
    (C2)"). The engine's manifest loader ignores fixture keys it does not know.

Everything here is engine-authored: geometry and materials are computed by this script.
Standard library only. Output is byte-identical between runs: no wall-clock, randomness
or dictionary-order dependence, and vertex values are quantized to 1e-6 before float32
packing (as tools/m9/Generate-TemporalAssets.py does).

Radiance convention (read from the engine, src/material/MaterialCompiler.cpp and
assets/shaders/include/canonical_surface.glsl / canonical_gbuffer_outputs.glsl):
    scene-linear ACEScg = linearSrgbToAcesCg(emissiveFactor * emissiveStrength)
emissiveFactor is linear Rec.709/D65 in [0, 1] (the material compiler rejects values
outside it) and KHR_materials_emissive_strength multiplies it with no further scale:
emission is not passed through ADR-0007's photometricToSceneScale (1e-4), which applies
to punctual lights only. Read photometrically, one scene-linear unit is 1e4 cd/m^2 (the
same 1e-4 scale a light's lux or candela gets), so the stated nits below are
scene-linear / 1e-4. The output pass multiplies scene-linear by 2^EV (manual exposure,
assets/shaders/output.frag) before the operator; "exposed" values below include it.
Every fixture is unlit: no lights, a black constant environment (no ambient, no
specular reflection) and base colour 0, so every covered pixel's scene-linear value is
exactly its emission.

    python tools/m9c/Generate-ColorAssets.py          # write
    python tools/m9c/Generate-ColorAssets.py --check  # verify the tracked files
"""

import base64
import hashlib
import json
import math
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT_DIR = ROOT / "assets" / "benchmarks" / "m9c"
MANIFEST_NAME = "color-manifest.v1.json"
GENERATOR = "Iridium Engine M9c C2 deterministic colour fixture generator v1"

WIDTH, HEIGHT = 3840, 2160
FOV_DEGREES = 40.0
MID_GREY = 0.18


def sig(value, digits=7):
    """Round to `digits` significant digits (stable decimal text in the manifest)."""
    return float(f"{value:.{digits}g}") + 0.0


def q(value):
    return round(value, 6) + 0.0  # quantize; +0.0 folds -0.0


# --- Colour math (mirrors src/renderer/color/ColorScience.cpp, double precision) -----

def mat_vec(m, v):
    return [m[r][0] * v[0] + m[r][1] * v[1] + m[r][2] * v[2] for r in range(3)]


def mat_mul(a, b):
    return [[sum(a[r][k] * b[k][c] for k in range(3)) for c in range(3)] for r in range(3)]


def mat_inverse(m):
    c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1]
    c01 = m[1][2] * m[2][0] - m[1][0] * m[2][2]
    c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0]
    s = 1.0 / (m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02)
    return [
        [c00 * s, (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * s, (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * s],
        [c01 * s, (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * s, (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * s],
        [c02 * s, (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * s, (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * s],
    ]


def xy_to_xyz(x, y, luminance=1.0):
    scale = luminance / y
    return [x * scale, luminance, (1.0 - x - y) * scale]


def rgb_to_xyz_matrix(red, green, blue, white):
    r, g, b = xy_to_xyz(*red), xy_to_xyz(*green), xy_to_xyz(*blue)
    columns = [[r[0], g[0], b[0]], [r[1], g[1], b[1]], [r[2], g[2], b[2]]]
    scale = mat_vec(mat_inverse(columns), xy_to_xyz(*white))
    return [[columns[row][c] * scale[c] for c in range(3)] for row in range(3)]


D65 = (0.3127, 0.3290)
ACES_D60 = (0.32168, 0.33767)
REC709_TO_XYZ = rgb_to_xyz_matrix((0.64, 0.33), (0.30, 0.60), (0.15, 0.06), D65)
XYZ_TO_REC709 = mat_inverse(REC709_TO_XYZ)
REC709_LUMINANCE = REC709_TO_XYZ[1]
AP1_TO_XYZ_D60 = rgb_to_xyz_matrix((0.713, 0.293), (0.165, 0.830), (0.128, 0.044), ACES_D60)

BRADFORD = [[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367], [0.0389, -0.0685, 1.0296]]


def bradford(source_white_xyz, destination_white_xyz):
    source = mat_vec(BRADFORD, source_white_xyz)
    destination = mat_vec(BRADFORD, destination_white_xyz)
    scale = [[destination[i] / source[i] if i == j else 0.0 for j in range(3)] for i in range(3)]
    return mat_mul(mat_inverse(BRADFORD), mat_mul(scale, BRADFORD))


# The engine's frozen linear sRGB -> ACEScg matrix (assets/shaders/include/scene_color.glsl,
# src/renderer/color/SceneColor.cpp): what the GPU applies to emission.
SRGB_TO_ACESCG = [
    [0.6130974024, 0.3395231462, 0.0473794514],
    [0.0701937225, 0.9163538791, 0.0134523984],
    [0.0206155929, 0.1095697729, 0.8698146342],
]
# IridiumColorEval's scene frame (tools/color/ColorEval.cpp SceneFrame): XYZ(D65) ->
# ACEScg through Bradford D65 -> D60.
XYZ_D65_TO_ACESCG = mat_inverse(mat_mul(bradford(xy_to_xyz(*ACES_D60), xy_to_xyz(*D65)), AP1_TO_XYZ_D60))

LAB_EPSILON = 216.0 / 24389.0
LAB_KAPPA = 24389.0 / 27.0
ICC_D50_WHITE = [0.9642, 1.0, 0.8249]


def lab_f_inverse(f):
    cubed = f * f * f
    return cubed if cubed > LAB_EPSILON else (116.0 * f - 16.0) / LAB_KAPPA


def lab_to_xyz(lab, white):
    fy = (lab[0] + 16.0) / 116.0
    fx = fy + lab[1] / 500.0
    fz = fy - lab[2] / 200.0
    y_ratio = fy * fy * fy if lab[0] > LAB_KAPPA * LAB_EPSILON else lab[0] / LAB_KAPPA
    return [lab_f_inverse(fx) * white[0], y_ratio * white[1], lab_f_inverse(fz) * white[2]]


def rec709_luminance(rgb):
    return REC709_LUMINANCE[0] * rgb[0] + REC709_LUMINANCE[1] * rgb[1] + REC709_LUMINANCE[2] * rgb[2]


# ColorChecker Classic (24 patches), CIE L*a*b* D50, 2-degree: X-Rite's published values
# for charts made after November 2014 ("ColorChecker24 - After November 2014"). The same
# table as tools/color/ColorEval.cpp (ColorChecker2014), which cites it; keep them equal.
COLORCHECKER_2014 = [
    ("dark skin", (37.54, 14.37, 14.92)), ("light skin", (64.66, 19.27, 17.50)),
    ("blue sky", (49.32, -3.82, -22.54)), ("foliage", (43.46, -12.74, 22.72)),
    ("blue flower", (54.94, 9.61, -24.79)), ("bluish green", (70.48, -32.26, -0.37)),
    ("orange", (62.73, 35.83, 56.50)), ("purplish blue", (39.43, 10.75, -45.17)),
    ("moderate red", (50.57, 48.64, 16.67)), ("purple", (30.10, 22.54, -20.87)),
    ("yellow green", (71.77, -24.13, 58.19)), ("orange yellow", (71.51, 18.24, 67.37)),
    ("blue", (28.37, 15.42, -49.80)), ("green", (54.38, -39.72, 32.27)),
    ("red", (42.43, 51.05, 28.62)), ("yellow", (81.80, 2.67, 80.41)),
    ("magenta", (50.63, 51.28, -14.12)), ("cyan", (49.57, -29.71, -28.32)),
    ("white 9.5", (95.19, -1.03, 2.93)), ("neutral 8", (81.29, -0.57, 0.44)),
    ("neutral 6.5", (66.89, -0.75, -0.06)), ("neutral 5", (50.76, -0.13, 0.14)),
    ("neutral 3.5", (35.63, -0.46, -0.48)), ("black 2", (20.64, 0.07, -0.46)),
]
GREY_PATCH = 21  # neutral 5
CHART_ADAPT = bradford(ICC_D50_WHITE, xy_to_xyz(*D65))


def chart_reference():
    """Per patch: D65-adapted relative XYZ and linear Rec.709 (ColorEval.cpp chartSamples)."""
    result = []
    for name, lab in COLORCHECKER_2014:
        xyz = mat_vec(CHART_ADAPT, lab_to_xyz(lab, ICC_D50_WHITE))
        result.append((name, lab, xyz, mat_vec(XYZ_TO_REC709, xyz)))
    return result


def hexcone_rec709(hue_degrees, saturation):
    """HSV-style colour on the Rec.709 hexcone: value 1 (largest channel 1)."""
    h = (hue_degrees % 360.0) / 60.0
    sector = int(math.floor(h)) % 6
    f = h - math.floor(h)
    p, qv, t = 1.0 - saturation, 1.0 - saturation * f, 1.0 - saturation * (1.0 - f)
    return [(1.0, t, p), (qv, 1.0, p), (p, 1.0, t), (p, qv, 1.0), (t, p, 1.0), (1.0, p, qv)][sector]


# --- Camera and projection ------------------------------------------------------------

class View:
    """Pinhole camera looking down -Z (target at the same x, y), 40-degree vertical FOV,
    native 3840x2160. Pixel coordinates are continuous, origin top-left, pixel (i, j)
    has its centre at (i + 0.5, j + 0.5)."""

    def __init__(self, position):
        self.position = position
        self.tan_half = math.tan(math.radians(FOV_DEGREES / 2.0))
        self.aspect = WIDTH / HEIGHT

    def pixels_per_metre(self, depth):
        return (HEIGHT / 2.0) / (depth * self.tan_half)

    def project(self, point):
        depth = self.position[2] - point[2]
        s = self.pixels_per_metre(depth)
        return (WIDTH / 2.0 + (point[0] - self.position[0]) * s,
                HEIGHT / 2.0 - (point[1] - self.position[1]) * s)

    def unproject(self, px, py, z):
        """World point at plane z that projects to pixel (px, py)."""
        depth = self.position[2] - z
        s = self.pixels_per_metre(depth)
        return (q(self.position[0] + (px - WIDTH / 2.0) / s), q(self.position[1] + (HEIGHT / 2.0 - py) / s), q(z))


def camera_record(identifier, position, target):
    return {"id": identifier, "position": list(position), "target": list(target), "up": [0.0, 1.0, 0.0],
            "vertical_fov_degrees": FOV_DEGREES, "near": 0.05, "far": 100.0}


# --- Geometry ---------------------------------------------------------------------------

class Prim:
    """Triangle list for one material: position, normal, uv, indices."""

    def __init__(self):
        self.positions, self.normals, self.uvs, self.indices = [], [], [], []

    def vertex(self, p, n, uv):
        self.positions.append(tuple(q(c) for c in p))
        self.normals.append(tuple(q(c) for c in n))
        self.uvs.append((q(uv[0]), q(uv[1])))
        return len(self.positions) - 1

    def quad(self, p0, p1, p2, p3, n):
        """Counter-clockwise p0..p3 seen from the side `n` points to."""
        a = self.vertex(p0, n, (0, 1))
        b = self.vertex(p1, n, (1, 1))
        c = self.vertex(p2, n, (1, 0))
        d = self.vertex(p3, n, (0, 0))
        self.indices += [a, b, c, a, c, d]

    def front_rect(self, x0, y0, x1, y1, z):
        """Axis-aligned rectangle in plane z facing +Z (the camera)."""
        self.quad((x0, y0, z), (x1, y0, z), (x1, y1, z), (x0, y1, z), (0, 0, 1))

    def box(self, center, size):
        cx, cy, cz = center
        hx, hy, hz = size[0] / 2, size[1] / 2, size[2] / 2
        self.quad((cx - hx, cy - hy, cz + hz), (cx + hx, cy - hy, cz + hz), (cx + hx, cy + hy, cz + hz),
                  (cx - hx, cy + hy, cz + hz), (0, 0, 1))
        self.quad((cx + hx, cy - hy, cz - hz), (cx - hx, cy - hy, cz - hz), (cx - hx, cy + hy, cz - hz),
                  (cx + hx, cy + hy, cz - hz), (0, 0, -1))
        self.quad((cx + hx, cy - hy, cz + hz), (cx + hx, cy - hy, cz - hz), (cx + hx, cy + hy, cz - hz),
                  (cx + hx, cy + hy, cz + hz), (1, 0, 0))
        self.quad((cx - hx, cy - hy, cz - hz), (cx - hx, cy - hy, cz + hz), (cx - hx, cy + hy, cz + hz),
                  (cx - hx, cy + hy, cz - hz), (-1, 0, 0))
        self.quad((cx - hx, cy + hy, cz + hz), (cx + hx, cy + hy, cz + hz), (cx + hx, cy + hy, cz - hz),
                  (cx - hx, cy + hy, cz - hz), (0, 1, 0))
        self.quad((cx - hx, cy - hy, cz - hz), (cx + hx, cy - hy, cz - hz), (cx + hx, cy - hy, cz + hz),
                  (cx - hx, cy - hy, cz + hz), (0, -1, 0))


def emissive_material(name, factor, strength):
    """Unlit-by-construction emitter: base colour 0 (no diffuse or ambient response) and
    the colour carried entirely by emissiveFactor x KHR_materials_emissive_strength."""
    return {
        "name": name,
        "pbrMetallicRoughness": {"baseColorFactor": [0.0, 0.0, 0.0, 1.0], "metallicFactor": 0.0,
                                 "roughnessFactor": 1.0},
        "emissiveFactor": [float(c) for c in factor],
        "extensions": {"KHR_materials_emissive_strength": {"emissiveStrength": strength}},
    }


class Patch:
    """One emitter (one material, one primitive) and its manifest record."""

    def __init__(self, ident, name, factor, strength, extra=None):
        self.ident, self.name = ident, name
        self.factor = tuple(q(c) for c in factor)
        if any(c < 0.0 or c > 1.0 for c in self.factor):
            raise ValueError(f"{ident}: emissiveFactor outside [0, 1]")
        self.strength = sig(strength, 9)
        self.prim = Prim()
        self.record = {"id": ident, "name": name}
        self.extra = extra or {}

    def expectation(self, exposure_ev):
        scene709 = [c * self.strength for c in self.factor]
        acescg = mat_vec(SRGB_TO_ACESCG, scene709)
        luminance = rec709_luminance(scene709)
        gain = 2.0 ** exposure_ev
        return {
            "emissive_factor": list(self.factor),
            "emissive_strength": self.strength,
            "scene_rec709": [sig(c) for c in scene709],
            "scene_acescg": [sig(c) for c in acescg],
            "scene_luminance": sig(luminance),
            "scene_luminance_nits": sig(luminance * 1.0e4, 6),
            "exposed_acescg": [sig(c * gain) for c in acescg],
            "exposed_luminance": sig(luminance * gain),
        }


def flat_patch(view, patch, rect_px, inset, z=0.0):
    """A camera-facing rectangle given by its pixel rectangle at plane z."""
    x0, y0, x1, y1 = rect_px
    bottom_left = view.unproject(x0, y1, z)
    top_right = view.unproject(x1, y0, z)
    patch.prim.front_rect(bottom_left[0], bottom_left[1], top_right[0], top_right[1], z)
    left, top = view.project((bottom_left[0], top_right[1], z))
    right, bottom = view.project((top_right[0], bottom_left[1], z))
    patch.record["rect_px"] = [round(left, 2), round(top, 2), round(right, 2), round(bottom, 2)]
    patch.record["sample_rect_px"] = [math.ceil(left + inset), math.ceil(top + inset),
                                      math.floor(right - inset), math.floor(bottom - inset)]
    patch.record["centre_px"] = [round((left + right) / 2.0, 2), round((top + bottom) / 2.0, 2)]


# --- Fixture: color_chart -------------------------------------------------------------------

CHART_EV = 3.0


def build_chart():
    """ColorChecker Classic 6 x 4 (row-major, patch 1 'dark skin' top-left), plus a
    seventh column: 'white 100%' (row 1) and an exactly neutral 18% grey (row 4)."""
    view = View((0.0, 0.0, 5.0))
    reference = chart_reference()
    grey_y = reference[GREY_PATCH][2][1]
    reference_exposure = MID_GREY / grey_y          # ColorEval: neutral 5 -> luminance 0.18
    strength = reference_exposure * 2.0 ** -CHART_EV  # scene-linear before the 2^EV exposure
    size, gap, column_gap = 400, 60, 120
    left = (WIDTH - (6 * size + 5 * gap + column_gap + size)) / 2.0
    top = (HEIGHT - (4 * size + 3 * gap)) / 2.0
    patches = []
    for index, (name, lab, xyz, rec709) in enumerate(reference):
        row, column = divmod(index, 6)
        clipped = [min(max(c, 0.0), 1.0) for c in rec709]
        reference_acescg = mat_vec(XYZ_D65_TO_ACESCG, [c * reference_exposure for c in xyz])
        patch = Patch(f"chart_{index + 1:02d}", name, clipped, strength, {
            "chart_index": index + 1, "row": row, "column": column,
            "lab_d50": list(lab),
            "relative_xyz_d65": [sig(c) for c in xyz],
            "relative_rec709_unclipped": [sig(c) for c in rec709],
            "clipped_to_rec709": any(c < 0.0 or c > 1.0 for c in rec709),
            "coloreval_exposed_acescg": [sig(c) for c in reference_acescg],
        })
        x0 = left + column * (size + gap)
        y0 = top + row * (size + gap)
        flat_patch(view, patch, (x0, y0, x0 + size, y0 + size), 24)
        patches.append(patch)
    x0 = left + 6 * (size + gap) - gap + column_gap
    white = Patch("chart_white_100", "white 100%", (1.0, 1.0, 1.0), strength,
                  {"row": 0, "column": 6, "relative_rec709_unclipped": [1.0, 1.0, 1.0],
                   "clipped_to_rec709": False,
                   "coloreval_exposed_acescg": [sig(c) for c in mat_vec(
                       XYZ_D65_TO_ACESCG, [c * reference_exposure for c in xy_to_xyz(*D65)])]})
    flat_patch(view, white, (x0, top, x0 + size, top + size), 24)
    grey = Patch("chart_grey_18", "neutral 18% (exact)", (q(grey_y),) * 3, strength,
                 {"row": 3, "column": 6, "relative_rec709_unclipped": [sig(grey_y)] * 3,
                  "clipped_to_rec709": False})
    y0 = top + 3 * (size + gap)
    flat_patch(view, grey, (x0, y0, x0 + size, y0 + size), 24)
    patches += [white, grey]
    nodes = [("chart", patches)]
    clipped_names = [p.name for p in patches if p.extra.get("clipped_to_rec709")]
    notes = [
        "Patch values: X-Rite ColorChecker Classic post-Nov-2014 CIE L*a*b* (D50, ICC D50 white "
        "0.9642/1/0.8249), to XYZ, Bradford D50 -> D65, to linear Rec.709/D65: exactly "
        "tools/color/ColorEval.cpp's chartSamples (same table and adaptation).",
        f"Common emissiveStrength {strength:.9g} = (0.18 / Y(neutral 5) = {reference_exposure:.9g}) x 2^-{CHART_EV:g}: "
        f"neutral 5 has scene-linear luminance {MID_GREY * 2.0 ** -CHART_EV:g} "
        f"({MID_GREY * 2.0 ** -CHART_EV * 1e4:g} cd/m^2 by the 1e-4 photometric scale), and 0.18 after the "
        f"manual exposure of +{CHART_EV:g} EV. After exposure every patch equals ColorEval's exposed scene "
        "value (coloreval_exposed_acescg) up to the engine's frozen sRGB->ACEScg matrix and float precision.",
        "Out-of-gamut handling: emissiveFactor must lie in [0, 1] (linear Rec.709). Channels outside it "
        "are clipped to the boundary (clipped_to_rec709 = true; relative_rec709_unclipped keeps the "
        "reference). Clipped patches: " + (", ".join(clipped_names) if clipped_names else "none") +
        ". Their scene_acescg is what the engine renders, not the chart reference; compare those "
        "patches against coloreval_exposed_acescg only with that caveat.",
        "Seventh column: 'white 100%' (relative Rec.709 1,1,1: perfect diffuse white, 0.18 / Y(neutral 5) "
        "after exposure) and an exactly neutral grey whose luminance equals neutral 5's (0.18 after exposure).",
        "Layout: 400 px square patches, 60 px gaps, a 120 px gap before the seventh column, centred on "
        "3840x2160, black surround (constant environment 0). Camera at (0, 0, 5) looking down -Z; the "
        "chart lies in the plane z = 0. rect_px is the projected patch (continuous pixel coordinates, "
        "origin top-left); sample_rect_px [x0, y0, x1, y1] (integer pixel indices, inclusive) is inset "
        "24 px so its pixels are fully covered.",
    ]
    return view, nodes, notes, CHART_EV


# --- Fixture: color_ramps -------------------------------------------------------------------

RAMPS_EV = 3.0
RAMP_STOPS = list(range(-8, 13))   # 2^-8 .. 2^12 of mid grey
RAMP_HUES = [30.0 * i for i in range(12)]
RAMP_SATURATIONS = [1.0, 0.5]


def build_ramps():
    """Rows: 0 = neutral; 1..12 = hues 0, 30, ... 330 degrees at full Rec.709 saturation;
    13..24 = the same hues at half saturation. Columns: exposure stops -8 .. +12 relative
    to mid grey (column c is stop c - 8)."""
    view = View((0.0, 0.0, 5.0))
    grey = MID_GREY * 2.0 ** -RAMPS_EV   # scene-linear luminance of stop 0
    pitch_x, width = 176, 160
    pitch_y, height = 84, 72
    left = (WIDTH - (len(RAMP_STOPS) * pitch_x - (pitch_x - width))) / 2.0
    rows = [("neutral", None, 0.0, (1.0, 1.0, 1.0))]
    for saturation in RAMP_SATURATIONS:
        for hue in RAMP_HUES:
            label = "full" if saturation == 1.0 else "half"
            rows.append((f"hue{int(hue):03d}_{label}", hue, saturation, hexcone_rec709(hue, saturation)))
    top = (HEIGHT - (len(rows) * pitch_y - (pitch_y - height))) / 2.0
    patches = []
    for row, (row_name, hue, saturation, colour) in enumerate(rows):
        luminance = rec709_luminance(colour)
        for column, stop in enumerate(RAMP_STOPS):
            strength = grey * 2.0 ** stop / luminance
            patch = Patch(f"ramp_{row_name}_s{stop:+03d}", f"{row_name} {stop:+d} stops", colour, strength, {
                "row": row, "column": column, "stop": stop,
                "hue_degrees": hue, "saturation": saturation})
            x0 = left + column * pitch_x
            y0 = top + row * pitch_y
            flat_patch(view, patch, (x0, y0, x0 + width, y0 + height), 12)
            patches.append(patch)
    nodes = [("ramps", patches)]
    notes = [
        f"Grid of {len(rows)} rows x {len(RAMP_STOPS)} columns. Row 0: neutral (Rec.709 1,1,1). Rows 1-12: "
        "hues 0, 30, ..., 330 degrees on the linear Rec.709 hexcone at saturation 1 (fully saturated "
        "Rec.709: primaries and secondaries at 0/60/120/180/240/300). Rows 13-24: the same hues at "
        "saturation 0.5. emissiveFactor is the hexcone colour (largest channel 1).",
        f"Column c is exposure stop c - 8 (-8 .. +12). Every patch's scene-linear Rec.709 luminance is "
        f"{grey:g} x 2^stop (stop 0 = mid grey {grey:g}, 0.18 after +{RAMPS_EV:g} EV), set by emissiveStrength "
        "= luminance / Y(emissiveFactor); hue and saturation do not change along a row.",
        f"Layout: patches {width} x {height} px on a {pitch_x} x {pitch_y} px pitch, centred on 3840x2160, "
        "black surround. Camera at (0, 0, 5) looking down -Z, ramps in the plane z = 0. sample_rect_px "
        "is inset 12 px (integer pixel indices, inclusive).",
    ]
    return view, nodes, notes, RAMPS_EV


# --- Fixture: color_bright_room --------------------------------------------------------------

ROOM_EV = 1.0


def build_bright_room():
    """A white room seen from inside: every pixel is an emitter, most at or above diffuse
    white, with a bright window, six saturated cubes and three neutral columns."""
    view = View((0.0, 1.5, 4.0))
    diffuse_white = 2.0 ** -ROOM_EV  # scene-linear of 100% diffuse white (1.0 after exposure)
    x0, x1, y0, y1, z0, z1 = -3.0, 3.0, 0.0, 3.2, -4.0, 5.0

    def neutral(ident, name, relative):
        return Patch(ident, name, (1.0, 1.0, 1.0), diffuse_white * relative,
                     {"relative_to_diffuse_white": relative})

    def coloured(ident, name, colour, relative_luminance):
        return Patch(ident, name, colour, diffuse_white * relative_luminance / rec709_luminance(colour),
                     {"relative_luminance_to_diffuse_white": relative_luminance})

    back = neutral("room_back_wall", "back wall", 3.0)
    back.prim.quad((x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0), (0, 0, 1))
    left = neutral("room_left_wall", "left wall", 4.0)
    left.prim.quad((x0, y0, z1), (x0, y0, z0), (x0, y1, z0), (x0, y1, z1), (1, 0, 0))
    right = neutral("room_right_wall", "right wall", 2.5)
    right.prim.quad((x1, y0, z0), (x1, y0, z1), (x1, y1, z1), (x1, y1, z0), (-1, 0, 0))
    ceiling = neutral("room_ceiling", "luminous ceiling", 6.0)
    ceiling.prim.quad((x0, y1, z0), (x1, y1, z0), (x1, y1, z1), (x0, y1, z1), (0, -1, 0))
    floor = neutral("room_floor", "floor", 2.0)
    floor.prim.quad((x0, y0, z1), (x1, y0, z1), (x1, y0, z0), (x0, y0, z0), (0, 1, 0))
    window = neutral("room_window", "window (overcast sky)", 16.0)
    window.prim.front_rect(-1.4, 1.8, 1.4, 2.8, z0 + 0.01)
    room = [back, left, right, ceiling, floor, window]

    objects = []
    cube_size, cube_z = 0.45, -1.5
    for index, hue in enumerate([0.0, 60.0, 120.0, 180.0, 240.0, 300.0]):
        name = ["red", "yellow", "green", "cyan", "blue", "magenta"][index]
        cube = coloured(f"room_cube_{name}", f"{name} cube (full Rec.709 saturation)",
                        hexcone_rec709(hue, 1.0), 0.18)
        cube.prim.box((-2.25 + 0.9 * index, cube_size / 2.0, cube_z), (cube_size, cube_size, cube_size))
        cube.extra["sample_world"] = [-2.25 + 0.9 * index, cube_size / 2.0, cube_z + cube_size / 2.0]
        objects.append(cube)
    column_z = -3.2
    for index, (name, relative) in enumerate([("black", 0.03), ("grey", 0.18), ("white", 0.9)]):
        column = neutral(f"room_column_{name}", f"{name} column ({relative:g} of diffuse white)", relative)
        column.prim.box((-2.0 + 2.0 * index, 0.8, column_z), (0.5, 1.6, 0.5))
        column.extra["sample_world"] = [-2.0 + 2.0 * index, 1.3, column_z + 0.25]
        objects.append(column)

    # Sample points on the room surfaces (world points well inside each visible region).
    back.extra["sample_world"] = [-2.4, 2.9, z0]
    left.extra["sample_world"] = [x0, 2.6, -1.0]
    right.extra["sample_world"] = [x1, 2.6, -1.0]
    ceiling.extra["sample_world"] = [0.0, y1, -2.5]
    floor.extra["sample_world"] = [-1.0, y0, -1.0]
    window.extra["sample_world"] = [0.0, 2.3, z0 + 0.01]
    for patch in room + objects:
        px, py = view.project(patch.extra["sample_world"])
        patch.record["centre_px"] = [round(px, 2), round(py, 2)]
        radius = 16
        patch.record["sample_rect_px"] = [math.floor(px) - radius, math.floor(py) - radius,
                                          math.floor(px) + radius, math.floor(py) + radius]
        x_lo, y_lo, x_hi, y_hi = patch.record["sample_rect_px"]
        if x_lo < 0 or y_lo < 0 or x_hi >= WIDTH or y_hi >= HEIGHT:
            raise ValueError(f"{patch.ident}: sample window outside the frame")
    nodes = [("room", room), ("objects", objects)]
    notes = [
        f"Room interior x -3..3 m, y 0..3.2 m, z -4..5 m; camera at (0, 1.5, 4) looking down -Z, so every "
        f"pixel is an emitter (no environment visible). Diffuse white (100%) is scene-linear {diffuse_white:g} "
        f"({diffuse_white * 1e4:g} cd/m^2 by the 1e-4 photometric scale) and 1.0 after +{ROOM_EV:g} EV; mid grey "
        "(18%) is 0.18 after exposure.",
        "Surfaces (relative to diffuse white): back wall 3.0, left wall 4.0, right wall 2.5, luminous "
        "ceiling 6.0, floor 2.0, window 16.0 (2.8 x 1.0 m, overcast sky): a daylit white room exposed for "
        "the objects in it. Every room surface is at or above twice diffuse white, about 88% of the frame: "
        "a high-average-luminance frame for the OLED's full-frame dimming (ADR-0018 decision 1). The levels "
        "are chosen so that the pinned ACES 2 1000-nit HDR10 output (203-nit paper white) averages above "
        "the reference display's 277-nit maximum frame-average luminance.",
        "Objects: six 0.45 m cubes at z = -1.5 (red, yellow, green, cyan, blue, magenta: full Rec.709 "
        "saturation, Rec.709 luminance 0.18 of diffuse white, so 0.18 after exposure) and three 0.5 x 1.6 m "
        "neutral columns at z = -3.2 (black 0.03, grey 0.18, white 0.9 of diffuse white).",
        "Emitters are flat: every face of an object has the same radiance. centre_px is the projection of "
        "sample_world (a point inside the visible face); sample_rect_px is a 33 x 33 px window around it.",
    ]
    return view, nodes, notes, ROOM_EV


# --- glTF writer ------------------------------------------------------------------------------

def build_gltf(title, nodes_spec):
    """nodes_spec: [(node name, [Patch])]. Returns (gltf bytes, primitive source keys,
    material count)."""
    binary = bytearray()
    buffer_views, accessors = [], []

    def view(data, target):
        while len(binary) % 4:
            binary.append(0)
        buffer_views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data),
                             "target": target})
        binary.extend(data)
        return len(buffer_views) - 1

    def float_accessor(values, kind):
        width = len(values[0])
        data = b"".join(struct.pack("<" + "f" * width, *v) for v in values)
        accessor = {"bufferView": view(data, 34962), "componentType": 5126,
                    "count": len(values), "type": kind}
        if kind == "VEC3":
            stored = [struct.unpack("<fff", struct.pack("<fff", *v)) for v in values]
            accessor["min"] = [min(v[i] for v in stored) for i in range(3)]
            accessor["max"] = [max(v[i] for v in stored) for i in range(3)]
        accessors.append(accessor)
        return len(accessors) - 1

    def index_accessor(indices, vertex_count):
        wide = vertex_count > 65535
        data = struct.pack("<" + ("I" if wide else "H") * len(indices), *indices)
        accessors.append({"bufferView": view(data, 34963),
                          "componentType": 5125 if wide else 5123,
                          "count": len(indices), "type": "SCALAR"})
        return len(accessors) - 1

    materials, meshes, nodes, primitive_keys = [], [], [], []
    for node_index, (name, patches) in enumerate(nodes_spec):
        primitives = []
        for primitive_index, patch in enumerate(patches):
            materials.append(emissive_material(patch.ident, patch.factor, patch.strength))
            prim = patch.prim
            primitives.append({
                "attributes": {
                    "POSITION": float_accessor(prim.positions, "VEC3"),
                    "NORMAL": float_accessor(prim.normals, "VEC3"),
                    "TEXCOORD_0": float_accessor(prim.uvs, "VEC2"),
                },
                "indices": index_accessor(prim.indices, len(prim.positions)),
                "material": len(materials) - 1,
            })
            primitive_keys.append(f"nodes/{node_index}/meshes/{node_index}/primitives/{primitive_index}")
        meshes.append({"name": name, "primitives": primitives})
        nodes.append({"name": name, "mesh": node_index})

    gltf = {"asset": {"version": "2.0", "generator": GENERATOR},
            "extensionsUsed": ["KHR_materials_emissive_strength"],
            "scene": 0,
            "scenes": [{"name": title, "nodes": list(range(len(nodes)))}],
            "nodes": nodes,
            "meshes": meshes,
            "materials": materials,
            "accessors": accessors,
            "bufferViews": buffer_views,
            "buffers": [{"byteLength": len(binary),
                         "uri": "data:application/octet-stream;base64," +
                                base64.b64encode(bytes(binary)).decode("ascii")}]}
    text = json.dumps(gltf, indent=1, ensure_ascii=True) + "\n"
    return text.encode("ascii"), primitive_keys, len(materials)


def guid(file_ordinal, sub_ordinal, file_name, source_key):
    """UUIDv7-shaped, deterministic: a fixed timestamp per file (a block distinct from the
    M9 generator's 0x01A190000000), the subasset ordinal in the version/variant fields and
    a SHA-256 tail of the file and source key."""
    tail = hashlib.sha256(f"{file_name}/{source_key}".encode("ascii")).hexdigest()[:12]
    timestamp = 0x01A1C0000000 + file_ordinal
    return (f"{timestamp >> 16:08x}-{timestamp & 0xFFFF:04x}-{0x7000 | (sub_ordinal & 0xFFF):04x}-"
            f"{0x8000 | ((sub_ordinal >> 12) & 0x3FFF):04x}-{tail}")


def build_sidecar(file_ordinal, file_name, material_count, primitive_keys):
    subassets, ordinal = [], 1
    for index in range(material_count):
        source_key = f"materials/{index}"
        subassets.append({"guid": guid(file_ordinal, ordinal, file_name, source_key),
                          "assetType": "iridium.material", "sourceKey": source_key})
        ordinal += 1
    for source_key in primitive_keys:
        subassets.append({"guid": guid(file_ordinal, ordinal, file_name, source_key),
                          "assetType": "iridium.model-primitive", "sourceKey": source_key})
        ordinal += 1
    subassets.sort(key=lambda entry: entry["sourceKey"])
    sidecar = {
        "schemaVersion": 1,
        "assetGuid": guid(file_ordinal, 0, file_name, ""),
        "assetType": "iridium.model",
        "importer": {"id": "iridium.gltf-model", "version": 7},
        "settings": {"schemaVersion": 2, "values": {
            "bake_node_transforms": True,
            "generate_missing_tangents": True,
            "import_scale": 1.0,
            "preserve_rt_geometry": True,
            "transparency_execution_mode": "classified",
            "transparency_policies": {},
        }},
        "subassets": subassets,
        "tags": ["m9c-c2-color-fixture", "tracked"],
    }
    return (json.dumps(sidecar, indent=2) + "\n").encode("ascii")


# --- Fixtures and manifest -------------------------------------------------------------------

FIXTURES = [
    {
        "key": "CF-chart", "id": "m9c_color_chart_v1", "file": "color_chart.gltf", "build": build_chart,
        "camera_id": "m9c_cf_chart_cam_v1",
        "expected": [
            "The 24 ColorChecker Classic patches (6 x 4, dark skin top-left) plus a white 100% and an exact "
            "neutral 18% patch, as unlit emitters on black, filling a front-on native-4K view.",
            "Scene-linear capture: every patch is flat and equals its color_evaluation scene_acescg; neutral 5 "
            "has luminance 0.0225 (0.18 after the fixture's +3 EV).",
            "Final captures: the output transform of the exposed chart (operator and LUT under test).",
        ],
    },
    {
        "key": "CF-ramps", "id": "m9c_color_ramps_v1", "file": "color_ramps.gltf", "build": build_ramps,
        "camera_id": "m9c_cf_ramps_cam_v1",
        "expected": [
            "A neutral exposure ramp and 24 saturated ramps (12 Rec.709 hues at full and half saturation), "
            "each 21 one-stop steps from -8 to +12 stops around mid grey, as unlit emitters on black.",
            "Scene-linear capture: every patch is flat and equals its color_evaluation scene_acescg.",
            "Final captures show the operator's hue and tone behaviour along exposure (hue drift, "
            "monotonicity, highlight desaturation).",
        ],
    },
    {
        "key": "CF-bright-room", "id": "m9c_color_bright_room_v1", "file": "color_bright_room.gltf",
        "build": build_bright_room, "camera_id": "m9c_cf_room_cam_v1",
        "expected": [
            "A white room seen from inside: walls, floor and luminous ceiling at 2-6x diffuse white, a 16x "
            "window, six saturated cubes and black/grey/white columns, all unlit emitters.",
            "A high-average-luminance frame: most pixels at or above diffuse white after the fixture's +1 EV, "
            "for the OLED reference display's full-frame dimming (ADR-0018 decision 1).",
        ],
    },
]


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def generate():
    files, records, rows = {}, [], []
    for ordinal, fixture in enumerate(FIXTURES):
        view, nodes_spec, notes, exposure_ev = fixture["build"]()
        gltf, primitive_keys, material_count = build_gltf(fixture["key"], nodes_spec)
        sidecar_name = fixture["file"] + ".iridium.meta"
        sidecar = build_sidecar(ordinal + 1, fixture["file"], material_count, primitive_keys)
        files[fixture["file"]] = gltf
        files[sidecar_name] = sidecar
        position = list(view.position)
        target = [position[0], position[1], position[2] - 1.0]
        patches = []
        for node_index, (_, node_patches) in enumerate(nodes_spec):
            for patch in node_patches:
                record = dict(patch.record)
                record["node"] = node_index
                record.update(patch.extra)
                record.update(patch.expectation(exposure_ev))
                patches.append(f"@@ROW{len(rows)}@@")
                rows.append(record)
        records.append({
            "id": fixture["id"],
            "revision": 1,
            "required": True,
            "source_asset": fixture["file"],
            "environment": {"kind": "procedural_constant", "constant_linear_rgb": [0.0, 0.0, 0.0]},
            "camera": camera_record(fixture["camera_id"], position, target),
            "scene_factory": {"kind": "composition", "entities": [
                {"id": name, "node": index} for index, (name, _) in enumerate(nodes_spec)]},
            "lights": [],
            "output_label": fixture["id"],
            "warmup_frames": 16,
            "measured_frames": 8,
            "content_files": [
                {"path": fixture["file"], "sha256": sha256_bytes(gltf)},
                {"path": sidecar_name, "sha256": sha256_bytes(sidecar)},
            ],
            "expected_behavior": fixture["expected"],
            "unavailable_capabilities": [],
            "color_evaluation": {
                "schema": "iridium.m9c.color_fixture.v1",
                "key": fixture["key"],
                "exposure_ev": exposure_ev,
                "resolution": [WIDTH, HEIGHT],
                "radiance_convention": (
                    "scene_acescg = frozen linearSrgbToAcesCg(emissive_factor x emissive_strength), "
                    "the value of the scene-linear capture (before exposure). exposed_acescg = scene_acescg x "
                    "2^exposure_ev, the operator input. Luminance is Rec.709 Y of scene_rec709; nits = "
                    "scene-linear / 1e-4 (ADR-0007 photometric scale). Values carry 7 significant digits."),
                "notes": notes,
                "patches": patches,
            },
        })
    manifest = {"schema_version": 1, "generator": GENERATOR, "fixtures": records}
    text = json.dumps(manifest, indent=2) + "\n"
    # One patch per line keeps the tables readable and the file compact.
    for index, row in enumerate(rows):
        text = text.replace(f'"@@ROW{index}@@"', json.dumps(row, separators=(", ", ": ")), 1)
    files[MANIFEST_NAME] = text.encode("ascii")
    return files


def main(argv):
    check = "--check" in argv
    files = generate()
    mismatches = 0
    for name, data in files.items():
        path = OUT_DIR / name
        if check:
            if not path.exists() or path.read_bytes() != data:
                print(f"differs: {path.relative_to(ROOT).as_posix()}")
                mismatches += 1
            continue
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        print(f"{len(data):>9} {sha256_bytes(data)[:16]} {path.relative_to(ROOT).as_posix()}")
    if check:
        print("up to date" if mismatches == 0 else f"{mismatches} file(s) differ")
        return 1 if mismatches else 0
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
