"""M9d D5: scores thin-film captures against an independent spectral reference.

The fixture (assets/benchmarks/m9d/thin-film-manifest.v1.json) lights film-coated
panels head-on. Light, normal and (nearly) view line up, so a panel's highlight is
proportional to the reflectance its specular lobe has at that angle. Dividing a
capture, pixel by pixel, by the capture with thin films turned off (the same shader
with the film skipped) leaves the film's reflectance over the base's F0.

That is compared with a reference computed here, with no engine code: the exact Airy
reflectance of the film, both polarisations, at every nanometre, integrated under the
CIE D65 illuminant from the CIE tables and converted to ACEScg, at each sampled
pixel's own view angle.

    python -I tools/m9d/Evaluate-ThinFilm.py --manifest M --cie-directory D \
        --baseline DIR_WITH_FILMS_OFF \
        --run name=cie1931:spectral:1.0:directory ... --out summary.md --json summary.json

A run is name=observer:model:strength:directory; model is spectral or cosine.
"""
import argparse
import importlib.util
import json
import math
import pathlib
import struct
import sys

_spec = importlib.util.spec_from_file_location(
    "evaluate_blackbody", pathlib.Path(__file__).with_name("Evaluate-Blackbody.py"))
bb = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(bb)

SAMPLES = 6   # per axis, per panel


class Spectral:
    """Reflectance spectrum to ACEScg under D65: a flat reflectance of 1 is white."""

    def __init__(self, directory):
        directory = pathlib.Path(directory)
        tables = {"cie1931": "CIE_xyz_1931_2deg.csv", "cie2015": "CIE_cfb_stv_2deg.csv"}
        d65 = {int(row[0]): row[1] for row in bb.Reference.read(directory / "CIE_std_illum_D65.csv")}
        self.weights = {}
        for name, file in tables.items():
            rows = bb.Reference.read(directory / file)
            weighted = [(row[0], [d65[int(row[0])] * row[1 + c] for c in range(3)]) for row in rows]
            total_y = sum(w[1] for _, w in weighted)
            white = [sum(w[c] for _, w in weighted) / total_y for c in range(3)]
            matrix = bb.mat_mul(bb.mat_inverse(bb.AP1_TO_XYZ),
                                bb.bradford(white, bb.xy_to_xyz(bb.ACES_WHITE)))
            self.weights[name] = [(lam, bb.mat_vec(matrix, [v / total_y for v in w]))
                                  for lam, w in weighted]

    def color(self, observer, reflectance):
        result = [0.0, 0.0, 0.0]
        for wavelength, weight in self.weights[observer]:
            value = reflectance(wavelength)
            for c in range(3):
                result[c] += value * weight[c]
        return result


def airy(wavelength, film_ior, thickness, cosine, base_f0):
    root = math.sqrt(min(max(base_f0, 0.0), 0.9999))
    n2, n3 = max(film_ior, 1.0), (1.0 + root) / (1.0 - root)
    sin_squared = 1.0 - cosine * cosine
    cos2 = math.sqrt(1.0 - sin_squared / (n2 * n2))
    cos3 = math.sqrt(1.0 - sin_squared / (n3 * n3))
    phase = 2.0 * math.pi * 2.0 * n2 * thickness * cos2 / wavelength

    def one(a, b):
        cross = 2.0 * a * b * math.cos(phase)
        return (a * a + b * b + cross) / (1.0 + a * a * b * b + cross)
    s = one((cosine - n2 * cos2) / (cosine + n2 * cos2), (n2 * cos2 - n3 * cos3) / (n2 * cos2 + n3 * cos3))
    p = one((n2 * cosine - cos2) / (n2 * cosine + cos2), (n3 * cos2 - n2 * cos3) / (n3 * cos2 + n2 * cos3))
    return 0.5 * (s + p)


def legacy_tint(film_ior, thickness, cosine):
    return [min(max(0.5 + 0.5 * math.cos(4.0 * math.pi * max(film_ior, 1.0) * thickness *
                                         cosine / wavelength), 0.0), 1.0)
            for wavelength in (650.0, 510.0, 475.0)]


class Pfm:
    def __init__(self, path):
        with open(path, "rb") as handle:
            kind = handle.readline().strip()
            self.width, self.height = map(int, handle.readline().split())
            scale = float(handle.readline())
            self.channels = 3 if kind == b"PF" else 1
            self.order = "<" if scale < 0 else ">"
            self.data = handle.read()

    def pixel(self, x, y):
        row = self.height - 1 - y   # PFM rows run bottom to top
        offset = (row * self.width + x) * self.channels * 4
        return struct.unpack(self.order + "fff", self.data[offset:offset + 12])


