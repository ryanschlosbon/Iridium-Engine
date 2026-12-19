"""M9d D6: generates the dispersion fixture.

Glass in front of a black wall of thin white bars, at native 4K. White bars seen
through dispersive glass gain colour fringes; through plain glass they stay white.

Top row: four open glass sheets, turned 40 degrees so the view through them is bent
sideways (thin-glass path, 0.2 m sheets). Bottom row: four closed glass lenses,
flattened balls (layered-glass path). Each has its own index of refraction and dispersion
(glTF KHR_materials_dispersion = 20 / Abbe number); the first sheet has none.

    dispersion_glass.gltf                  the model (plain glTF)
    dispersion_glass.gltf.iridium.meta     its sidecar
    dispersion-manifest.v1.json            two fixtures: a still camera and a slow pan

tools/m9d/Run-DispersionEvaluation.ps1 captures it and tools/m9d/Evaluate-Dispersion.py
scores sample counts against a 64-wavelength reference, still and moving.

    python tools/m9d/Generate-DispersionAssets.py [--check]
"""
import argparse
import base64
import hashlib
import json
import math
import pathlib
import struct
import sys

REPO = pathlib.Path(__file__).resolve().parents[2]
OUT = REPO / "assets" / "benchmarks" / "m9d"
GENERATOR = "Iridium M9d dispersion fixture generator (tools/m9d/Generate-DispersionAssets.py)"
FILE = "dispersion_glass.gltf"

WIDTH, HEIGHT, FOV_DEGREES = 3840, 2160, 40.0
CAMERA = (0.0, 0.0, 5.0)
COLUMNS_X = (-2.25, -0.75, 0.75, 2.25)
SHEET_Y, BALL_Y = 0.85, -0.85
SHEET_SIZE, SHEET_TURN_DEGREES, SHEET_THICKNESS_M = (1.1, 1.2), 40.0, 0.2
BALL_RADIUS, BALL_DEPTH, BALL_SEGMENTS, BALL_RINGS = 0.5, 0.3, 48, 24
WALL_Z = -1.2
BAR_WIDTH, VERTICAL_SPACING, HORIZONTAL_SPACING = 0.04, 0.2, 0.4
PAN_METRES, PAN_FRAMES = 0.6, 120

SHEETS = [
    {"name": "sheet_plain", "ior": 1.5, "dispersion": 0.0, "roughness": 0.0},
    {"name": "sheet_crown", "ior": 1.5, "dispersion": 0.33, "roughness": 0.0},
    {"name": "sheet_polycarbonate", "ior": 1.58, "dispersion": 0.625, "roughness": 0.0},
    {"name": "sheet_rutile", "ior": 2.6, "dispersion": 2.04, "roughness": 0.0},
]
BALLS = [
    {"name": "lens_diamond", "ior": 2.42, "dispersion": 0.36, "roughness": 0.0},
    {"name": "lens_strong", "ior": 1.5, "dispersion": 1.0, "roughness": 0.0},
    {"name": "lens_exaggerated", "ior": 1.5, "dispersion": 4.0, "roughness": 0.0},
    {"name": "lens_frosted", "ior": 1.58, "dispersion": 0.625, "roughness": 0.25},
]


def sig(value, digits=7):
    return float(f"{value:.{digits}g}")


def pixels_per_metre():
    return (HEIGHT / 2.0) / (CAMERA[2] * math.tan(math.radians(FOV_DEGREES / 2.0)))


def project(x, y, z):
    scale = pixels_per_metre() * CAMERA[2] / (CAMERA[2] - z)
    return (WIDTH / 2.0 + (x - CAMERA[0]) * scale, HEIGHT / 2.0 - (y - CAMERA[1]) * scale)


