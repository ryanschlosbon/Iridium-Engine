"""M9d D5: fits the eye's response for thin-film interference and writes the constants.

A thin film's reflectance is a sum of cosines in the optical path difference D:

    R(lambda) = C0 + 2 * sum_m C_m * cos(2 pi m D / lambda)

so the film's colour needs, per colour channel, the cosine transform of the eye's
response under the reference illuminant:

    W(D) = integral of w(lambda) * cos(2 pi D / lambda) d lambda

with w the response weights (illuminant times colour matching function, scaled so a
reflectance of 1 at every wavelength is white). Following Belcour and Barla (2017),
each response is fitted as a sum of Gaussians in wavenumber, whose transform is known
in closed form: a Gaussian envelope times a cosine. The fit here is our own, made from
the CIE tables in src/renderer/color/cie under the CIE D65 illuminant, for both
observers, with three Gaussians per response (nine in all) and the matrix to ACEScg
folded into each Gaussian's weight. No third-party code or constants are used.

Outputs (identical numbers, generated together):
    src/material/ThinFilmSensitivityData.h
    assets/shaders/include/thin_film_data.glsl

    python tools/color/FitThinFilmSensitivity.py           fit and write
    python tools/color/FitThinFilmSensitivity.py --check   verify the written constants
                                                           against the CIE tables
"""
import argparse
import csv
import math
import pathlib
import re
import sys

import numpy as np

REPO = pathlib.Path(__file__).resolve().parents[2]
CIE = REPO / "src" / "renderer" / "color" / "cie"
HEADER = REPO / "src" / "material" / "ThinFilmSensitivityData.h"
GLSL = REPO / "assets" / "shaders" / "include" / "thin_film_data.glsl"

OBSERVERS = [("Cie1931", "CIE_xyz_1931_2deg.csv"), ("Cie2015", "CIE_cfb_stv_2deg.csv")]
GAUSSIANS_PER_RESPONSE = 3
# The largest optical path difference the fit is scored over, in nanometres. Beyond
# it the response has decayed to nothing: a thick film shows no colour.
SCORE_RANGE_NM = 8000.0
# What --check holds the written constants to: the largest error of W in ACEScg.
TOLERANCE = 0.02

BRADFORD = np.array([[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367],
                     [0.0389, -0.0685, 1.0296]])
ACES_WHITE = (0.32168, 0.33767)
AP1 = ((0.713, 0.293), (0.165, 0.830), (0.128, 0.044))


def read(name):
    with open(CIE / name, newline="") as handle:
        return np.array([[float(v) for v in row] for row in csv.reader(handle) if row])


def xy_to_xyz(xy):
    return np.array([xy[0] / xy[1], 1.0, (1.0 - xy[0] - xy[1]) / xy[1]])


def xyz_to_acescg(white_xyz):
    """XYZ relative to `white_xyz` to ACEScg: Bradford to the ACES white, then AP1."""
    columns = np.stack([xy_to_xyz(p) for p in AP1], 1)
    ap1_to_xyz = columns * np.linalg.solve(columns, xy_to_xyz(ACES_WHITE))
    source, destination = BRADFORD @ white_xyz, BRADFORD @ xy_to_xyz(ACES_WHITE)
    adaptation = np.linalg.inv(BRADFORD) @ np.diag(destination / source) @ BRADFORD
    return np.linalg.inv(ap1_to_xyz) @ adaptation


def response(table_name):
    """Wavelengths (nm), XYZ response weights under D65 (white Y = 1), white XYZ."""
    table = read(table_name)
    d65 = {int(row[0]): row[1] for row in read("CIE_std_illum_D65.csv")}
    wavelengths = table[:, 0]
    weights = table[:, 1:4] * np.array([d65[int(l)] for l in wavelengths])[:, None]
    weights = weights / weights[:, 1].sum()
    return wavelengths, weights, weights.sum(0)


def exact_transform(wavelengths, weights, path_nm):
    return np.stack([(weights * np.cos(2.0 * np.pi * d / wavelengths)[:, None]).sum(0)
                     for d in path_nm])


def gaussians(k, parameters):
    q = parameters.reshape(-1, 3)
    return (q[:, 0][None] * np.exp(-0.5 * ((k[:, None] - q[:, 1][None]) /
                                           np.exp(q[:, 2])[None]) ** 2)).sum(1)


