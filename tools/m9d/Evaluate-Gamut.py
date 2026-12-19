#!/usr/bin/env python3
"""Scores the M9d D3 wide-gamut fixture captures against the manifest.

    python tools/m9d/Evaluate-Gamut.py --manifest assets/benchmarks/m9d/gamut-manifest.v1.json
        --run LABEL=ROW[,ROW...]:CAPTURE.pfm [--run ...] [--out summary.md] [--json summary.json]

Each --run names a scene-linear capture (PFM, ACEScg before exposure) and the chart rows
it shows: `emissive` and `unlit` appear in the normal capture, `albedo` in the base-color
debug view. For every patch of those rows the capture's mean colour is compared with:

    truth_acescg        what the patch's code value means in its own gamut
    srgb_read_acescg    what it means when the image is read as sRGB (glTF's rule)

The error is reported in scene-linear ACEScg (largest channel difference) and as
Delta E ITP (ITU-R BT.2124) with scene 1.0 shown at 203 nits. One Delta E ITP is about
one just-noticeable difference.
"""

import argparse
import json
import math
import struct
import sys

REFERENCE_WHITE_NITS = 203.0
D65 = (0.3127, 0.3290)
ACES_WHITE = (0.32168, 0.33767)
AP1 = ((0.713, 0.293), (0.165, 0.830), (0.128, 0.044), ACES_WHITE)
REC2020 = ((0.708, 0.292), (0.170, 0.797), (0.131, 0.046), D65)
BRADFORD = [[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367], [0.0389, -0.0685, 1.0296]]


def mat_vec(m, v):
    return [sum(m[r][c] * v[c] for c in range(3)) for r in range(3)]


def mat_mul(a, b):
    return [[sum(a[r][k] * b[k][c] for k in range(3)) for c in range(3)] for r in range(3)]


