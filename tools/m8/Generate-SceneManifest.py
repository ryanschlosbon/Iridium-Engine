#!/usr/bin/env python3
"""Writes assets/m8-scenes-manifest.v1.json (git-ignored): the M8b generated scenes.

Two scenes of thousands of instances, built from the models of the dense manifest
(read in place from the local asset library, never copied):

  dressed   A 200 m field: 21 terrain tiles (alternate tiles mirrored so their
            borders meet), four raised plazas of wall slabs carrying Intel Sponza
            buildings, and about 3,400 boulders, statues and grass patches placed on
            the terrain. A quarter of the objects are mirrored. Views: overview,
            ground, and fly (a fast closed flight path, for streaming).
  maze      A 128 m maze of 32 x 32 cells: a floor slab per cell, about 1,300 wall
            slabs 3 m high, and a statue in most cells, so nearly everything is
            hidden from any point inside. One corridor is kept open for the moving
            view. Views: inside, walk, above.
  meadow_instances, meadow_patches   (M8b.7 foliage prototype) The same 40 m field
            of 3,600 shrubs twice: as 3,600 instances of one shrub, and as 16
            instances of a 10 m patch of 225 shrubs merged into one mesh. Views:
            near, mid, far, fly.

    python tools/m8/Generate-SceneManifest.py             # write the manifest
    python tools/m8/Generate-SceneManifest.py --check     # fail if it would change

The layout comes from integer hashing (Generate-DenseFixtures.py), so it is the same
on every machine. Models absent from the local library are left out of the mix. The
manifest is megabytes of transforms and is not committed; this generator is.
"""
import argparse
import importlib.util
import json
import math
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
OUTPUT = REPO / "assets" / "m8-scenes-manifest.v1.json"   # listed in .gitignore
MAXIMUM_ENTITIES = 4096   # BenchmarkManifest.cpp


def load(script):
    spec = importlib.util.spec_from_file_location(script.replace("-", "_")[:-3], HERE / script)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


dense = load("Generate-DenseManifest.py")
fixtures = load("Generate-DenseFixtures.py")

# key -> (source glTF, extra pinned files). The keys are the dense manifest's.
MODELS = {key: (source, extra) for key, source, extra, _, _ in dense.ASSETS}
MODELS["wall"] = ("generated/m8/dense_wall.gltf", ["generated/m8/dense_wall.bin"])
MODELS["plant"] = ("generated/m8/plant.gltf", ["generated/m8/plant.bin"])
MODELS["plant_patch"] = ("generated/m8/plant_patch.gltf", ["generated/m8/plant_patch.bin"])


def unit(seed, *coords):
    return float(fixtures.hash_unit(*[np.array(c) for c in coords], seed=seed))


def rounded(values):
    return [round(float(v), 4) for v in values]


class Scene:
    def __init__(self, root):
        self.root = root
        self.entities = []
        self.used = []
        self.bounds = {}

    def has(self, key):
        source, extra = MODELS[key]
        return all((self.root / p).is_file() for p in [source, *extra, source + ".iridium.meta"])

    def low_high(self, key):
        if key not in self.bounds:
            self.bounds[key] = dense.bounds(self.root / MODELS[key][0])
        return self.bounds[key]

    def add(self, key, translation, yaw=0.0, scale=(1.0, 1.0, 1.0), pitch=0.0):
        if key not in self.used:
            self.used.append(key)
        self.entities.append({
            "id": f"{key}_{len(self.entities)}",
            "source_asset": MODELS[key][0],
            "transform": {"translation": rounded(translation),
                          "rotation_degrees": rounded([pitch, yaw, 0.0]),
                          "scale": rounded(scale)},
        })

    def pins(self):
        pins = []
        for key in self.used:
            source, extra = MODELS[key]
            for path in [source, *extra, source + ".iridium.meta"]:
                pins.append({"path": path, "sha256": dense.sha256(self.root / path)})
        return pins


# Objects that stand on the ground: (key, weight, smallest scale, scale range, fraction
# of the scaled height sunk into the ground).
STANDING = [("sphere", 0.50, 0.25, 0.9, 0.22), ("lucy", 0.12, 0.9, 0.6, 0.0),
            ("washington", 0.12, 0.45, 0.25, 0.0), ("mammoth", 0.08, 0.5, 0.3, 0.0),
            ("thin", 0.18, 0.25, 0.0, 0.0)]