def glass_material(item):
    extensions = {"KHR_materials_ior": {"ior": item["ior"]},
                  "KHR_materials_transmission": {"transmissionFactor": 1.0},
                  "KHR_materials_volume": {"thicknessFactor": 2.0 * BALL_RADIUS * BALL_DEPTH}}
    if item["dispersion"] > 0.0:
        extensions["KHR_materials_dispersion"] = {"dispersion": item["dispersion"]}
    return {"name": item["name"],
            "pbrMetallicRoughness": {"baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                                     "metallicFactor": 0.0, "roughnessFactor": item["roughness"]},
            "alphaMode": "BLEND", "doubleSided": True, "extensions": extensions}


def quad(x0, y0, x1, y1, z):
    return ([(x0, y0, z), (x1, y0, z), (x1, y1, z), (x0, y1, z)], [(0.0, 0.0, 1.0)] * 4,
            [0, 1, 2, 0, 2, 3])


def sheet(centre_x):
    half_w, half_h = SHEET_SIZE[0] / 2.0, SHEET_SIZE[1] / 2.0
    c, s = math.cos(math.radians(SHEET_TURN_DEGREES)), math.sin(math.radians(SHEET_TURN_DEGREES))
    positions = [(sig(centre_x + lx * c), sig(SHEET_Y + ly), sig(-lx * s))
                 for lx, ly in ((-half_w, -half_h), (half_w, -half_h), (half_w, half_h),
                                (-half_w, half_h))]
    return positions, [(sig(s), 0.0, sig(c))] * 4, [0, 1, 2, 0, 2, 3]


def ball(centre_x):
    """A closed lens (a ball flattened along the view) with shared vertices: one pole
    vertex each end."""
    positions, normals, indices = [(0.0, 1.0, 0.0)], [], []
    for ring in range(1, BALL_RINGS):
        polar = math.pi * ring / BALL_RINGS
        for segment in range(BALL_SEGMENTS):
            azimuth = 2.0 * math.pi * segment / BALL_SEGMENTS
            positions.append((math.sin(polar) * math.cos(azimuth), math.cos(polar),
                              math.sin(polar) * math.sin(azimuth)))
    positions.append((0.0, -1.0, 0.0))
    last = len(positions) - 1

    def at(ring, segment):
        return 1 + (ring - 1) * BALL_SEGMENTS + segment % BALL_SEGMENTS

    for segment in range(BALL_SEGMENTS):
        indices += [0, at(1, segment + 1), at(1, segment)]
        indices += [last, at(BALL_RINGS - 1, segment), at(BALL_RINGS - 1, segment + 1)]
        for ring in range(1, BALL_RINGS - 1):
            a, b = at(ring, segment), at(ring, segment + 1)
            c, d = at(ring + 1, segment), at(ring + 1, segment + 1)
            indices += [a, b, c, b, d, c]
    normals = []
    for p in positions:
        n = (p[0], p[1], p[2] / BALL_DEPTH)
        length = math.sqrt(sum(v * v for v in n))
        normals.append(tuple(sig(v / length) for v in n))
    positions = [(sig(centre_x + BALL_RADIUS * p[0]), sig(BALL_Y + BALL_RADIUS * p[1]),
                  sig(BALL_RADIUS * BALL_DEPTH * p[2])) for p in positions]
    return positions, normals, indices


def build_gltf():
    binary, buffer_views, accessors = bytearray(), [], []

    def view(data, target):
        while len(binary) % 4:
            binary.append(0)
        buffer_views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data),
                             "target": target})
        binary.extend(data)
        return len(buffer_views) - 1

    def floats(values, kind):
        accessor = {"bufferView": view(b"".join(struct.pack("<fff", *v) for v in values), 34962),
                    "componentType": 5126, "count": len(values), "type": kind}
        stored = [struct.unpack("<fff", struct.pack("<fff", *v)) for v in values]
        accessor["min"] = [min(v[i] for v in stored) for i in range(3)]
        accessor["max"] = [max(v[i] for v in stored) for i in range(3)]
        accessors.append(accessor)
        return len(accessors) - 1

    materials = [
        {"name": "wall", "pbrMetallicRoughness": {"baseColorFactor": [0.0, 0.0, 0.0, 1.0],
                                                  "metallicFactor": 0.0, "roughnessFactor": 1.0}},
        {"name": "bars", "pbrMetallicRoughness": {"baseColorFactor": [0.0, 0.0, 0.0, 1.0],
                                                  "metallicFactor": 0.0, "roughnessFactor": 1.0},
         "emissiveFactor": [1.0, 1.0, 1.0]},
    ]
    primitives = []

    def add(mesh, material):
        positions, normals, indices = mesh
        accessors.append({"bufferView": view(struct.pack(f"<{len(indices)}H", *indices), 34963),
                          "componentType": 5123, "count": len(indices), "type": "SCALAR"})
        index_accessor = len(accessors) - 1
        primitives.append({"attributes": {"POSITION": floats(positions, "VEC3"),
                                          "NORMAL": floats(normals, "VEC3")},
                           "indices": index_accessor, "material": material})

    add(quad(-5.0, -3.0, 5.0, 3.0, WALL_Z), 0)
    # Every bar in one primitive: verticals just in front of the wall, horizontals
    # just in front of those.
    positions, normals, indices = [], [], []

    def bar(x0, y0, x1, y1, z):
        base = len(positions)
        p, n, i = quad(sig(x0), sig(y0), sig(x1), sig(y1), z)
        positions.extend(p)
        normals.extend(n)
        indices.extend(base + v for v in i)

    count = int(round(4.0 / VERTICAL_SPACING))
    for step in range(-count, count + 1):
        x = step * VERTICAL_SPACING
        bar(x - BAR_WIDTH / 2.0, -2.8, x + BAR_WIDTH / 2.0, 2.8, WALL_Z + 0.01)
    count = int(round(2.4 / HORIZONTAL_SPACING))
    for step in range(-count, count + 1):
        y = step * HORIZONTAL_SPACING + HORIZONTAL_SPACING / 2.0
        bar(-4.8, y - BAR_WIDTH / 2.0, 4.8, y + BAR_WIDTH / 2.0, WALL_Z + 0.02)
    add((positions, normals, indices), 1)

    glass = []
    for column, item in enumerate(SHEETS):
        materials.append(glass_material(item))
        add(sheet(COLUMNS_X[column]), len(materials) - 1)
        glass.append({"kind": "sheet", "material": len(materials) - 1, "column": column, **item})
    for column, item in enumerate(BALLS):
        materials.append(glass_material(item))
        add(ball(COLUMNS_X[column]), len(materials) - 1)
        glass.append({"kind": "lens", "material": len(materials) - 1, "column": column, **item})

    gltf = {
        "asset": {"version": "2.0", "generator": GENERATOR},
        "extensionsUsed": ["KHR_materials_dispersion", "KHR_materials_ior",
                           "KHR_materials_transmission", "KHR_materials_volume"],
        "scene": 0,
        "scenes": [{"name": "dispersion glass", "nodes": [0]}],
        "nodes": [{"name": "glass", "mesh": 0}],
        "meshes": [{"name": "glass", "primitives": primitives}],
        "materials": materials,
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(binary),
                     "uri": "data:application/octet-stream;base64," +
                            base64.b64encode(bytes(binary)).decode("ascii")}],
    }
    return ((json.dumps(gltf, indent=1, ensure_ascii=True) + "\n").encode("ascii"),
            len(primitives), len(materials), glass)