def first_pfm(directory):
    images = sorted(pathlib.Path(directory).glob("*.pfm"))
    if not images:
        raise SystemExit(f"no capture in {directory}")
    return Pfm(images[0])


def sample_points(evaluation, rect):
    """Pixel centres inside the panel and the cosine of the view angle at each."""
    width, height = evaluation["resolution"]
    distance = evaluation["camera_position"][2]
    scale = (height / 2.0) / (distance * math.tan(math.radians(evaluation["vertical_fov_degrees"] / 2.0)))
    x0, y0, x1, y1 = rect
    points = []
    for j in range(SAMPLES):
        for i in range(SAMPLES):
            px = x0 + int((i + 0.5) * (x1 - x0) / SAMPLES)
            py = y0 + int((j + 0.5) * (y1 - y0) / SAMPLES)
            wx, wy = (px + 0.5 - width / 2.0) / scale, (height / 2.0 - py - 0.5) / scale
            points.append((px, py, distance / math.sqrt(wx * wx + wy * wy + distance * distance)))
    return points


def evaluate(manifest, spectral, baseline, name, observer, model, strength, directory):
    evaluation = manifest["fixtures"][0]["thin_film_evaluation"]
    image = first_pfm(directory)
    rows = []
    for panel in evaluation["panels"]:
        f0 = panel["base_f0"]
        measured, truth = [0.0, 0.0, 0.0], [0.0, 0.0, 0.0]
        points = sample_points(evaluation, panel["rect_px"])
        for px, py, cosine in points:
            with_film, without = image.pixel(px, py), baseline.pixel(px, py)
            if model == "cosine":
                film = legacy_tint(panel["film_ior"], panel["thickness_nm"], cosine)
            else:
                film = spectral.color(observer, lambda w: airy(
                    w, panel["film_ior"], panel["thickness_nm"], cosine, f0))
            for c in range(3):
                measured[c] += with_film[c] / without[c] * f0 / len(points)
                truth[c] += (f0 + (film[c] - f0) * strength) / len(points)
        rows.append({"panel": panel["name"], "reference": truth, "measured": measured,
                     "error": max(abs(measured[c] - truth[c]) for c in range(3))})
    return {"run": name, "observer": observer, "model": model, "strength": strength,
            "panels": rows, "max_error": max(row["error"] for row in rows),
            "mean_error": sum(row["error"] for row in rows) / len(rows)}


def markdown(results):
    lines = ["# Thin film: GPU result against an independent spectral reference", "",
             "The reflectance each panel's specular lobe has, in ACEScg (1 is white): the",
             "capture divided by the capture with thin films off, times the base's F0. The",
             "reference is the Airy formula at every nanometre under CIE D65 (for the cosine",
             "model: the three-cosine tint itself, to check the diagnostic path).", "",
             "| Run | Observer | Model | Strength | Largest error | Mean error |",
             "|---|---|---|---|---|---|"]
    for result in results:
        lines.append(f"| {result['run']} | {result['observer']} | {result['model']} | "
                     f"{result['strength']:g} | {result['max_error']:.4f} | {result['mean_error']:.4f} |")
    for result in results:
        lines += ["", f"## {result['run']}", "",
                  "| Panel | Reference R, G, B | Measured R, G, B | Error |", "|---|---|---|---|"]
        for row in result["panels"]:
            lines.append("| {} | {} | {} | {:.4f} |".format(
                row["panel"], ", ".join(f"{v:.4f}" for v in row["reference"]),
                ", ".join(f"{v:.4f}" for v in row["measured"]), row["error"]))
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--cie-directory", required=True)
    parser.add_argument("--baseline", required=True,
                        help="directory holding the capture with thin films off")
    parser.add_argument("--run", action="append", default=[],
                        help="name=observer:model:strength:directory")
    parser.add_argument("--out")
    parser.add_argument("--json")
    arguments = parser.parse_args()
    manifest = json.loads(pathlib.Path(arguments.manifest).read_text(encoding="utf-8"))
    spectral = Spectral(arguments.cie_directory)
    baseline = first_pfm(arguments.baseline)
    results = []
    for run in arguments.run:
        name, rest = run.split("=", 1)
        observer, model, strength, directory = rest.split(":", 3)
        results.append(evaluate(manifest, spectral, baseline, name, observer, model,
                                float(strength), directory))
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
