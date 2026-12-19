"""M9d D4: scores temperature-emission captures against an independent reference.

Each run is one scene-linear capture of the emission fixture
(assets/benchmarks/m9d/emission-manifest.v1.json) under one observer, with the emission
edits ("on") or without them ("off"). Every panel's mean is compared with what its
settings say it should emit, computed here from Planck's law and the CIE tables with
no engine code (the colour through tools/m9d/Evaluate-Blackbody.py's reference):

    as authored   ACEScg(factor x strength x texture)
    colour only   blackbody colour x luminance(ACEScg(factor)) x strength x mask
    physical      blackbody colour x min(nits x emissivity x 1e-4, 20,000) x mask

where nits = 683.002 lm/W x the integral of Planck's spectral radiance times V(lambda),
and mask is the luminance of the emissive texture (1 without one).

    python -I tools/m9d/Evaluate-Emission.py --manifest M --cie-directory D \
        --run name=cie1931:on:directory ... --out summary.md --json summary.json
"""
import argparse
import importlib.util
import json
import math
import pathlib
import sys

_spec = importlib.util.spec_from_file_location(
    "evaluate_blackbody", pathlib.Path(__file__).with_name("Evaluate-Blackbody.py"))
bb = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(bb)

PLANCK_H = 6.62607015e-34
LIGHT_C = 299792458.0
BOLTZMANN_K = 1.380649e-23
LUMINOUS_EFFICACY = 683.002
SCENE_LIMIT = 20000.0
REC709 = ((0.64, 0.33), (0.30, 0.60), (0.15, 0.06))


def rgb_to_xyz(primaries, white):
    columns = [bb.xy_to_xyz(p) for p in primaries]
    m = [[columns[c][r] for c in range(3)] for r in range(3)]
    scale = bb.mat_vec(bb.mat_inverse(m), bb.xy_to_xyz(white))
    return [[m[r][c] * scale[c] for c in range(3)] for r in range(3)]


REC709_TO_ACESCG = bb.mat_mul(bb.XYZ_D65_TO_ACESCG, rgb_to_xyz(REC709, bb.D65))


def decode_srgb(value):
    return value / 12.92 if value <= 0.04045 else ((value + 0.055) / 1.055) ** 2.4


def luminance(acescg):
    return sum(bb.AP1_TO_XYZ[1][c] * acescg[c] for c in range(3))


def blackbody_nits(reference, kelvin):
    total = 0.0
    for row in reference.tables["cie1931"]:   # 1 nm steps; V(lambda) is its y-bar
        metres = row[0] * 1.0e-9
        radiance = (2.0 * PLANCK_H * LIGHT_C ** 2 / metres ** 5 /
                    math.expm1(PLANCK_H * LIGHT_C / (metres * BOLTZMANN_K * kelvin)))
        total += radiance * 1.0e-9 * row[2]
    return LUMINOUS_EFFICACY * total


def expected(reference, panel, observer, variant, nits_to_scene):
    factor = panel["authored_factor_linear_rec709"]
    strength = panel["authored_strength"]
    texture = [decode_srgb(c / 255.0) for c in panel["texture_srgb"]] \
        if "texture_srgb" in panel else [1.0, 1.0, 1.0]
    if variant == "off" or panel["mode"] == 0:
        return bb.mat_vec(REC709_TO_ACESCG, [factor[c] * strength * texture[c] for c in range(3)])
    colour = reference.color(panel["kelvin"], 0.0, observer)
    mask = luminance(bb.mat_vec(REC709_TO_ACESCG, texture))
    if panel["mode"] == 1:
        scale = luminance(bb.mat_vec(REC709_TO_ACESCG, factor)) * strength
    else:
        scale = min(blackbody_nits(reference, panel["kelvin"]) * panel["emissivity"] *
                    nits_to_scene, SCENE_LIMIT)
    return [c * scale * mask for c in colour]


def evaluate(manifest, reference, name, observer, variant, directory):
    evaluation = manifest["fixtures"][0]["emission_evaluation"]
    image = bb.first_pfm(directory)
    rows = []
    for panel in evaluation["panels"]:
        measured = image.mean(panel["rect_px"], 32)
        truth = expected(reference, panel, observer, variant, evaluation["nits_to_scene"])
        scale = max(max(truth), 1.0e-9)
        rows.append({
            "panel": panel["name"], "reference": truth, "measured": measured,
            "relative_error": max(abs(measured[c] - truth[c]) for c in range(3)) / scale,
        })
    return {"run": name, "observer": observer, "variant": variant, "panels": rows,
            "max_relative_error": max(row["relative_error"] for row in rows)}


def markdown(results):
    lines = ["# Temperature emission: GPU result against an independent reference", "",
             "Each panel's scene-linear mean against what its settings say it should emit.",
             "The error is the largest channel difference over the panel's largest channel.", "",
             "| Run | Observer | Emission edits | Largest relative error |", "|---|---|---|---|"]
    for result in results:
        lines.append(f"| {result['run']} | {result['observer']} | {result['variant']} | "
                     f"{100.0 * result['max_relative_error']:.3f}% |")
    for result in results:
        lines += ["", f"## {result['run']} ({result['observer']}, edits {result['variant']})", "",
                  "| Panel | Reference R, G, B | Measured R, G, B | Relative error |",
                  "|---|---|---|---|"]
        for row in result["panels"]:
            lines.append("| {} | {} | {} | {:.3f}% |".format(
                row["panel"], ", ".join(f"{v:.5g}" for v in row["reference"]),
                ", ".join(f"{v:.5g}" for v in row["measured"]), 100.0 * row["relative_error"]))
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--cie-directory", required=True)
    parser.add_argument("--run", action="append", default=[],
                        help="name=observer:on|off:directory holding the capture")
    parser.add_argument("--out")
    parser.add_argument("--json")
    arguments = parser.parse_args()
    manifest = json.loads(pathlib.Path(arguments.manifest).read_text(encoding="utf-8"))
    reference = bb.Reference(arguments.cie_directory)
    results = []
    for run in arguments.run:
        name, rest = run.split("=", 1)
        observer, variant, directory = rest.split(":", 2)
        results.append(evaluate(manifest, reference, name, observer, variant, directory))
    text = markdown(results)
    if arguments.out:
        pathlib.Path(arguments.out).write_text(text, encoding="utf-8", newline="\n")
    if arguments.json:
        pathlib.Path(arguments.json).write_text(json.dumps(results, indent=1) + "\n",
                                                encoding="utf-8", newline="\n")
    print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
