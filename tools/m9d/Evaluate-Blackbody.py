"""M9d D4: scores blackbody light captures against an independent reference.

For each run (a set of scene-linear captures of the fixtures in
assets/benchmarks/m9d/blackbody-manifest.v1.json under one observer and opaque path):
every lit neutral patch under a temperature light is divided, channel by channel, by
the same patch under the RGB white light. That ratio is the light's colour as the GPU
shaded it. It is compared with a reference computed here from the CIE tables and
Planck's law, which shares no code with the engine:

    spectrum -> XYZ under the observer -> (CIE 2015 only: Bradford scaling that maps the
    D65 spectrum as that observer sees it onto the D65 spectrum as CIE 1931 sees it)
    -> Bradford D65 to the ACES white -> AP1 -> scaled to luminance 1.

A tint moves the chromaticity in CIE 1960 (u, v) at right angles to the locus.

    python -I tools/m9d/Evaluate-Blackbody.py --manifest M --cie-directory D \
        --run name=cie1931:directory ... --out summary.md --json summary.json
"""
import argparse
import csv
import json
import math
import pathlib
import struct
import sys

C2 = 1.438776877e-2   # second radiation constant, m K (exact SI)
D65 = (0.3127, 0.3290)
ACES_WHITE = (0.32168, 0.33767)
AP1 = ((0.713, 0.293), (0.165, 0.830), (0.128, 0.044))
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


def bradford(source_xyz, destination_xyz):
    s = mat_vec(BRADFORD, source_xyz)
    d = mat_vec(BRADFORD, destination_xyz)
    scale = [[d[0] / s[0], 0, 0], [0, d[1] / s[1], 0], [0, 0, d[2] / s[2]]]
    return mat_mul(mat_inverse(BRADFORD), mat_mul(scale, BRADFORD))


def ap1_to_xyz():
    columns = [xy_to_xyz(p) for p in AP1]
    m = [[columns[c][r] for c in range(3)] for r in range(3)]
    scale = mat_vec(mat_inverse(m), xy_to_xyz(ACES_WHITE))
    return [[m[r][c] * scale[c] for c in range(3)] for r in range(3)]


AP1_TO_XYZ = ap1_to_xyz()
XYZ_D65_TO_ACESCG = mat_mul(mat_inverse(AP1_TO_XYZ),
                            bradford(xy_to_xyz(D65), xy_to_xyz(ACES_WHITE)))


class Reference:
    def __init__(self, directory):
        directory = pathlib.Path(directory)
        self.tables = {
            "cie1931": self.read(directory / "CIE_xyz_1931_2deg.csv"),
            "cie2015": self.read(directory / "CIE_cfb_stv_2deg.csv"),
        }
        d65 = {int(row[0]): row[1] for row in self.read(directory / "CIE_std_illum_D65.csv")}
        whites = {}
        for name, table in self.tables.items():
            xyz = [sum(d65[int(row[0])] * row[1 + c] for row in table) for c in range(3)]
            whites[name] = [v / xyz[1] for v in xyz]
        self.to_cie1931 = {
            "cie1931": [[1, 0, 0], [0, 1, 0], [0, 0, 1]],
            "cie2015": bradford(whites["cie2015"], whites["cie1931"]),
        }

    @staticmethod
    def read(path):
        with open(path, newline="") as handle:
            return [[float(v) for v in row] for row in csv.reader(handle) if row]

    def xy(self, kelvin, observer):
        xyz = [0.0, 0.0, 0.0]
        for row in self.tables[observer]:
            metres = row[0] * 1.0e-9
            radiance = 1.0 / (metres ** 5 * math.expm1(C2 / (metres * kelvin)))
            for c in range(3):
                xyz[c] += radiance * row[1 + c]
        total = sum(xyz)
        return xyz[0] / total, xyz[1] / total

    def color(self, kelvin, duv, observer):
        x, y = self.xy(kelvin, observer)
        if duv != 0.0:
            def uv(point):
                d = -2.0 * point[0] + 12.0 * point[1] + 3.0
                return 4.0 * point[0] / d, 6.0 * point[1] / d
            u, v = uv((x, y))
            hot, cold = uv(self.xy(kelvin * 1.001, observer)), uv(self.xy(kelvin / 1.001, observer))
            du, dv = hot[0] - cold[0], hot[1] - cold[1]
            length = math.hypot(du, dv)
            u, v = u + duv * dv / length, v - duv * du / length
            d = 2.0 * u - 8.0 * v + 4.0
            x, y = 3.0 * u / d, 2.0 * v / d
        xyz = mat_vec(self.to_cie1931[observer], xy_to_xyz((x, y)))
        rgb = [max(v, 0.0) for v in mat_vec(XYZ_D65_TO_ACESCG, xyz)]
        luminance = sum(AP1_TO_XYZ[1][c] * rgb[c] for c in range(3))
        return [v / luminance for v in rgb]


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


