#!/usr/bin/env python3
"""Writes assets/m8-dense-manifest.v1.json: the M8 dense-geometry fixtures.

Each asset gets a far, a mid and a close camera, so a level-of-detail scheme has
to pick coarse, intermediate and full-detail geometry. Content is read in place
from the local asset library (iridium.local.json, or IRIDIUM_LOCAL_ASSET_ROOT; a
worktree falls back to the main checkout's file) and is never committed: the
manifest carries only root-relative paths and SHA-256 pins.

    python tools/m8/Generate-DenseManifest.py            # write the manifest
    python tools/m8/Generate-DenseManifest.py --check    # fail if it would change

Assets absent from the local library are skipped with a note, so the manifest
lists what this machine can actually render.
"""
import argparse
import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
OUTPUT = REPO / "assets" / "m8-dense-manifest.v1.json"

# (key, source glTF, extra pinned files, notes, cameras). A camera is
# (view, position, target[, camera_motion]); None derives far/mid/close from the
# POSITION bounds. MOTION adds moving-camera views to an asset (M8.4: they
# exercise the two-pass occlusion's late pass and its history reset).
ASSETS = [
    ("terrain", "generated/m8/dense_terrain.gltf", ["generated/m8/dense_terrain.bin"],
     "Procedural 40 m terrain, 4,193,408 triangles (tools/m8/Generate-DenseFixtures.py).",
     [("far", [0.0, 30.0, 62.0], [0.0, 0.0, 0.0]),
      ("mid", [0.0, 9.0, 24.0], [0.0, 0.5, 0.0]),
      ("close", [3.0, 4.2, 6.0], [0.0, 1.0, 0.0])]),
    ("sphere", "generated/m8/dense_sphere.gltf", ["generated/m8/dense_sphere.bin"],
     "Procedural displaced sphere, 2,096,688 triangles, welded (Generate-DenseFixtures.py).",
     None),
    ("thin", "generated/m8/thin_detail.gltf", ["generated/m8/thin_detail.bin"],
     "Procedural thin detail: 150,000 blades and 200 rods, 1,302,400 triangles, double-sided.",
     [("far", [0.0, 9.0, 26.0], [0.0, 0.5, 0.0]),
      ("mid", [0.0, 3.0, 9.0], [0.0, 0.5, 0.0]),
      ("close", [0.6, 0.9, 1.8], [0.0, 0.5, 0.0])]),
    ("washington", "models/smithsonian_washington/washington.gltf",
     ["models/smithsonian_washington/washington.bin"],
     "Smithsonian George Washington scan (CC0), 16,860,930 triangles, local-only content.",
     None),
    ("mammoth", "models/smithsonian_mammoth/mammoth.gltf",
     ["models/smithsonian_mammoth/mammoth.bin"],
     "Smithsonian woolly mammoth scan (CC0), 35,159,242 triangles, local-only content.",
     None),
    ("lucy", "models/stanford_lucy/lucy.gltf", ["models/stanford_lucy/lucy.bin"],
     "Stanford Lucy scan, 28,055,742 triangles, converted with "
     "tools/m8/Convert-PlyToGltf.py. Research-only content, owner-approved for local "
     "testing: never committed, never published.",
     None),
    ("intel_sponza", "models/intel_sponza/NewSponza_Main_glTF_003.gltf", [],
     "Intel Sponza main scene (Intel licence: personal and educational use), local-only content.",
     [("far", [10.5311, 7.3530, 1.5283], [-3.1591, 7.6630, -0.1992]),
      ("mid", [-8.8074, 1.5922, -0.8583], [-3.0042, 2.7621, 0.2374]),
      ("close", [-2.2371, 0.7441, 2.3608], [6.9657, 3.3236, -2.2177])]),
    ("khronos_sponza", "models/Sponza/Sponza.gltf", [],
     "Khronos Sponza (local-only content): its plants are alpha-masked, the masked "
     "cluster classes' coverage.",
     [("nave", [0.0, 1.8, 0.0], [-12.0, 2.6, 0.0]),
      ("plants", [-9.5, 1.2, 0.6], [-12.5, 0.9, -0.4])]),
    ("intel_ivy", "models/intel_sponza_ivy/NewSponza_IvyGrowth_glTF.gltf", [],
     "Intel Sponza ivy add-on alone (alpha-masked foliage), local-only content.",
     [("far", [8.0, 16.0, 46.0], [-7.1, 10.8, 0.9]),
      ("mid", [-1.0, 12.0, 17.0], [-7.1, 10.8, 0.9]),
      ("close", [-5.0, 9.5, 5.5], [-8.5, 9.0, 1.0])]),
]


