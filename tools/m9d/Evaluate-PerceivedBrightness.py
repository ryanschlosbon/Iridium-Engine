"""M9d D7: scores emissive balance and perceived-brightness metering.

Reads what tools/m9d/Run-PerceivedBrightnessEvaluation.ps1 wrote. The model is
evaluated here independently of the engine (Nayatani 1997, luminous colours,
variable-achromatic-colour method; see src/renderer/color/PerceivedBrightness.h for
the choices): the same formula from the sign colours in the manifest, with the
Rec.709 to ACEScg conversion derived here from the primaries.

  Emissive balance: each sign's mean luminance, balanced over authored, against
      1 / factor^strength.
  Metering: the exposure the meter asks for (EV100) by perceived brightness, minus
      by luminance, against log2 of the factor of what fills the frame.

    python tools/m9d/Evaluate-PerceivedBrightness.py --manifest M --captures DIR \
        --out summary.md --json summary.json
"""
import argparse
import json
import math
import pathlib
import re
import sys

import numpy as np

AP1_LUMINANCE = np.array([0.2722287168, 0.6740817658, 0.0536895174])
BRADFORD = np.array([[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367],
                     [0.0389, -0.0685, 1.0296]])


def primaries_to_xyz(primaries, white):
    columns = np.array([[x / y, 1.0, (1.0 - x - y) / y] for x, y in primaries]).T
    white_xyz = np.array([white[0] / white[1], 1.0, (1.0 - white[0] - white[1]) / white[1]])
    return columns * np.linalg.solve(columns, white_xyz), white_xyz


AP1_TO_XYZ, ACES_WHITE = primaries_to_xyz(
    [(0.713, 0.293), (0.165, 0.830), (0.128, 0.044)], (0.32168, 0.33767))
REC709_TO_XYZ, D65 = primaries_to_xyz(
    [(0.64, 0.33), (0.30, 0.60), (0.15, 0.06)], (0.3127, 0.3290))
ADAPT = np.linalg.inv(BRADFORD) @ np.diag((BRADFORD @ ACES_WHITE) / (BRADFORD @ D65)) @ BRADFORD
REC709_TO_AP1 = np.linalg.inv(AP1_TO_XYZ) @ ADAPT @ REC709_TO_XYZ


def factor(acescg):
    """Nayatani (1997), luminous colours, VAC, K_Br = 1, white = ACEScg (1, 1, 1),
    normalised to 1 at white and limited to [0.5, 3]."""
    def uv(xyz):
        d = xyz[0] + 15.0 * xyz[1] + 3.0 * xyz[2]
        return 4.0 * xyz[0] / d, 9.0 * xyz[1] / d
    xyz = AP1_TO_XYZ @ np.maximum(np.array(acescg, float), 0.0)
    if xyz[0] + 15.0 * xyz[1] + 3.0 * xyz[2] <= 1.0e-12:
        return 1.0
    u, v = uv(xyz)
    un, vn = uv(AP1_TO_XYZ @ np.ones(3))
    distance = math.hypot(u - un, v - vn)
    if distance <= 1.0e-7:
        return 1.0
    theta = math.atan2(v - vn, u - un)
    q = (-0.01585 - 0.03017 * math.cos(theta) - 0.04556 * math.cos(2 * theta)
         - 0.02667 * math.cos(3 * theta) - 0.00295 * math.cos(4 * theta)
         + 0.14592 * math.sin(theta) + 0.05084 * math.sin(2 * theta)
         - 0.01900 * math.sin(3 * theta) - 0.00764 * math.sin(4 * theta))
    base = 1.0 + (-0.1340 * q + 0.0872) * 13.0 * distance + 0.3086
    return min(max((base / 1.3086) ** 3, 0.5), 3.0)


def read_pfm(path):
    with open(path, "rb") as handle:
        if handle.readline().strip() != b"PF":
            raise ValueError(f"{path}: not a colour PFM")
        width, height = (int(v) for v in handle.readline().split())
        scale = float(handle.readline())
        data = np.frombuffer(handle.read(), dtype="<f4" if scale < 0 else ">f4")
    return data.reshape(height, width, 3)[::-1]


