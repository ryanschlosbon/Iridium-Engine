"""M9d D6: scores dispersion sample counts against a 64-wavelength reference.

Reads the captures tools/m9d/Run-DispersionEvaluation.ps1 wrote and compares, inside
the pixel rectangles of the dispersive glass (from the fixture manifest):

  Fixed pattern (no anti-aliasing): each count against the 64-wavelength capture.
  Temporal (anti-aliasing on), still camera: the mean of eight resolved frames
      against the mean of the 64-wavelength frames, and the frame-to-frame variation
      (per-pixel standard deviation over the eight frames).
  Temporal, slow pan: each frame against the same frame of the 64-wavelength run
      (the camera path is deterministic), and how much that difference changes from
      frame to frame.

Errors are absolute differences in scene-linear ACEScg (the largest channel), given
as a mean over the glass and as a percentage of the mean reference value there.

    python tools/m9d/Evaluate-Dispersion.py --manifest M --captures DIR \
        --out summary.md --json summary.json
"""
import argparse
import json
import pathlib
import sys

import numpy as np

STATIC_COUNTS = (1, 2, 4, 8, 16, 32)
TEMPORAL_COUNTS = (1, 2, 4, 8)


def read_pfm(path):
    with open(path, "rb") as handle:
        if handle.readline().strip() != b"PF":
            raise ValueError(f"{path}: not a colour PFM")
        width, height = (int(v) for v in handle.readline().split())
        scale = float(handle.readline())
        data = np.frombuffer(handle.read(), dtype="<f4" if scale < 0 else ">f4")
    return data.reshape(height, width, 3)[::-1]


def frames(directory):
    return [read_pfm(path) for path in sorted(pathlib.Path(directory).glob("*.pfm"))]


def crop(image, rect, grow=0):
    x0, y0, x1, y1 = rect
    return image[y0:y1, max(x0 - grow, 0):min(x1 + grow, image.shape[1])]