MOTION = {
    # The camera strafes past the statue: parts of it are revealed every frame.
    "washington": [
        ("strafe", [0.9, 2.4, 4.6], [0.27, 2.0, 0.13],
         {"velocity_per_frame": [0.08, 0.0, 0.0]}),
        # The strafe leaves the statue behind within a few dozen frames, so it
        # is a first-frames fixture only. This one sways about the same start
        # at the same peak speed and keeps the statue in view for any run length
        # (timing and temporal checks).
        ("sway", [0.9, 2.4, 4.6], [0.27, 2.0, 0.13],
         {"oscillation": {"amplitude": [1.5, 0.0, 0.0], "period_frames": 120}}),
        ("cut", [0.9, 2.4, 4.6], [0.27, 2.0, 0.13],
         {"cut": {"frame": 15, "position": [-3.5, 2.6, -3.0], "target": [0.27, 2.0, 0.13]}}),
    ],
    # Sixteen instances of one clustered model (many work items, one cluster
    # stream), seen from above the grid; then:
    # Five instances under different transforms, two of them moving: uniform
    # and non-uniform scale, a rotation, a mirror, a spin and a travel. They
    # test the level-of-detail scale, the back-face cone's guards and the
    # occlusion pass's use of previous transforms.
    "sphere": [
        ("grid", [4.5, 9.0, 16.0], [4.5, 0.0, 4.5], {"grid": [4, 1, 4], "spacing": [3.0, 0.0, 3.0]}),
        ("transforms", [0.0, 3.5, 13.0], [0.0, 0.5, 0.0], {"composition": [
            {"id": "big", "transform": {"translation": [-5.0, 0.0, 0.0],
                                        "rotation_degrees": [0.0, 40.0, 20.0],
                                        "scale": [2.0, 2.0, 2.0]}},
            {"id": "squashed", "transform": {"translation": [-1.5, 0.0, 0.0],
                                             "scale": [1.0, 0.4, 1.6]}},
            {"id": "mirrored", "transform": {"translation": [1.5, 0.0, 0.0],
                                             "scale": [-1.0, 1.0, 1.0]}},
            {"id": "spinning", "transform": {"translation": [4.5, 0.0, 0.0]},
             "motion": {"kind": "rotation", "axis": [0.0, 1.0, 0.0],
                        "degrees_per_frame": 3.0}},
            {"id": "travelling", "transform": {"translation": [-6.0, 0.0, 3.5],
                                               "scale": [0.6, 0.6, 0.6]},
             "motion": {"kind": "linear", "velocity_per_frame": [0.3, 0.0, 0.0]}},
        ]}),
    ],
    # A walk along the nave: columns hide and reveal the walls behind them.
    "intel_sponza": [
        ("walk", [-8.8074, 1.5922, -0.8583], [-3.0042, 2.7621, 0.2374],
         {"velocity_per_frame": [0.12, 0.0, 0.03]}),
        # The walk leaves the building during a timing run's warm-up; the sway
        # walks back and forth along the same line at the same peak speed.
        ("sway", [-8.8074, 1.5922, -0.8583], [-3.0042, 2.7621, 0.2374],
         {"oscillation": {"amplitude": [3.8, 0.0, 0.95], "period_frames": 200}}),
        ("cut", [-8.8074, 1.5922, -0.8583], [-3.0042, 2.7621, 0.2374],
         {"cut": {"frame": 15, "position": [8.0, 6.0, 1.0], "target": [-3.0, 3.0, 0.0]}}),
    ],
}


def local_asset_root():
    env = os.environ.get("IRIDIUM_LOCAL_ASSET_ROOT")
    if env:
        return Path(env)
    candidates = [REPO]
    try:
        common = subprocess.run(["git", "rev-parse", "--git-common-dir"], cwd=REPO,
                                capture_output=True, text=True, check=True).stdout.strip()
        candidates.append((REPO / common).resolve().parent)
    except (OSError, subprocess.CalledProcessError):
        pass
    for checkout in candidates:
        settings = checkout / "iridium.local.json"
        if settings.is_file():
            root = json.loads(settings.read_text(encoding="utf-8-sig")).get("localAssetRoot")
            if root:
                return Path(root)
    sys.exit("No local asset root (iridium.local.json or IRIDIUM_LOCAL_ASSET_ROOT).")


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as stream:
        for block in iter(lambda: stream.read(1 << 22), b""):
            digest.update(block)
    return digest.hexdigest()