def capture(directory):
    return read_pfm(next(pathlib.Path(directory).glob("*.pfm")))


def metered_target(log):
    text = pathlib.Path(log).read_text(errors="replace")
    values = [float(v) for v in re.findall(r'IRIDIUM_EXPOSURE \{[^}]*"target_ev100":([-0-9.eE+]+)', text)]
    if not values:
        raise ValueError(f"{log}: no exposure trace")
    return values[-1]


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--captures", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--json", required=True)
    arguments = parser.parse_args()
    root = pathlib.Path(arguments.captures)
    fixtures = json.loads(pathlib.Path(arguments.manifest).read_text())["fixtures"]
    result = {"signs": [], "metering": []}
    lines = ["# M9d D7 perceived-brightness evaluation", ""]

    signs = fixtures[0]["perceived_brightness_evaluation"]["signs"]
    authored, full, half = (capture(root / n) for n in ("authored", "balance-1", "balance-half"))
    lines += ["## Emissive balance: eight signs of equal luminance", "",
              "| Sign | Luminance as authored | Looks this much brighter than white (model) | "
              "Balanced / authored | Expected | At 0.5 | Expected |", "|---|---|---|---|---|---|---|"]
    worst = 0.0
    for sign in signs:
        x0, y0, x1, y1 = sign["rect_px"]
        def luminance(image):
            return float((image[y0:y1, x0:x1] @ AP1_LUMINANCE).mean())
        gamma = factor(REC709_TO_AP1 @ np.array(sign["color_linear_rec709"]))
        entry = {"name": sign["name"], "authored_luminance": luminance(authored), "factor": gamma,
                 "balanced_ratio": luminance(full) / luminance(authored), "expected_ratio": 1.0 / gamma,
                 "half_ratio": luminance(half) / luminance(authored),
                 "expected_half_ratio": 1.0 / math.sqrt(gamma)}
        worst = max(worst, abs(entry["balanced_ratio"] / entry["expected_ratio"] - 1.0),
                    abs(entry["half_ratio"] / entry["expected_half_ratio"] - 1.0))
        result["signs"].append(entry)
        lines.append("| {name} | {authored_luminance:.4f} | {factor:.3f} | {balanced_ratio:.4f} | "
                     "{expected_ratio:.4f} | {half_ratio:.4f} | {expected_half_ratio:.4f} |".format(**entry))
    result["balance_largest_relative_error"] = worst
    lines += ["", f"Largest relative error against the independent model: {100.0 * worst:.3f}%", ""]

    lines += ["## Metering: the exposure auto exposure asks for (EV100)", "",
              "| Frame | By luminance | Half | By perceived brightness | Change | "
              "Expected from what fills the frame |", "|---|---|---|---|---|---|"]
    for fixture in fixtures:
        tag = re.sub(r"^m9d_hk_|_v1$", "", fixture["id"])
        values = [metered_target(root / f"meter-{tag}-{s}.log") for s in ("0", "0.5", "1")]
        shown = fixture["perceived_brightness_evaluation"]["signs"]
        expected = [math.log2(factor(REC709_TO_AP1 @ np.array(s["color_linear_rec709"]))) for s in shown]
        entry = {"fixture": tag, "ev100": values, "change": values[2] - values[0],
                 "expected_range": [min(expected), max(expected)]}
        result["metering"].append(entry)
        lines.append("| {} | {:.3f} | {:.3f} | {:.3f} | {:+.3f} EV | {:+.2f} to {:+.2f} EV |".format(
            tag, values[0], values[1], values[2], entry["change"], min(expected), max(expected)))
    lines.append("")

    pathlib.Path(arguments.out).write_text("\n".join(lines), encoding="ascii")
    pathlib.Path(arguments.json).write_text(json.dumps(result, indent=1), encoding="ascii")
    print("\n".join(lines))
    return 0


if __name__ == "__main__":
    sys.exit(main())