def guid(sub_ordinal, source_key):
    """UUIDv7-shaped and deterministic, in a block of its own (0x01A1D0...04)."""
    tail = hashlib.sha256(f"{FILE}/{source_key}".encode("ascii")).hexdigest()[:12]
    timestamp = 0x01A1D0000000 + 4
    return (f"{timestamp >> 16:08x}-{timestamp & 0xFFFF:04x}-{0x7000 | (sub_ordinal & 0xFFF):04x}-"
            f"{0x8000 | ((sub_ordinal >> 12) & 0x3FFF):04x}-{tail}")


def build_sidecar(primitive_count, material_count, glass):
    subassets, ordinal, material_guids = [], 1, {}
    for index in range(material_count):
        key = f"materials/{index}"
        material_guids[index] = guid(ordinal, key)
        subassets.append({"guid": material_guids[index], "assetType": "iridium.material",
                          "sourceKey": key})
        ordinal += 1
    for index in range(primitive_count):
        key = f"nodes/0/meshes/0/primitives/{index}"
        subassets.append({"guid": guid(ordinal, key), "assetType": "iridium.model-primitive",
                          "sourceKey": key})
        ordinal += 1
    subassets.sort(key=lambda entry: entry["sourceKey"])
    # The open sheets are thin glass of a stated thickness; the closed balls
    # classify themselves as layered glass.
    policies = {material_guids[item["material"]]: {
        "schema_version": 1, "class": "thin_glass", "quality": "ordinary2", "priority": 0,
        "thin_sheet_thickness_m": SHEET_THICKNESS_M} for item in glass if item["kind"] == "sheet"}
    sidecar = {
        "schemaVersion": 1,
        "assetGuid": guid(0, ""),
        "assetType": "iridium.model",
        "importer": {"id": "iridium.gltf-model", "version": 8},
        "settings": {"schemaVersion": 2, "values": {
            "bake_node_transforms": True,
            "generate_missing_tangents": True,
            "import_scale": 1.0,
            "preserve_rt_geometry": True,
            "transparency_execution_mode": "classified",
            "transparency_policies": policies,
        }},
        "subassets": subassets,
        "tags": ["m9d-d6-dispersion-fixture", "tracked"],
    }
    return (json.dumps(sidecar, indent=2, ensure_ascii=True) + "\n").encode("ascii")


