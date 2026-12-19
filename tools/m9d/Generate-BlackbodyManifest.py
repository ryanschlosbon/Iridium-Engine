"""M9d D4: writes assets/benchmarks/m9d/blackbody-manifest.v1.json.

Each fixture shows the wide-gamut chart model (tools/m9d/Generate-GamutAssets.py) front
on, lit by one directional light and nothing else. One fixture has an RGB white light;
the others have a light whose colour comes from a temperature, some with a tint. A lit
surface's scene-linear value is linear in the light's colour, so a temperature fixture
divided by the white fixture, channel by channel, is that light's colour, whatever the
surface. tools/m9d/Run-BlackbodyEvaluation.ps1 captures them and
tools/m9d/Evaluate-Blackbody.py compares the result with its own integration of
Planck's law.

    python tools/m9d/Generate-BlackbodyManifest.py [--check]
"""
import argparse
import copy
import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = ROOT / "assets/benchmarks/m9d/gamut-manifest.v1.json"
TARGET = ROOT / "assets/benchmarks/m9d/blackbody-manifest.v1.json"

# (kelvin, duv). The range lights offer is 1,000-40,000 K.
LIGHTS = [
    (1000, 0.0), (1500, 0.0), (1900, 0.0), (2700, 0.0), (3200, 0.0), (4500, 0.0),
    (5600, 0.0), (6504, 0.0), (6504, 0.0032), (8000, 0.0), (12000, 0.0), (20000, 0.0),
    (40000, 0.0), (3200, 0.01), (3200, -0.01), (5600, 0.006), (2000, -0.02),
]
ILLUMINANCE_LUX = 1000.0


def fixture_id(kelvin, duv):
    if duv == 0.0:
        return f"m9d_light_{kelvin}k_v1"
    sign = "p" if duv > 0 else "m"
    return f"m9d_light_{kelvin}k_{sign}{round(abs(duv) * 10000):04d}_v1"


def light(extra):
    return dict({"type": "directional", "position": [0.0, 0.0, 0.0],
                 # A light's emission axis is +Z; the charts face +Z, so it turns round.
                 "rotation_degrees": [0.0, 180.0, 0.0]}, **extra,
                **{"illuminance_lux": ILLUMINANCE_LUX, "range_meters": 1.0,
                   "casts_shadows": False, "priority": 0})


def build():
    source = json.loads(SOURCE.read_text(encoding="utf-8"))
    template = source["fixtures"][0]
    charts = template["gamut_evaluation"]["charts"]
    # The neutral patches of the lit row: every channel is well above zero.
    patches = [{"gamut": chart["gamut"], "code": patch["code"], "rect_px": patch["rect_px"]}
               for chart in charts if chart["row"] == "albedo"
               for patch in chart["patches"] if patch["code"] in ([128, 128, 128], [255, 255, 255])]

    def fixture(identifier, light_fields, behavior):
        result = copy.deepcopy(template)
        del result["gamut_evaluation"]
        result["id"] = identifier
        result["output_label"] = identifier
        result["camera"]["id"] = "m9d_blackbody_cam_v1"
        result["lights"] = [light(light_fields)]
        result["expected_behavior"] = behavior
        return result

    fixtures = [fixture("m9d_light_rgb_white_v1", {"color_linear_rec709": [1.0, 1.0, 1.0]},
                        ["The reference: an RGB white light of the same illuminance."])]
    for kelvin, duv in LIGHTS:
        fields = {"color_temperature_kelvin": float(kelvin)}
        if duv != 0.0:
            fields["color_tint_duv"] = duv
        fixtures.append(fixture(fixture_id(kelvin, duv), fields, [
            f"A {kelvin} K light" + (f" with a tint of {duv:+.4f} Duv" if duv else "") +
            ": each lit neutral patch, divided by the same patch under the RGB white "
            "light, is the blackbody colour in ACEScg at luminance 1."]))
    return {
        "schema_version": 1,
        "generator": "Iridium M9d blackbody light fixtures (tools/m9d/Generate-BlackbodyManifest.py)",
        "fixtures": fixtures,
        "blackbody_evaluation": {
            "schema": "iridium.m9d.blackbody_lights.v1",
            "resolution": template["gamut_evaluation"]["resolution"],
            "reference_fixture": "m9d_light_rgb_white_v1",
            "sidecar": template["gamut_evaluation"]["sidecars"]["tagged"],
            "source_asset": template["source_asset"],
            "warmup_frames": template["warmup_frames"],
            "convention": "Pixel rectangles are [x0, y0, x1, y1), origin top-left, in the "
                          "scene-linear capture.",
            "lights": [{"fixture": fixture_id(k, d), "kelvin": k, "duv": d} for k, d in LIGHTS],
            "patches": patches,
        },
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true",
                        help="fail if the tracked file differs from what would be written")
    arguments = parser.parse_args()
    text = json.dumps(build(), indent=1) + "\n"
    if arguments.check:
        if TARGET.read_text(encoding="utf-8") != text:
            print("blackbody-manifest.v1.json is out of date", file=sys.stderr)
            return 1
        print("blackbody-manifest.v1.json is up to date")
        return 0
    TARGET.write_text(text, encoding="utf-8", newline="\n")
    print(f"wrote {TARGET.relative_to(ROOT)} ({len(LIGHTS) + 1} fixtures)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