def score(value, reference):
    difference = np.abs(value - reference).max(-1)
    scale = float(reference.mean())
    return {"mean": float(difference.mean()), "max": float(difference.max()),
            "percent": 100.0 * float(difference.mean()) / max(scale, 1.0e-9)}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--captures", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--json", required=True)
    arguments = parser.parse_args()
    root = pathlib.Path(arguments.captures)
    evaluation = json.loads(pathlib.Path(arguments.manifest).read_text())["fixtures"][0][
        "dispersion_evaluation"]
    glass = [g for g in evaluation["glass"] if g["dispersion"] > 0.0]
    plain = [g for g in evaluation["glass"] if g["dispersion"] == 0.0]
    travel = evaluation["pan_travel_px"] // 2 + 8
    groups = {"sheets": [g for g in glass if g["kind"] == "sheet"],
              "lenses": [g for g in glass if g["kind"] == "lens"]}

    def stack(image, items, grow=0):
        return np.concatenate([crop(image, g["rect_px"], grow).reshape(-1, 3) for g in items])

    def one(name):
        return frames(root / name)[0]

    result = {"static": {}, "temporal_still": {}, "temporal_pan": {}, "checks": {}}
    lines = ["# M9d D6 dispersion evaluation", "",
             "Absolute differences in scene-linear ACEScg inside the dispersive glass. "
             "Percentages are of the mean reference value there.", ""]

    off, reference = one("off"), one("static-64")
    lines += ["## Fixed pattern (no anti-aliasing), against 64 wavelengths", "",
              "| Wavelengths | Sheets mean | Sheets % | Sheets max | Lenses mean | Lenses % | Lenses max |",
              "|---|---|---|---|---|---|---|"]
    rows = [("off (no dispersion)", off)] + [(str(n), one(f"static-{n}")) for n in STATIC_COUNTS]
    for label, image in rows:
        entry = {name: score(stack(image, items), stack(reference, items))
                 for name, items in groups.items()}
        result["static"][label] = entry
        lines.append("| {} | {:.5f} | {:.2f} | {:.3f} | {:.5f} | {:.2f} | {:.3f} |".format(
            label, entry["sheets"]["mean"], entry["sheets"]["percent"], entry["sheets"]["max"],
            entry["lenses"]["mean"], entry["lenses"]["percent"], entry["lenses"]["max"]))
    lines.append("")

    checks = result["checks"]
    checks["plain_glass_unchanged"] = bool(
        np.array_equal(stack(one("static-8"), plain), stack(off, plain)))
    outside = np.ones(off.shape[:2], bool)
    for g in evaluation["glass"]:
        x0, y0, x1, y1 = g["rect_px"]
        outside[y0:y1, x0:x1] = False
    checks["outside_glass_unchanged"] = bool(
        np.array_equal(one("static-8")[outside], off[outside]))
    for label, a, b in (("gbuffer_path_8_vs_64", "static-8-gbuffer", "static-64-gbuffer"),
                        ("cie2015_8_vs_64", "static-8-cie2015", "static-64-cie2015")):
        checks[label] = score(stack(one(a), glass), stack(one(b), glass))
    checks["gbuffer_vs_visibility_64"] = score(stack(one("static-64-gbuffer"), glass),
                                               stack(reference, glass))
    checks["cie2015_vs_cie1931_64"] = score(stack(one("static-64-cie2015"), glass),
                                            stack(reference, glass))
    half = stack(one("static-8-half"), glass)
    checks["half_strength_between"] = {
        "to_off": score(half, stack(off, glass))["mean"],
        "to_full": score(half, stack(one("static-8"), glass))["mean"],
        "off_to_full": score(stack(off, glass), stack(one("static-8"), glass))["mean"]}
    # Neutral over a uniform background: the mean colour inside the glass keeps the
    # balance it has without dispersion.
    mean_off, mean_on = stack(off, glass).mean(0), stack(one("static-8"), glass).mean(0)
    checks["mean_colour_off"] = [float(v) for v in mean_off]
    checks["mean_colour_8"] = [float(v) for v in mean_on]
    lines += ["## Checks", "",
              f"- Plain glass (no dispersion authored) unchanged by the feature: "
              f"{checks['plain_glass_unchanged']}",
              f"- Pixels outside the glass unchanged: {checks['outside_glass_unchanged']}",
              "- GBuffer path, 8 against 64: {:.2f}%; its 64 against the visibility path's: "
              "{:.3f}%".format(checks["gbuffer_path_8_vs_64"]["percent"],
                               checks["gbuffer_vs_visibility_64"]["percent"]),
              "- CIE 2015, 8 against 64: {:.2f}%; its 64 against CIE 1931's: {:.2f}%".format(
                  checks["cie2015_8_vs_64"]["percent"], checks["cie2015_vs_cie1931_64"]["percent"]),
              "- Strength 0.5 lies between off ({:.5f} away) and full ({:.5f} away); off to "
              "full is {:.5f}".format(checks["half_strength_between"]["to_off"],
                                      checks["half_strength_between"]["to_full"],
                                      checks["half_strength_between"]["off_to_full"]),
              "- Mean colour in the glass, off: ({:.4f}, {:.4f}, {:.4f}); 8 wavelengths: "
              "({:.4f}, {:.4f}, {:.4f})".format(*mean_off, *mean_on), ""]

    lines += ["## Temporal anti-aliasing, still camera (eight resolved frames)", "",
              "| Wavelengths | Mean of frames vs 64: mean | % | Frame-to-frame variation | % "
              "| Sheets variation % | Lenses variation % |",
              "|---|---|---|---|---|---|---|"]
    reference_frames = np.stack([stack(f, glass) for f in frames(root / "taa-still-64")])
    reference_mean = reference_frames.mean(0)
    for label, name in [("off (no dispersion)", "taa-still-off")] + \
            [(str(n), f"taa-still-{n}") for n in TEMPORAL_COUNTS] + [("64", "taa-still-64")]:
        values = np.stack([stack(f, glass) for f in frames(root / name)])
        entry = score(values.mean(0), reference_mean)
        variation = float(values.std(0).max(-1).mean())
        entry["variation"] = variation
        entry["variation_percent"] = 100.0 * variation / max(float(reference_mean.mean()), 1.0e-9)
        loaded = frames(root / name)
        for group, items in groups.items():
            part = np.stack([stack(f, items) for f in loaded])
            entry[group + "_variation_percent"] = 100.0 * float(part.std(0).max(-1).mean()) / \
                max(float(part.mean()), 1.0e-9)
        result["temporal_still"][label] = entry
        lines.append("| {} | {:.5f} | {:.2f} | {:.5f} | {:.2f} | {:.2f} | {:.2f} |".format(
            label, entry["mean"], entry["percent"], variation, entry["variation_percent"],
            entry["sheets_variation_percent"], entry["lenses_variation_percent"]))
    lines.append("")

    lines += ["## Temporal anti-aliasing, slow pan (eight resolved frames)", "",
              "| Wavelengths | Frame vs same frame at 64: mean | % | Change of that difference "
              "between frames | % | Sheets % | Lenses % |", "|---|---|---|---|---|---|---|"]
    reference_frames = np.stack([stack(f, glass, travel) for f in frames(root / "taa-pan-64")])
    scale = max(float(reference_frames.mean()), 1.0e-9)
    for label, name in [("off (no dispersion)", "taa-pan-off")] + \
            [(str(n), f"taa-pan-{n}") for n in TEMPORAL_COUNTS]:
        values = np.stack([stack(f, glass, travel) for f in frames(root / name)])
        difference = values - reference_frames
        mean = float(np.abs(difference).max(-1).mean())
        flicker = float(np.abs(np.diff(difference, axis=0)).max(-1).mean())
        entry = {"mean": mean, "percent": 100.0 * mean / scale, "flicker": flicker,
                 "flicker_percent": 100.0 * flicker / scale}
        loaded, loaded_reference = frames(root / name), frames(root / "taa-pan-64")
        for group, items in groups.items():
            part = np.stack([stack(f, items, travel) for f in loaded])
            part_reference = np.stack([stack(f, items, travel) for f in loaded_reference])
            entry[group + "_percent"] = 100.0 * float(
                np.abs(part - part_reference).max(-1).mean()) / max(float(part_reference.mean()), 1.0e-9)
        result["temporal_pan"][label] = entry
        lines.append("| {} | {:.5f} | {:.2f} | {:.5f} | {:.2f} | {:.2f} | {:.2f} |".format(
            label, mean, 100.0 * mean / scale, flicker, 100.0 * flicker / scale,
            entry["sheets_percent"], entry["lenses_percent"]))
    lines.append("")

    pathlib.Path(arguments.out).write_text("\n".join(lines), encoding="ascii")
    pathlib.Path(arguments.json).write_text(json.dumps(result, indent=1), encoding="ascii")
    print("\n".join(lines))
    return 0


if __name__ == "__main__":
    sys.exit(main())
