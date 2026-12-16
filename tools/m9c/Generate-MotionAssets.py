#!/usr/bin/env python3
"""M9c C7b: generates the engine-authored motion-blur fixtures.

Writes, under assets/benchmarks/m9c/:
  * motion_car.gltf and motion_strafe.gltf (embedded buffers, no textures beyond the
    M9 procedural set), each with a deterministic .iridium.meta sidecar;
  * motion-manifest.v1.json, the benchmark manifest (composition scene factory).

The two fixtures cover the motion-blur cases the M9 temporal set lacks:
  * MB-car: a tracking shot. The camera follows a car that drives at 0.2 m per frame
    (43 km/h at 60 Hz). The car stays still on screen, its wheels roll (they spin about
    their hubs while they travel with the car), and the ground, a prop row behind the
    car and the backdrop streak past. Covers rotation inside a wheel, a sharp foreground
    silhouette over a fast background, and the background seen between car and ground.
  * MB-strafe: the camera strafes sideways at 0.1 m per frame past posts 2.5 m away
    (about 119 px per frame at native 4K) with a grille, props and a wall behind (about
    30-47 px per frame). Covers fast foreground over slower background (the background
    reconstructed behind the posts), a rail moving along its own length, and both
    screen edges.

Everything is engine-authored and reuses tools/m9/Generate-TemporalAssets.py (its
geometry, glTF writer and sidecar writer). Output is byte-identical between runs.

    python tools/m9c/Generate-MotionAssets.py          # write
    python tools/m9c/Generate-MotionAssets.py --check  # verify the tracked files
"""

import importlib.util
import json
import math
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
_SPEC = importlib.util.spec_from_file_location(
    "m9_temporal_generator", ROOT / "tools" / "m9" / "Generate-TemporalAssets.py")
g = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(g)

OUT_DIR = ROOT / "assets" / "benchmarks" / "m9c"
MANIFEST_NAME = "motion-manifest.v1.json"
GENERATOR = "Iridium Engine M9c C7b deterministic motion-blur fixture generator v1"
g.GENERATOR = GENERATOR  # build_gltf stamps the asset generator from the module global

# Sidecar GUID file ordinals: clear of the M9 set (1-11).
FILE_ORDINAL_BASE = 0x60

g.MATERIALS.update({
    "car_paint": g.pbr("Red car paint", (0.55, 0.035, 0.03, 1), 0.0, 0.3),
    "car_glass": g.pbr("Opaque dark window", (0.02, 0.022, 0.026, 1), 0.0, 0.08),
    "tyre": g.pbr("Tyre rubber", (0.025, 0.025, 0.027, 1), 0.0, 0.85),
    "rim": g.pbr("Dark wheel rim", (0.09, 0.09, 0.1, 1), 1.0, 0.35),
    "spoke": g.pbr("White wheel spoke", (0.85, 0.85, 0.85, 1), 0.0, 0.35),
})

WHEEL_RADIUS = 0.34
CAR_SPEED = 0.2          # m per frame along +x
CAR_PERIOD = 120         # frames; the car and camera wrap (a cut) every period
STRAFE_SPEED = 0.1       # m per frame along +x
STRAFE_PERIOD = 160


def disc(prim, radius, z, normal_z, segments):
    """Disc in the XY plane at depth z, facing +z (normal_z 1) or -z (-1)."""
    centre = prim.vertex((0.0, 0.0, z), (0.0, 0.0, normal_z), (0.5, 0.5))
    ring = []
    for segment in range(segments + 1):
        angle = 2.0 * math.pi * segment / segments
        c, s = math.cos(angle), math.sin(angle)
        ring.append(prim.vertex((radius * c, radius * s, z), (0.0, 0.0, normal_z),
                                (0.5 + 0.5 * c, 0.5 - 0.5 * s)))
    for segment in range(segments):
        a, b = ring[segment], ring[segment + 1]
        prim.indices += [centre, a, b] if normal_z > 0 else [centre, b, a]