def pick(scene, choice, kinds):
    kinds = [kind for kind in kinds if scene.has(kind[0])]
    total = sum(kind[1] for kind in kinds)
    for kind in kinds:
        choice -= kind[1] / total
        if choice < 0.0:
            return kind
    return kinds[-1]


def stand(scene, kind, x, ground, z, yaw, size, mirrored):
    key, _, smallest, spread, sunk = kind
    scale = smallest + spread * size
    low, high = scene.low_high(key)
    y = ground - low[1] * scale - sunk * (high[1] - low[1]) * scale
    scene.add(key, [x, y, z], yaw, [-scale if mirrored else scale, scale, scale])


def slab_floor(scene, x, top, z, depth, thickness=1.0):
    """A wall slab laid flat: 4 m along x, `depth` along z from `z`, its top at `top`."""
    wall_x, wall_y, wall_z = fixtures.WALL_SIZE
    scene.add("wall", [x, top - 0.5 * wall_z * thickness, z], 0.0,
              [1.0, depth / wall_y, thickness], pitch=90.0)


GROUND_SCALE = 0.08      # the terrain's +-4.4 m relief flattened to a gentle field
PLAZA_TOP = 0.5          # above the flattened relief; the slabs are 1.2 m thick


def dressed(root):
    scene = Scene(root)
    tile = fixtures.TERRAIN_SIZE
    tiles, half = 5, 2.5 * fixtures.TERRAIN_SIZE

    def corner(i, j):
        return i in (0, tiles - 1) and j in (0, tiles - 1)

    for j in range(tiles):
        for i in range(tiles):
            cx, cz = (i - 2) * tile, (j - 2) * tile
            if corner(i, j):
                # A plaza of slabs with a building on it.
                for row in range(10):
                    for column in range(10):
                        slab_floor(scene, cx - 18.0 + 4.0 * column, PLAZA_TOP,
                                   cz - 20.0 + 4.0 * row, 4.0, thickness=3.0)
                if scene.has("intel_sponza"):
                    scene.add("intel_sponza", [cx, PLAZA_TOP, cz], 90.0 if i != j else 0.0,
                              [-1.0 if (i, j) == (0, 0) else 1.0, 1.0, 1.0])
            else:
                # Odd tiles are mirrored, so neighbouring borders are the same curve.
                scene.add("terrain", [cx, 0.0, cz], 0.0,
                          [-1.0 if i % 2 else 1.0, GROUND_SCALE, -1.0 if j % 2 else 1.0])

    spacing = 3.1
    count = int(2.0 * half / spacing)
    spots = []
    for b in range(count):
        for a in range(count):
            x = -half + (a + 0.15 + 0.7 * unit(601, a, b)) * spacing
            z = -half + (b + 0.15 + 0.7 * unit(602, a, b)) * spacing
            i, j = int((x + half) // tile), int((z + half) // tile)
            if not corner(i, j):
                spots.append((a, b, x, z, i, j))
    xs = np.array([s[2] for s in spots])
    zs = np.array([s[3] for s in spots])
    tile_i = np.array([s[4] for s in spots])
    tile_j = np.array([s[5] for s in spots])
    local_x = (xs - (tile_i - 2) * tile) * np.where(tile_i % 2 == 1, -1.0, 1.0)
    local_z = (zs - (tile_j - 2) * tile) * np.where(tile_j % 2 == 1, -1.0, 1.0)
    heights = fixtures.terrain_height(local_x / tile + 0.5, local_z / tile + 0.5) * GROUND_SCALE
    for (a, b, x, z, _, _), ground in zip(spots, heights):
        kind = pick(scene, unit(603, a, b), STANDING)
        stand(scene, kind, x, float(ground), z, 360.0 * unit(604, a, b), unit(605, a, b),
              unit(606, a, b) < 0.25)

    path = [[-90.0, 8.0, -20.0], [-20.0, 3.0, 10.0], [40.0, 2.5, -30.0], [85.0, 6.0, 60.0],
            [20.0, 12.0, 95.0], [-60.0, 5.0, 70.0]]
    views = [("overview", [0.0, 45.0, 150.0], [0.0, 0.0, 0.0], None),
             ("ground", [-30.0, 1.7, 40.0], [0.0, 1.5, 0.0], None),
             ("fly", path[0], path[1], flight(path, 0.6))]
    note = (f"Generated dressed scene: {len(scene.entities):,} instances on a 200 m field "
            "(terrain tiles, plazas, Intel Sponza, boulders, statues, grass), a quarter mirrored.")
    return "scene_dressed", "terrain", scene, views, note


def flight(points, metres_per_frame):
    """A closed camera path through `points`, each keyframe looking at the next point."""
    keyframes, frame = [], 0
    for index in range(len(points) + 1):
        here = points[index % len(points)]
        ahead = points[(index + 1) % len(points)]
        keyframes.append({"frame": frame, "position": here, "target": ahead})
        distance = sum((ahead[a] - here[a]) ** 2 for a in range(3)) ** 0.5
        frame += max(1, int(round(distance / metres_per_frame)))
    return {"path": {"keyframes": keyframes, "period_frames": keyframes[-1]["frame"]}}


# Statues of about 2 m, under the 3 m walls.
MAZE_STATUES = [("washington", 0.3, 0.55, 0.0, 0.0), ("lucy", 0.3, 1.0, 0.0, 0.0),
                ("mammoth", 0.15, 0.55, 0.0, 0.0), ("sphere", 0.25, 0.8, 0.0, 0.22)]


def maze(root):
    scene = Scene(root)
    cells, cell = 32, 4.0
    corridor = cells // 2

    def centre(index):
        return (index - 0.5 * (cells - 1)) * cell

    walls = 0
    for j in range(cells):
        for i in range(cells):
            cx, cz = centre(i), centre(j)
            slab_floor(scene, cx, 0.0, cz - 0.5 * cell, cell)
            # The wall on the cell's +z side (runs along x) and on its +x side (along z).
            # The maze's outer edge is closed; the corridor row is open along x.
            for side, position, yaw, last in (
                    (0, [cx, 0.0, cz + 0.5 * cell], 0.0, j == cells - 1),
                    (1, [cx + 0.5 * cell, 0.0, cz], 90.0, i == cells - 1)):
                through_corridor = side == 1 and j == corridor and not last
                if last or (not through_corridor and unit(701 + side, i, j) < 0.6):
                    scene.add("wall", position, yaw,
                              [-1.0 if walls % 2 else 1.0, 1.0, 1.0])
                    walls += 1
            if j != corridor and unit(703, i, j) < 0.7:
                kind = pick(scene, unit(704, i, j), MAZE_STATUES)
                stand(scene, kind, cx, 0.0, cz, 360.0 * unit(705, i, j), 0.0,
                      unit(706, i, j) < 0.33)
    for index in range(cells):
        scene.add("wall", [centre(index), 0.0, centre(0) - 0.5 * cell], 0.0)
        scene.add("wall", [centre(0) - 0.5 * cell, 0.0, centre(index)], 90.0)

    z = centre(corridor)
    views = [("inside", [-60.0, 1.6, z], [60.0, 1.6, z], None),
             ("walk", [0.0, 1.6, z], [60.0, 1.6, z],
              {"oscillation": {"amplitude": [55.0, 0.0, 0.0], "period_frames": 1500}}),
             ("above", [0.0, 90.0, 70.0], [0.0, 0.0, 0.0], None)]
    note = (f"Generated maze: {len(scene.entities):,} instances in 32 x 32 cells "
            "(floor slabs, walls 3 m high, a statue in most cells); heavily occluded from inside.")
    return "scene_maze", "wall", scene, views, note


def meadow(merged):
    def build(root):
        scene = Scene(root)
        size, patches = fixtures.PLANT_PATCH_SIZE, 4
        # One terrain tile, flattened to +-2 cm, under the whole field.
        scene.add("terrain", [0.0, 0.0, 0.0], 0.0, [1.0, 0.005, 1.0])
        x, z, turn, scale = fixtures.plant_patch_layout()
        for j in range(patches):
            for i in range(patches):
                cx, cz = (i - 0.5 * (patches - 1)) * size, (j - 0.5 * (patches - 1)) * size
                if merged:
                    scene.add("plant_patch", [cx, -0.02, cz])
                    continue
                for k in range(len(x)):
                    yaw = math.degrees(math.atan2(turn[k, 1], turn[k, 0]))
                    scene.add("plant", [cx + x[k], -0.02, cz + z[k]], yaw, [scale[k]] * 3)
        path = [[-18.0, 1.4, -18.0], [0.0, 1.2, 0.0], [18.0, 2.5, -10.0], [60.0, 12.0, 40.0],
                [0.0, 30.0, 110.0], [-50.0, 6.0, 30.0]]
        views = [("near", [1.5, 1.3, 3.0], [0.0, 0.5, 0.0], None),
                 ("mid", [0.0, 6.0, 45.0], [0.0, 0.5, 0.0], None),
                 ("far", [0.0, 25.0, 180.0], [0.0, 0.5, 0.0], None),
                 ("fly", path[0], path[1], flight(path, 0.4))]
        kind = "16 merged 10 m patches" if merged else "3,600 instances of one shrub"
        note = f"M8b.7 foliage prototype: a 40 m field of 3,600 shrubs as {kind}."
        return ("scene_meadow_patches" if merged else "scene_meadow_instances"), "terrain", scene, views, note
    return build


def wall_study(root):
    """M8b.7 displacement prototype: one wall slab on a floor slab, seen close."""
    scene = Scene(root)
    scene.add("wall", [0.0, 0.0, 0.0])
    slab_floor(scene, 0.0, 0.0, 0.2, 3.0)
    views = [("close", [0.5, 1.45, 1.0], [0.0, 1.4, 0.2], None),
             ("grazing", [-1.9, 1.5, 0.45], [1.5, 1.45, 0.2], None),
             ("front", [0.0, 1.5, 3.2], [0.0, 1.5, 0.2], None)]
    return "scene_wall_study", "wall", scene, views, "M8b.7 displacement prototype: one wall slab."


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true", help="fail if the manifest would change")
    arguments = parser.parse_args()
    root = dense.local_asset_root()
    result = []
    builds = [dressed, maze, wall_study]
    if Scene(root).has("plant") and Scene(root).has("plant_patch"):
        builds += [meadow(False), meadow(True)]
    for build in builds:
        scene = Scene(root)
        missing = [key for key in ("terrain", "wall", "sphere") if not scene.has(key)]
        if missing:
            sys.exit(f"Missing generated fixture '{missing[0]}': run Generate-DenseFixtures.py into "
                     "the local asset root's generated/m8 and import it (IridiumImportAsset).")
        key, startup, scene, views, note = build(root)
        if len(scene.entities) > MAXIMUM_ENTITIES:
            sys.exit(f"{key}: {len(scene.entities)} entities exceed {MAXIMUM_ENTITIES}")
        # The startup model's files first (the fixture's source_asset).
        scene.used.remove(startup)
        scene.used.insert(0, startup)
        pins = scene.pins()
        for view, position, target, camera_motion in views:
            entry = dense.fixture(key, MODELS[startup][0], view, position, target, pins, note,
                                  {"composition": scene.entities})
            if camera_motion:
                entry["scene_factory"]["camera_motion"] = camera_motion
            result.append(entry)
        print(f"{key}: {len(scene.entities):,} instances of {', '.join(scene.used)}")
    text = json.dumps({
        "schema_version": 1,
        "generator": "M8b.6 generated scenes (tools/m8/Generate-SceneManifest.py)",
        "fixtures": result,
    }, indent=1) + "\n"
    if arguments.check:
        current = OUTPUT.read_text(encoding="utf-8") if OUTPUT.is_file() else ""
        if current != text:
            sys.exit(f"{OUTPUT} is out of date.")
        print("up to date")
        return
    OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    OUTPUT.write_text(text, encoding="utf-8", newline="\n")
    print(f"wrote {OUTPUT} ({len(result)} fixtures, {len(text) / 1048576:.1f} MiB)")


if __name__ == "__main__":
    main()