def levenberg_marquardt(k, target, parameters):
    damping = 1.0e-2
    residual = gaussians(k, parameters) - target
    for _ in range(300):
        jacobian = np.zeros((len(k), len(parameters)))
        for i in range(len(parameters)):
            step = np.zeros_like(parameters)
            step[i] = 1.0e-6
            jacobian[:, i] = (gaussians(k, parameters + step) - target - residual) / 1.0e-6
        a, g = jacobian.T @ jacobian, jacobian.T @ residual
        try:
            step = np.linalg.solve(a + damping * (np.diag(np.diag(a)) +
                                                  1.0e-9 * np.eye(len(parameters))), -g)
        except np.linalg.LinAlgError:
            break
        step = np.clip(step, -0.5, 0.5)
        trial = gaussians(k, parameters + step) - target
        if np.isfinite(trial).all() and trial @ trial < residual @ residual:
            parameters, residual, damping = parameters + step, trial, max(damping * 0.3, 1.0e-9)
        else:
            damping *= 4.0
            if damping > 1.0e9:
                break
    return parameters, float(residual @ residual)


def fit_observer(table_name):
    """Returns rows of (weight r, g, b, centre per nm, decay per nm^2) and the error."""
    wavelengths, weights, white = response(table_name)
    to_acescg = xyz_to_acescg(white)
    # The response as a density over wavenumber (per micrometre), on a uniform grid.
    k = 1000.0 / wavelengths
    density = weights * (wavelengths ** 2 / 1000.0)[:, None]
    order = np.argsort(k)
    k, density = k[order], density[order]
    grid = np.linspace(k[0] - 0.4, k[-1] + 0.4, 700)
    random = np.random.default_rng(20261218)
    rows = []
    for channel in range(3):
        target = np.interp(grid, k, density[:, channel], left=0.0, right=0.0)
        best = None
        for _ in range(24):
            centre = random.uniform(1.4, 2.5, GAUSSIANS_PER_RESPONSE)
            amplitude = random.uniform(0.1, 1.0, GAUSSIANS_PER_RESPONSE) * target.max()
            log_width = np.log(random.uniform(0.05, 0.25, GAUSSIANS_PER_RESPONSE))
            parameters, cost = levenberg_marquardt(
                grid, target, np.stack([amplitude, centre, log_width], 1).ravel())
            if best is None or cost < best[1]:
                best = (parameters, cost)
        q = best[0].reshape(-1, 3)
        q = q[np.argsort(q[:, 1])]
        width = np.exp(q[:, 2])                              # per micrometre
        area = q[:, 0] * width * math.sqrt(2.0 * math.pi)    # the Gaussian's W(0)
        area *= white[channel] / area.sum()                  # a flat reflectance is white
        for a, centre, w in zip(area, q[:, 1], width):
            rows.append((*(to_acescg[:, channel] * a), centre * 1.0e-3,
                         2.0 * math.pi ** 2 * (w * 1.0e-3) ** 2))
    return np.array(rows), score(table_name, np.array(rows))


def evaluate(rows, path_nm):
    """W in ACEScg at each optical path difference."""
    envelope = np.exp(-rows[:, 4][None] * (path_nm ** 2)[:, None])
    wave = np.cos(2.0 * np.pi * rows[:, 3][None] * path_nm[:, None])
    return (envelope * wave) @ rows[:, 0:3]


def score(table_name, rows):
    wavelengths, weights, white = response(table_name)
    path = np.linspace(0.0, SCORE_RANGE_NM, 1601)
    exact = exact_transform(wavelengths, weights, path) @ xyz_to_acescg(white).T
    return float(np.abs(evaluate(rows, path) - exact).max())


def fmt(value):
    return f"{value:.9e}"