def bounds(gltf_path):
    document = json.loads(gltf_path.read_text(encoding="utf-8"))
    low, high = [float("inf")] * 3, [float("-inf")] * 3
    for mesh in document["meshes"]:
        for primitive in mesh["primitives"]:
            accessor = document["accessors"][primitive["attributes"]["POSITION"]]
            for axis in range(3):
                low[axis] = min(low[axis], accessor["min"][axis])
                high[axis] = max(high[axis], accessor["max"][axis])
    return low, high


def derived_cameras(gltf_path):
    low, high = bounds(gltf_path)
    centre = [round((low[a] + high[a]) * 0.5, 4) for a in range(3)]
    radius = 0.5 * max(high[a] - low[a] for a in range(3))
    def at(distance):
        return [round(centre[0] + 0.35 * distance * radius, 4),
                round(centre[1] + 0.25 * distance * radius, 4),
                round(centre[2] + distance * radius, 4)]
    # Far: the object is a few hundred pixels tall at 4K. Close: surface detail fills the frame.
    return [("far", at(24.0), centre), ("mid", at(3.2), centre), ("close", at(1.35), centre)]


def fixture(key, source, view, position, target, pins, note, motion=None):
    motion = dict(motion) if motion else None
    grid = motion.pop("grid", [1, 1, 1]) if motion else [1, 1, 1]
    spacing = motion.pop("spacing", [0.0, 0.0, 0.0]) if motion else [0.0, 0.0, 0.0]
    composition = motion.pop("composition", None) if motion else None
    name = f"m8_dense_{key}_{view}"
    distance = sum((position[a] - target[a]) ** 2 for a in range(3)) ** 0.5
    return {
        "id": f"{name}_v1",
        "revision": 1,
        "required": False,
        "source_asset": source,
        "environment": {"kind": "procedural_constant", "constant_linear_rgb": [0.3, 0.35, 0.4]},
        "camera": {
            "id": f"{name}_camera_v1",
            "position": position, "target": target, "up": [0.0, 1.0, 0.0],
            "vertical_fov_degrees": 50.0,
            "near": 0.02 if distance < 4.0 else 0.05,
            "far": 500.0,
        },
        "scene_factory": ({"kind": "composition", "entities": composition}
                          if composition else
                          {"kind": "instanced_grid", "instance_grid": grid,
                           "instance_spacing": spacing,
                           **({"camera_motion": motion} if motion else {})}),
        "lights": [{
            "type": "directional", "position": [0.0, 0.0, 0.0],
            "rotation_degrees": [50.0, 35.0, 0.0],
            "color_linear_rec709": [1.0, 0.96, 0.9], "illuminance_lux": 10000.0,
            "range_meters": 1.0, "casts_shadows": True, "shadow_quality": "high", "priority": 1,
        }],
        "output_label": name,
        "warmup_frames": 300,
        "measured_frames": 2000,
        "content_files": pins,
        "expected_behavior": [f"M8 dense geometry, {view} view. {note}",
                              "One shadowed directional light and a constant environment."],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true", help="fail if the manifest would change")
    arguments = parser.parse_args()
    root = local_asset_root()
    fixtures = []
    for key, source, extra, note, cameras in ASSETS:
        paths = [source, *extra, source + ".iridium.meta"]
        missing = [p for p in paths if not (root / p).is_file()]
        if missing:
            print(f"skip {key}: missing {missing[0]}")
            continue
        pins = [{"path": p, "sha256": sha256(root / p)} for p in paths]
        for view, position, target in cameras or derived_cameras(root / source):
            fixtures.append(fixture(key, source, view, position, target, pins, note))
        for view, position, target, motion in MOTION.get(key, []):
            fixtures.append(fixture(key, source, view, position, target, pins, note, motion))
        print(f"{key}: {len(cameras or [0, 0, 0])} views")
    text = json.dumps({
        "schema_version": 1,
        "generator": "M8.1 dense-geometry fixtures (tools/m8/Generate-DenseManifest.py)",
        "fixtures": fixtures,
    }, indent=2) + "\n"
    if arguments.check:
        current = OUTPUT.read_text(encoding="utf-8") if OUTPUT.is_file() else ""
        if current != text:
            sys.exit(f"{OUTPUT} is out of date.")
        print("up to date")
        return
    OUTPUT.write_text(text, encoding="utf-8", newline="\n")
    print(f"wrote {OUTPUT} ({len(fixtures)} fixtures)")


if __name__ == "__main__":
    main()