def node_wheel():
    """Wheel about its hub, axis +z, outer face at +z: a tyre (r 0.34 m, 0.22 m wide),
    a dark rim face and five white spokes, so the spin reads at any speed."""
    tyre, rim, spoke = g.Prim(), g.Prim(), g.Prim()
    half_width = 0.11
    tyre.cylinder((0.0, 0.0, -half_width), (0.0, 0.0, half_width), WHEEL_RADIUS, 64)
    disc(tyre, WHEEL_RADIUS, half_width, 1.0, 64)
    disc(tyre, WHEEL_RADIUS, -half_width, -1.0, 64)
    disc(rim, 0.25, half_width + 0.002, 1.0, 64)
    for index in range(5):
        angle = 2.0 * math.pi * index / 5 + math.pi / 2
        c, s = math.cos(angle), math.sin(angle)
        length, width, depth = 0.22, 0.045, 0.012
        # A spoke from the hub outwards: a box rotated into the spoke direction.
        along = (c * length, s * length, 0.0)
        across = (-s * width / 2, c * width / 2, 0.0)
        z0, z1 = half_width + 0.003, half_width + 0.003 + depth
        p0 = g.sub((0.0, 0.0, z1), across)
        p1 = g.add(g.sub((0.0, 0.0, z1), across), along)
        p2 = g.add(g.add((0.0, 0.0, z1), across), along)
        p3 = g.add((0.0, 0.0, z1), across)
        spoke.quad(p0, p1, p2, p3, (0.0, 0.0, 1.0))
        for a, b, n in ((p0, p1, g.scale(across, -1.0)), (p1, p2, along), (p2, p3, across)):
            n = g.normalize(n)
            spoke.quad((a[0], a[1], z0), (b[0], b[1], z0), (b[0], b[1], z1), (a[0], a[1], z1), n)
    spoke.box((0.0, 0.0, half_width + 0.01), (0.09, 0.09, 0.02))
    return {"tyre": tyre, "rim": rim, "spoke": spoke}


def node_car_body():
    """4 m saloon-like block about its ground-level centre: body, cabin, windows."""
    paint, glass = g.Prim(), g.Prim()
    paint.box((0.0, 0.63, 0.0), (3.9, 0.58, 1.72))
    paint.box((-0.15, 1.15, 0.0), (2.0, 0.46, 1.5))
    glass.box((-0.15, 1.17, 0.0), (1.8, 0.34, 1.52))
    return {"car_paint": paint, "car_glass": glass}


def node_posts():
    """Posts 7 cm square, 2.6 m tall, every 1.2 m over 32 m, and a rail at 1 m."""
    posts, rail = g.Prim(), g.Prim()
    for index in range(27):
        posts.box((-15.6 + 1.2 * index, 1.3, 0.0), (0.07, 2.6, 0.07))
    rail.box((0.0, 1.0, 0.06), (32.0, 0.05, 0.04))
    return {"prop_white": posts, "prop_yellow": rail}


g.NODES.update({"wheel": node_wheel, "car_body": node_car_body, "posts": node_posts})


def linear_path(start_position, start_target, velocity, period):
    """Camera keyframes travelling with `velocity` per frame, wrapping (a cut) at
    `period`."""
    end = period - 1
    return {"path": {"period_frames": period, "cuts": [0], "keyframes": [
        {"frame": 0, "position": start_position, "target": start_target},
        {"frame": end,
         "position": [g.r4(start_position[i] + velocity[i] * end) for i in range(3)],
         "target": [g.r4(start_target[i] + velocity[i] * end) for i in range(3)]}]}}


def rolling(velocity, period, radius):
    # Rolling without slip along +x about the +z axis: clockwise seen from +z.
    degrees = -math.degrees(velocity[0] / radius)
    return {"kind": "rotation", "axis": [0.0, 0.0, 1.0], "degrees_per_frame": g.r4(degrees),
            "velocity_per_frame": velocity, "period_frames": period}


CAR_START_X = -12.0
CAR_VELOCITY = [CAR_SPEED, 0.0, 0.0]