def write(fits):
    count = 3 * GAUSSIANS_PER_RESPONSE
    notice = [
        "Generated by tools/color/FitThinFilmSensitivity.py. Do not edit by hand.",
        "",
        "The eye's response for thin-film interference (M9d D5), as Gaussians in",
        "wavenumber fitted to the CIE tables in src/renderer/color/cie under the CIE D65",
        "illuminant. For an optical path difference D in nanometres:",
        "",
        "    W(D) = sum_i weight_i * exp(-decay_i * D * D) * cos(2 pi * centre_i * D)",
        "",
        "is the ACEScg colour of a reflectance cos(2 pi D / lambda). W(0) is (1, 1, 1).",
    ]
    header = ["// " + line if line else "//" for line in notice]
    header += ["#pragma once", "", "#include <array>", "", "namespace Iridium::ThinFilmData {", "",
               f"    inline constexpr int GaussianCount = {count};", "",
               "    struct Gaussian {", "        double weight[3];   // ACEScg",
               "        double centre;      // cycles per nanometre",
               "        double decay;       // per square nanometre", "    };", ""]
    glsl = ["// " + line if line else "//" for line in notice]
    glsl += ["#ifndef IRIDIUM_THIN_FILM_DATA_GLSL", "#define IRIDIUM_THIN_FILM_DATA_GLSL", "",
             f"const int IRIDIUM_THIN_FILM_GAUSSIANS = {count};", ""]
    for (name, _), (rows, error) in zip(OBSERVERS, fits):
        header.append(f"    // Largest error of W in ACEScg over 0 to {SCORE_RANGE_NM:.0f} nm: {error:.4f}.")
        header.append(f"    inline constexpr std::array<Gaussian, GaussianCount> {name}{{ {{")
        for row in rows:
            header.append("        { { " + ", ".join(fmt(v) for v in row[0:3]) + " }, " +
                          fmt(row[3]) + ", " + fmt(row[4]) + " },")
        header += ["    } };", ""]
        upper = name.upper()
        glsl.append(f"// Largest error of W in ACEScg over 0 to {SCORE_RANGE_NM:.0f} nm: {error:.4f}.")
        glsl.append(f"const vec3 IRIDIUM_THIN_FILM_WEIGHT_{upper}[{count}] = vec3[{count}](")
        glsl.append(",\n".join("    vec3(" + ", ".join(fmt(v) for v in row[0:3]) + ")" for row in rows) + ");")
        glsl.append(f"// x: centre in cycles per nanometre; y: decay per square nanometre.")
        glsl.append(f"const vec2 IRIDIUM_THIN_FILM_CENTRE_DECAY_{upper}[{count}] = vec2[{count}](")
        glsl.append(",\n".join("    vec2(" + fmt(row[3]) + ", " + fmt(row[4]) + ")" for row in rows) + ");")
        glsl.append("")
    header += ["} // namespace Iridium::ThinFilmData", ""]
    glsl += ["#endif", ""]
    HEADER.write_text("\n".join(header), encoding="utf-8", newline="\n")
    GLSL.write_text("\n".join(glsl), encoding="utf-8", newline="\n")


def parse_header():
    """The constants as written, per observer."""
    text = HEADER.read_text(encoding="utf-8")
    result = {}
    for name, _ in OBSERVERS:
        block = re.search(name + r"\{ \{(.*?)\} \};", text, re.S).group(1)
        numbers = [float(v) for v in re.findall(r"-?\d\.\d+e[+-]\d+", block)]
        result[name] = np.array(numbers).reshape(-1, 5)
    return result


def parse_glsl():
    text = GLSL.read_text(encoding="utf-8")
    result = {}
    for name, _ in OBSERVERS:
        upper = name.upper()
        weights = re.search(r"WEIGHT_" + upper + r"\[\d+\] = vec3\[\d+\]\((.*?)\);", text, re.S).group(1)
        centres = re.search(r"CENTRE_DECAY_" + upper + r"\[\d+\] = vec2\[\d+\]\((.*?)\);", text, re.S).group(1)
        w = np.array([float(v) for v in re.findall(r"-?\d\.\d+e[+-]\d+", weights)]).reshape(-1, 3)
        c = np.array([float(v) for v in re.findall(r"-?\d\.\d+e[+-]\d+", centres)]).reshape(-1, 2)
        result[name] = np.concatenate([w, c], 1)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true",
                        help="verify the written constants instead of fitting")
    arguments = parser.parse_args()
    if arguments.check:
        header, glsl = parse_header(), parse_glsl()
        status = 0
        for name, table in OBSERVERS:
            if header[name].shape != (3 * GAUSSIANS_PER_RESPONSE, 5) or \
                    not np.array_equal(header[name], glsl[name]):
                print(f"{name}: the C++ and GLSL constants differ", file=sys.stderr)
                status = 1
                continue
            error = score(table, header[name])
            white = evaluate(header[name], np.array([0.0]))[0]
            ok = error <= TOLERANCE and np.abs(white - 1.0).max() < 1.0e-6
            print(f"{name}: largest error {error:.4f} (limit {TOLERANCE}), "
                  f"W(0) = {white[0]:.7f}, {white[1]:.7f}, {white[2]:.7f}: {'ok' if ok else 'FAILED'}")
            status = status or (0 if ok else 1)
        return status
    fits = [fit_observer(table) for _, table in OBSERVERS]
    write(fits)
    for (name, _), (_, error) in zip(OBSERVERS, fits):
        print(f"{name}: largest error of W in ACEScg {error:.4f}")
    print(f"wrote {HEADER.relative_to(REPO)} and {GLSL.relative_to(REPO)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
