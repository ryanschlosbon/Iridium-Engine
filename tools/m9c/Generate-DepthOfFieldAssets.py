#!/usr/bin/env python3
"""M9c C8b: generates the engine-authored depth-of-field fixture.

Writes, under assets/benchmarks/m9c/:
  * dof_lab.gltf (embedded buffers, the M9 procedural textures only) and its deterministic
    .iridium.meta sidecar;
  * dof-manifest.v1.json, the benchmark manifest (composition scene factory).

DOF-lab is a still scene laid out in depth along the camera's view (-z, 40-degree vertical
field of view, camera 8 m in front of the origin), so one view serves every lens case:
  * 1.2 m: a thin pole (4 cm) crossing the car's left edge, and a thin rail above it
    (near-field bleed over a sharp edge, thin near structures);
  * 6 m: the M9c car body (sharp edges, dark windows, red paint);
  * 9 m: the M9 grille (8 mm and 3 mm bars) and, across it, wires down to 0.5 mm (thin
    structures in the far field);
  * 15 m: a 9 x 3 grid of tiny emissive spheres, 64, 512 and 4096 nits, about 4, 2.4 and
    1.2 px across at native 4K (specular-class highlights: bokeh shape and energy);
  * 20 m: a dark matte wall, so the highlights' discs read against near-black.
Lens cases (tools/m9c/Run-DepthOfFieldEvaluation.ps1): focus on the car, on the pole, on the
highlights.

Everything is engine-authored and reuses tools/m9c/Generate-MotionAssets.py (car body,
posts) and through it tools/m9/Generate-TemporalAssets.py (geometry, glTF and sidecar
writers). Output is byte-identical between runs.

    python tools/m9c/Generate-DepthOfFieldAssets.py          # write
    python tools/m9c/Generate-DepthOfFieldAssets.py --check  # verify the tracked files
"""

import importlib.util
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
_SPEC = importlib.util.spec_from_file_location(
    "m9c_motion_generator", ROOT / "tools" / "m9c" / "Generate-MotionAssets.py")
motion = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(motion)
g = motion.g

OUT_DIR = ROOT / "assets" / "benchmarks" / "m9c"
MANIFEST_NAME = "dof-manifest.v1.json"
GENERATOR = "Iridium Engine M9c C8b deterministic depth-of-field fixture generator v1"
g.GENERATOR = GENERATOR  # build_gltf stamps the asset generator from the module global

# Sidecar GUID file ordinal: clear of the M9 set (1-11) and the motion fixtures (0x60-).
FILE_ORDINAL = 0x70


def node_dark_wall():
    """30 m x 8 m dark matte wall, pivot at the bottom centre, facing +z."""
    p = g.Prim()
    p.box((0.0, 4.0, 0.0), (30.0, 8.0, 0.2))
    return {"dark_matte": p}


def node_far_highlights():
    """9 x 3 tiny emissive spheres, 0.35 m apart (about 69 px at 15 m, so discs up to
    about 30 px radius stay apart): rows of 64, 512 and 4096 nits, radius 10, 6 and 3 mm,
    3.4-4.1 m up (above the grille's sightline from the camera)."""
    out = {"highlight_64": g.Prim(), "highlight_512": g.Prim(), "highlight_4096": g.Prim()}
    rows = [(0.010, "highlight_64"), (0.006, "highlight_512"), (0.003, "highlight_4096")]
    for row, (radius, key) in enumerate(rows):
        for column in range(9):
            out[key].sphere((-1.4 + 0.35 * column, 4.1 - 0.35 * row, 0.0), radius, 8, 16)
    return out


def node_near_pole():
    """A 4 cm pole 3 m tall and a 2 cm rail 1.6 m up reaching left from it, pivot at the
    ground."""
    pole, rail = g.Prim(), g.Prim()
    pole.box((0.0, 1.5, 0.0), (0.04, 3.0, 0.04))
    rail.box((-0.6, 1.6, 0.0), (1.2, 0.02, 0.02))
    return {"prop_white": pole, "prop_yellow": rail}