def first_pfm(directory):
    images = sorted(pathlib.Path(directory).glob("*.pfm"))
    if not images:
        raise SystemExit(f"no capture in {directory}")
    return Pfm(images[0])


def evaluate(manifest, reference, name, observer, directory):
    evaluation = manifest["blackbody_evaluation"]
    patches = evaluation["patches"]
    white = first_pfm(pathlib.Path(directory) / evaluation["reference_fixture"])
    white_means = [white.mean(patch["rect_px"], 24) for patch in patches]
    rows = []
    for light in evaluation["lights"]:
        image = first_pfm(pathlib.Path(directory) / light["fixture"])
        ratios = []
        for patch, base in zip(patches, white_means):
            mean = image.mean(patch["rect_px"], 24)
            ratios.append([mean[c] / base[c] for c in range(3)])
        measured = [sum(r[c] for r in ratios) / len(ratios) for c in range(3)]
        spread = max(abs(r[c] - measured[c]) for r in ratios for c in range(3))
        truth = reference.color(light["kelvin"], light["duv"], observer)
        rows.append({
            "kelvin": light["kelvin"], "duv": light["duv"], "reference": truth,
            "measured": measured, "patch_spread": spread,
            "error": max(abs(measured[c] - truth[c]) for c in range(3)),
            "relative_error": max(abs(measured[c] - truth[c]) / truth[c]
                                  for c in range(3) if truth[c] > 0.02),
        })
    return {"run": name, "observer": observer, "lights": rows,
            "max_error": max(row["error"] for row in rows),
            "max_relative_error": max(row["relative_error"] for row in rows),
            "max_patch_spread": max(row["patch_spread"] for row in rows)}


def markdown(results):
    lines = ["# Blackbody lights: GPU result against an independent reference", "",
             "The light's colour as shaded (a lit neutral patch divided by the same patch under",
             "an RGB white light), against Planck's law integrated here from the CIE tables.",
             "Colours are ACEScg at luminance 1.", "",
             "| Run | Observer | Largest error | Largest relative error | Spread across patches |",
             "|---|---|---|---|---|"]
    for result in results:
        lines.append(f"| {result['run']} | {result['observer']} | {result['max_error']:.5f} | "
                     f"{100.0 * result['max_relative_error']:.3f}% | {result['max_patch_spread']:.5f} |")
    for result in results:
        lines += ["", f"## {result['run']} ({result['observer']})", "",
                  "| Kelvin | Duv | Reference R, G, B | Measured R, G, B | Error |", "|---|---|---|---|---|"]
        for row in result["lights"]:
            lines.append("| {} | {:+.4f} | {} | {} | {:.5f} |".format(
                row["kelvin"], row["duv"],
                ", ".join(f"{v:.5f}" for v in row["reference"]),
                ", ".join(f"{v:.5f}" for v in row["measured"]), row["error"]))
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--cie-directory", required=True)
    parser.add_argument("--run", action="append", default=[],
                        help="name=observer:directory holding one capture folder per fixture")
    parser.add_argument("--reference-only", action="store_true",
                        help="print the reference colours and exit")
    parser.add_argument("--out")
    parser.add_argument("--json")
    arguments = parser.parse_args()
    manifest = json.loads(pathlib.Path(arguments.manifest).read_text(encoding="utf-8"))
    reference = Reference(arguments.cie_directory)
    if arguments.reference_only:
        for light in manifest["blackbody_evaluation"]["lights"]:
            for observer in ("cie1931", "cie2015"):
                colour = reference.color(light["kelvin"], light["duv"], observer)
                print(light["kelvin"], light["duv"], observer, " ".join(f"{v:.6f}" for v in colour))
        return 0
    results = []
    for run in arguments.run:
        name, rest = run.split("=", 1)
        observer, directory = rest.split(":", 1)
        results.append(evaluate(manifest, reference, name, observer, directory))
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