def region(item):
    """The pixel rectangle that holds the glass, [x0, y0, x1, y1), with a margin."""
    x = COLUMNS_X[item["column"]]
    if item["kind"] == "sheet":
        half_w = SHEET_SIZE[0] / 2.0 * math.cos(math.radians(SHEET_TURN_DEGREES))
        depth = SHEET_SIZE[0] / 2.0 * math.sin(math.radians(SHEET_TURN_DEGREES))
        corners = [project(x - half_w, SHEET_Y + sy * SHEET_SIZE[1] / 2.0, depth)
                   for sy in (-1, 1)] + \
                  [project(x + half_w, SHEET_Y + sy * SHEET_SIZE[1] / 2.0, -depth)
                   for sy in (-1, 1)]
    else:
        corners = [project(x + sx * BALL_RADIUS, BALL_Y + sy * BALL_RADIUS,
                           sz * BALL_RADIUS * BALL_DEPTH)
                   for sx in (-1, 1) for sy in (-1, 1) for sz in (-1, 0, 1)]
    xs, ys = [c[0] for c in corners], [c[1] for c in corners]
    return [max(int(min(xs)) - 8, 0), max(int(min(ys)) - 8, 0),
            min(int(max(xs)) + 9, WIDTH), min(int(max(ys)) + 9, HEIGHT)]


def generate():
    gltf, primitive_count, material_count, glass = build_gltf()
    sidecar = build_sidecar(primitive_count, material_count, glass)
    sidecar_name = FILE + ".iridium.meta"
    regions = [{"name": item["name"], "kind": item["kind"], "rect_px": region(item),
                "ior": item["ior"], "dispersion": item["dispersion"],
                "roughness": item["roughness"]} for item in glass]
    target = [CAMERA[0], CAMERA[1], CAMERA[2] - 1.0]

    def fixture(identifier, motion, behaviour):
        factory = {"kind": "composition", "entities": [{"id": "glass", "node": 0}]}
        if motion:
            factory["camera_motion"] = {"path": {"period_frames": PAN_FRAMES, "cuts": [0], "keyframes": [
                {"frame": 0, "position": [-PAN_METRES / 2.0, CAMERA[1], CAMERA[2]],
                 "target": [-PAN_METRES / 2.0, target[1], target[2]]},
                {"frame": PAN_FRAMES - 1, "position": [PAN_METRES / 2.0, CAMERA[1], CAMERA[2]],
                 "target": [PAN_METRES / 2.0, target[1], target[2]]}]}}
        return {
            "id": identifier,
            "revision": 1,
            "required": True,
            "source_asset": FILE,
            "environment": {"kind": "procedural_constant", "constant_linear_rgb": [0.0, 0.0, 0.0]},
            "camera": {"id": identifier.replace("_v1", "_cam_v1"), "position": list(CAMERA),
                       "target": target, "up": [0.0, 1.0, 0.0],
                       "vertical_fov_degrees": FOV_DEGREES, "near": 0.05, "far": 100.0},
            "scene_factory": factory,
            "lights": [],
            "output_label": identifier,
            "warmup_frames": 48,
            "measured_frames": 16,
            "content_files": [
                {"path": FILE, "sha256": hashlib.sha256(gltf).hexdigest()},
                {"path": sidecar_name, "sha256": hashlib.sha256(sidecar).hexdigest()},
            ],
            "expected_behavior": behaviour,
            "unavailable_capabilities": [],
            "dispersion_evaluation": {
                "schema": "iridium.m9d.dispersion_fixture.v1",
                "resolution": [WIDTH, HEIGHT],
                "convention": "Pixel rectangles are [x0, y0, x1, y1), origin top-left, for the "
                              "still camera; the pan keeps the glass inside them plus its travel.",
                "sidecar": sidecar_name,
                "pan_travel_px": int(math.ceil(PAN_METRES * pixels_per_metre())),
                "glass": regions,
            },
        }

    manifest = {
        "schema_version": 1,
        "generator": GENERATOR,
        "fixtures": [
            fixture("m9d_dispersion_still_v1", False, [
                "Four turned glass sheets above four glass lenses, in front of white bars on "
                "black. The first sheet has no dispersion and shows white bars.",
                "Every other piece of glass shows the bars with colour fringes, wider for "
                "larger dispersion; with dispersion off every piece shows white bars."]),
            fixture("m9d_dispersion_pan_v1", True, [
                "The same scene with the camera moving 0.6 m sideways over 120 frames.",
                "The fringes move with the glass without crawling noise."]),
        ],
    }
    manifest_bytes = (json.dumps(manifest, indent=1, ensure_ascii=True) + "\n").encode("ascii")
    return {FILE: gltf, sidecar_name: sidecar, "dispersion-manifest.v1.json": manifest_bytes}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true",
                        help="verify the files instead of writing them")
    arguments = parser.parse_args()
    files = generate()
    status = 0
    for name, data in files.items():
        path = OUT / name
        if arguments.check:
            if not path.exists() or path.read_bytes() != data:
                print(f"out of date: {path.relative_to(REPO)}", file=sys.stderr)
                status = 1
        else:
            path.write_bytes(data)
            print(f"wrote {path.relative_to(REPO)} ({len(data)} bytes)")
    if arguments.check and status == 0:
        print("dispersion fixture is up to date")
    return status


if __name__ == "__main__":
    sys.exit(main())