FIXTURES = [
    {
        "key": "MB-car", "id": "m9c_mb_car_v1", "file": "motion_car.gltf",
        "nodes": ["ground_tile", "backdrop_wall", "props", "car_body", "wheel"],
        "entities": [
            g.entity("ground", 0),
            g.entity("wall_left", 1, [-14.0, 0.0, -4.0]),
            g.entity("wall_centre", 1, [0.0, 0.0, -4.0]),
            g.entity("wall_right", 1, [14.0, 0.0, -4.0]),
            g.entity("props_left", 2, [-8.0, 0.0, -1.8]),
            g.entity("props_centre", 2, [0.0, 0.0, -1.8]),
            g.entity("props_right", 2, [8.0, 0.0, -1.8]),
            g.entity("car", 3, [CAR_START_X, 0.0, 0.0],
                     motion={"kind": "linear", "velocity_per_frame": CAR_VELOCITY,
                             "period_frames": CAR_PERIOD}),
            g.entity("wheel_front_near", 4, [CAR_START_X + 1.3, WHEEL_RADIUS, 0.86],
                     motion=rolling(CAR_VELOCITY, CAR_PERIOD, WHEEL_RADIUS)),
            g.entity("wheel_rear_near", 4, [CAR_START_X - 1.3, WHEEL_RADIUS, 0.86],
                     motion=rolling(CAR_VELOCITY, CAR_PERIOD, WHEEL_RADIUS)),
            g.entity("wheel_front_far", 4, [CAR_START_X + 1.3, WHEEL_RADIUS, -0.86], [0.0, 180.0, 0.0],
                     motion=rolling(CAR_VELOCITY, CAR_PERIOD, WHEEL_RADIUS)),
            g.entity("wheel_rear_far", 4, [CAR_START_X - 1.3, WHEEL_RADIUS, -0.86], [0.0, 180.0, 0.0],
                     motion=rolling(CAR_VELOCITY, CAR_PERIOD, WHEEL_RADIUS)),
        ],
        "camera": g.camera("m9c_mb_car_camera_v1", [CAR_START_X - 1.2, 1.25, 6.2],
                           [CAR_START_X + 0.2, 0.75, 0.0]),
        "camera_motion": linear_path([CAR_START_X - 1.2, 1.25, 6.2], [CAR_START_X + 0.2, 0.75, 0.0],
                                     CAR_VELOCITY, CAR_PERIOD),
        "environment": [0.06, 0.07, 0.09],
        "lights": [g.sun(80000.0)],
        "expected": [
            "Tracking shot: the camera travels with a car driving +x at 0.2 m per frame (43 km/h at 60 Hz); car and camera wrap together (a cut) every 120 frames.",
            "The car body stays still on screen; its four wheels roll without slip (about -33.7 degrees per frame about their hubs while they travel with the car).",
            "With motion blur, the ground, the prop row 1.8 m behind the car and the backdrop streak along -x; the car silhouette stays sharp with no halo or smear of background over it; the wheels blur around their hubs (spoke rims fastest), and the background between the car and the ground is reconstructed.",
        ],
    },
    {
        "key": "MB-strafe", "id": "m9c_mb_strafe_v1", "file": "motion_strafe.gltf",
        "nodes": ["ground_tile", "backdrop_wall", "fence", "props", "posts"],
        "entities": [
            g.entity("ground", 0),
            g.entity("wall_left", 1, [-14.0, 0.0, -4.0]),
            g.entity("wall_centre", 1, [0.0, 0.0, -4.0]),
            g.entity("wall_right", 1, [14.0, 0.0, -4.0]),
            g.entity("fence_left", 2, [-6.0, 0.0, -1.0]),
            g.entity("fence_centre", 2, [0.0, 0.0, -1.0]),
            g.entity("fence_right", 2, [6.0, 0.0, -1.0]),
            g.entity("props_left", 3, [-6.5, 0.0, 0.8]),
            g.entity("props_right", 3, [6.5, 0.0, 0.8]),
            g.entity("posts", 4, [0.0, 0.0, 3.5]),
        ],
        "camera": g.camera("m9c_mb_strafe_camera_v1", [-8.0, 1.4, 6.0], [-8.0, 1.1, 0.0]),
        "camera_motion": linear_path([-8.0, 1.4, 6.0], [-8.0, 1.1, 0.0],
                                     [STRAFE_SPEED, 0.0, 0.0], STRAFE_PERIOD),
        "environment": [0.06, 0.07, 0.09],
        "lights": [g.sun(80000.0)],
        "expected": [
            "The camera strafes +x at 0.1 m per frame (looking along -z), wrapping (a cut) every 160 frames.",
            "Posts 2.5 m from the camera cross the screen at about 119 px per frame at native 4K; the grille (7 m), props (5.2 m) and wall (10 m) move at about 30-57 px per frame.",
            "With motion blur, each post streaks over a less-blurred background that stays visible through and beside it (background reconstruction); the rail, moving along its own length, keeps its edges; the screen edges do not smear or darken.",
        ],
    },
]


def generate():
    files = {}
    records = []
    for ordinal, fixture in enumerate(FIXTURES):
        gltf, material_keys, primitive_keys, image_count = g.build_gltf(fixture["key"], fixture["nodes"])
        sidecar_name = fixture["file"] + ".iridium.meta"
        sidecar = g.build_sidecar(FILE_ORDINAL_BASE + ordinal, fixture["file"], material_keys,
                                  primitive_keys, image_count)
        sidecar = sidecar.replace(b'"m9-g6b-fixture"', b'"m9c-c7b-fixture"')
        files[fixture["file"]] = gltf
        files[sidecar_name] = sidecar
        factory = {"kind": "composition", "entities": fixture["entities"],
                   "camera_motion": fixture["camera_motion"]}
        records.append({
            "id": fixture["id"],
            "revision": 1,
            "required": True,
            "source_asset": fixture["file"],
            "environment": {"kind": "procedural_constant", "constant_linear_rgb": fixture["environment"]},
            "camera": fixture["camera"],
            "scene_factory": factory,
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
        })
    manifest = {"schema_version": 1, "generator": GENERATOR, "fixtures": records}
    files[MANIFEST_NAME] = (json.dumps(manifest, indent=2) + "\n").encode("ascii")
    return files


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