g.NODES.update({"dark_wall": node_dark_wall, "far_highlights": node_far_highlights,
                "near_pole": node_near_pole})

CAMERA_Z = 8.0

FIXTURE = {
    "key": "DOF-lab", "id": "m9c_dof_lab_v1", "file": "dof_lab.gltf",
    "nodes": ["ground_tile", "dark_wall", "far_highlights", "fence", "wires", "car_body",
              "near_pole"],
    "entities": [
        g.entity("ground", 0),
        g.entity("wall", 1, [0.0, 0.0, CAMERA_Z - 20.0]),
        g.entity("highlights", 2, [0.0, 0.0, CAMERA_Z - 15.0]),
        g.entity("grille", 3, [-2.2, 0.0, CAMERA_Z - 9.0]),
        g.entity("wires", 4, [-2.2, -1.9, CAMERA_Z - 9.0]),
        g.entity("car", 5, [1.5, 0.0, CAMERA_Z - 6.0]),
        g.entity("pole", 6, [-0.1, 0.0, CAMERA_Z - 1.2]),
    ],
    "camera": g.camera("m9c_dof_lab_camera_v1", [0.0, 1.3, CAMERA_Z], [0.0, 1.2, 0.0]),
    "environment": [0.02, 0.022, 0.026],
    "lights": [g.sun(3000.0)],   # dusk: the highlights stand 2-140x above the wall
    "expected": [
        "A still view down -z: a thin pole and rail 1.2 m away cross the car body's left edge (6 m); a grille and fine wires at 9 m; a grid of tiny 64/512/4096-nit highlights at 15 m before a dark wall at 20 m.",
        "Focused on the car, the pole and rail blur over the car's sharp edge and stay see-through at their own edges; the highlights become aperture-shaped discs of the same total energy.",
        "Focused on the pole, everything behind blurs; the pole stays crisp with no halo of background over it. Focused on the highlights, they stay points and the near pole blurs heavily over the scene.",
    ],
}


def generate():
    fixture = FIXTURE
    gltf, material_keys, primitive_keys, image_count = g.build_gltf(fixture["key"], fixture["nodes"])
    sidecar_name = fixture["file"] + ".iridium.meta"
    sidecar = g.build_sidecar(FILE_ORDINAL, fixture["file"], material_keys, primitive_keys,
                              image_count)
    sidecar = sidecar.replace(b'"m9-g6b-fixture"', b'"m9c-c8b-fixture"')
    record = {
        "id": fixture["id"],
        "revision": 1,
        "required": True,
        "source_asset": fixture["file"],
        "environment": {"kind": "procedural_constant", "constant_linear_rgb": fixture["environment"]},
        "camera": fixture["camera"],
        "scene_factory": {"kind": "composition", "entities": fixture["entities"]},
        "lights": fixture["lights"],
        "output_label": fixture["id"],
        "warmup_frames": 120,
        "measured_frames": 600,
        "content_files": [
            {"path": fixture["file"], "sha256": g.sha256_bytes(gltf)},
            {"path": sidecar_name, "sha256": g.sha256_bytes(sidecar)},
        ],
        "expected_behavior": fixture["expected"],
        "unavailable_capabilities": [],
    }
    manifest = {"schema_version": 1, "generator": GENERATOR, "fixtures": [record]}
    return {fixture["file"]: gltf, sidecar_name: sidecar,
            MANIFEST_NAME: (json.dumps(manifest, indent=2) + "\n").encode("ascii")}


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
        print(f"{len(data):>9} {g.sha256_bytes(data)[:16]} {path.relative_to(ROOT).as_posix()}")
    if check:
        print("up to date" if mismatches == 0 else f"{mismatches} file(s) differ")
        return 1 if mismatches else 0
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