def mat_inverse(m):
    (a, b, c), (d, e, f), (g, h, i) = m
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    return [[(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det],
            [(f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det],
            [(d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det]]


def xy_to_xyz(xy):
    return [xy[0] / xy[1], 1.0, (1.0 - xy[0] - xy[1]) / xy[1]]


def rgb_to_xyz(primaries):
    red, green, blue, white = primaries
    columns = [xy_to_xyz(red), xy_to_xyz(green), xy_to_xyz(blue)]
    m = [[columns[c][r] for c in range(3)] for r in range(3)]
    scale = mat_vec(mat_inverse(m), xy_to_xyz(white))
    return [[m[r][c] * scale[c] for c in range(3)] for r in range(3)]


def bradford(source_white, destination_white):
    s = mat_vec(BRADFORD, xy_to_xyz(source_white))
    d = mat_vec(BRADFORD, xy_to_xyz(destination_white))
    scale = [[d[0] / s[0], 0, 0], [0, d[1] / s[1], 0], [0, 0, d[2] / s[2]]]
    return mat_mul(mat_inverse(BRADFORD), mat_mul(scale, BRADFORD))


ACESCG_TO_REC2020 = mat_mul(mat_inverse(rgb_to_xyz(REC2020)),
                            mat_mul(bradford(ACES_WHITE, D65), rgb_to_xyz(AP1)))


def pq(nits):
    m1, m2 = 2610.0 / 16384.0, 2523.0 / 32.0
    c1, c2, c3 = 3424.0 / 4096.0, 2413.0 / 128.0, 2392.0 / 128.0
    y = max(nits, 0.0) / 10000.0
    p = y ** m1
    return ((c1 + c2 * p) / (1.0 + c3 * p)) ** m2


def ictcp(acescg):
    rec2020 = [REFERENCE_WHITE_NITS * v for v in mat_vec(ACESCG_TO_REC2020, acescg)]
    lms = mat_vec([[1688 / 4096, 2146 / 4096, 262 / 4096],
                   [683 / 4096, 2951 / 4096, 462 / 4096],
                   [99 / 4096, 309 / 4096, 3688 / 4096]], rec2020)
    lp = [pq(v) for v in lms]
    return mat_vec([[0.5, 0.5, 0.0],
                    [6610 / 4096, -13613 / 4096, 7003 / 4096],
                    [17933 / 4096, -17390 / 4096, -543 / 4096]], lp)


def delta_e_itp(a, b):
    ia, ib = ictcp(a), ictcp(b)
    return 720.0 * math.sqrt((ia[0] - ib[0]) ** 2 + 0.25 * (ia[1] - ib[1]) ** 2 +
                             (ia[2] - ib[2]) ** 2)


class Pfm:
    def __init__(self, path):
        with open(path, "rb") as handle:
            kind = handle.readline().strip()
            self.width, self.height = map(int, handle.readline().split())
            scale = float(handle.readline())
            self.channels = 3 if kind == b"PF" else 1
            self.order = "<" if scale < 0 else ">"
            self.data = handle.read()

    def mean(self, rect, inset):
        """Mean over a rectangle [x0, y0, x1, y1) (top-left origin), shrunk by `inset`."""
        x0, y0, x1, y1 = rect
        x0, y0, x1, y1 = x0 + inset, y0 + inset, x1 - inset, y1 - inset
        total, count = [0.0, 0.0, 0.0], 0
        width = x1 - x0
        for y in range(y0, y1, 4):
            row = self.height - 1 - y   # PFM rows run bottom to top
            offset = (row * self.width + x0) * self.channels * 4
            values = struct.unpack(self.order + "f" * (width * self.channels),
                                   self.data[offset:offset + width * self.channels * 4])
            for x in range(0, width, 4):
                for c in range(3):
                    total[c] += values[x * self.channels + c]
                count += 1
        return [v / count for v in total]


def evaluate(manifest, runs):
    charts = manifest["fixtures"][0]["gamut_evaluation"]["charts"]
    results = []
    for label, rows, path in runs:
        image = Pfm(path)
        for chart in charts:
            if chart["row"] not in rows:
                continue
            worst = {"truth": (0.0, 0.0, None), "srgb": (0.0, 0.0, None)}
            sums = {"truth": 0.0, "srgb": 0.0}
            for patch in chart["patches"]:
                measured = image.mean(patch["rect_px"], 24)
                for key, field in (("truth", "truth_acescg"), ("srgb", "srgb_read_acescg")):
                    expected = patch[field]
                    absolute = max(abs(measured[c] - expected[c]) for c in range(3))
                    delta = delta_e_itp(measured, expected)
                    sums[key] += delta
                    if delta >= worst[key][1]:
                        worst[key] = (absolute, delta, patch["code"])
            count = len(chart["patches"])
            results.append({
                "run": label, "row": chart["row"], "gamut": chart["gamut"],
                "mean_delta_e_itp_to_truth": sums["truth"] / count,
                "max_delta_e_itp_to_truth": worst["truth"][1],
                "max_abs_at_worst_truth": worst["truth"][0],
                "worst_code_truth": worst["truth"][2],
                "mean_delta_e_itp_to_srgb_read": sums["srgb"] / count,
                "max_delta_e_itp_to_srgb_read": worst["srgb"][1],
            })
    return results


# The albedo check view (src/material/AlbedoPlausibility.h; the limits are sRGB 30, 50,
# 240 and 180 decoded to linear).
ALBEDO_DARK, ALBEDO_DARK_STRICT, ALBEDO_BRIGHT = 0.012983, 0.031896, 0.871367
ACESCG_LUMINANCE = (0.2722287168, 0.6740817658, 0.0536895174)


def albedo_check_color(base_color):
    """The view's colour for a non-metal with this ACEScg base colour, and its class."""
    luminance = sum(w * c for w, c in zip(ACESCG_LUMINANCE, base_color))
    if luminance < ALBEDO_DARK:
        return [0.0, 0.1, 1.0], "too dark"
    if luminance < ALBEDO_DARK_STRICT:
        return [0.0, 0.25, 0.3], "darker than strict"
    if luminance > ALBEDO_BRIGHT:
        return [1.0, 0.0, 0.0], "too bright"
    return [luminance] * 3, "in range"


def evaluate_albedo_check(manifest, runs):
    """Every patch of an albedo-check capture against the CPU rule. The emissive row's
    base colour is black; the other rows' is the patch's truth colour."""
    charts = manifest["fixtures"][0]["gamut_evaluation"]["charts"]
    results = []
    for label, path in runs:
        image = Pfm(path)
        worst, classes = 0.0, {}
        for chart in charts:
            for patch in chart["patches"]:
                base = [0.0, 0.0, 0.0] if chart["row"] == "emissive" else patch["truth_acescg"]
                expected, name = albedo_check_color(base)
                measured = image.mean(patch["rect_px"], 24)
                error = max(abs(measured[c] - expected[c]) for c in range(3))
                worst = max(worst, error)
                classes[name] = classes.get(name, 0) + 1
        results.append({"run": label, "patches": sum(classes.values()),
                        "largest_error": worst, "classes": classes})
    return results


def albedo_markdown(results):
    lines = ["| Run | Patches | Largest difference from the CPU rule | Classes shown |",
             "|---|---:|---:|---|"]
    for r in results:
        classes = ", ".join(f"{count} {name}" for name, count in sorted(r["classes"].items()))
        lines.append(f"| {r['run']} | {r['patches']} | {r['largest_error']:.4f} | {classes} |")
    return "\n".join(lines) + "\n"


def markdown(results):
    lines = [
        "| Run | Row | Texture gamut | Mean dE ITP to truth | Max dE ITP to truth | "
        "Largest channel error there | Worst patch | Max dE ITP to the sRGB reading |",
        "|---|---|---|---:|---:|---:|---|---:|",
    ]
    for r in results:
        lines.append(
            f"| {r['run']} | {r['row']} | {r['gamut']} | {r['mean_delta_e_itp_to_truth']:.2f} | "
            f"{r['max_delta_e_itp_to_truth']:.2f} | {r['max_abs_at_worst_truth']:.4f} | "
            f"{tuple(r['worst_code_truth'])} | {r['max_delta_e_itp_to_srgb_read']:.2f} |")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--run", action="append", default=[],
                        help="LABEL=ROW[,ROW...]:CAPTURE.pfm")
    parser.add_argument("--albedo-check", action="append", default=[],
                        help="LABEL:CAPTURE.pfm of the albedo-check debug view")
    parser.add_argument("--out")
    parser.add_argument("--json")
    arguments = parser.parse_args()
    runs = []
    for spec in arguments.run:
        label, rest = spec.split("=", 1)
        rows, path = rest.split(":", 1)
        runs.append((label, rows.split(","), path))
    with open(arguments.manifest, "r", encoding="ascii") as handle:
        manifest = json.load(handle)
    results = evaluate(manifest, runs)
    text = markdown(results)
    albedo = evaluate_albedo_check(manifest,
                                   [spec.split(":", 1) for spec in arguments.albedo_check])
    if albedo:
        text += "\n" + albedo_markdown(albedo)
    if arguments.out:
        with open(arguments.out, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(text)
    if arguments.json:
        with open(arguments.json, "w", encoding="utf-8", newline="\n") as handle:
            json.dump({"gamut": results, "albedo_check": albedo}, handle, indent=1)
            handle.write("\n")
    sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
