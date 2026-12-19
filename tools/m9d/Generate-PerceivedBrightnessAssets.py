"""M9d D7: generates the perceived-brightness fixture.

Eight glowing signs on a dim wall, at native 4K, with no lights. Every sign has the
same luminance: a light meter reads them all alike. To the eye the saturated ones,
blue and red above all, look brighter than the white one (the Helmholtz-Kohlrausch
effect).

    hk_signs.gltf                  the model (plain glTF)
    hk_signs.gltf.iridium.meta     its sidecar
    hk-manifest.v1.json            three fixtures: all eight signs, a close view of the
                                   red and blue signs, and a close view of the white one

tools/m9d/Run-PerceivedBrightnessEvaluation.ps1 captures them with and without emissive
balance and perceived-brightness metering; tools/m9d/Evaluate-PerceivedBrightness.py
scores the captures against its own evaluation of the model.

    python tools/m9d/Generate-PerceivedBrightnessAssets.py [--check]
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
GENERATOR = ("Iridium M9d perceived-brightness fixture generator "
             "(tools/m9d/Generate-PerceivedBrightnessAssets.py)")
FILE = "hk_signs.gltf"

WIDTH, HEIGHT, FOV_DEGREES = 3840, 2160, 40.0
CAMERA = (0.0, 0.0, 5.0)
COLUMNS_X, ROWS_Y, SIGN_SIZE = (-2.25, -0.75, 0.75, 2.25), (0.85, -0.85), 1.2
WALL_Z, WALL_LEVEL = -0.05, 0.0012
# Every sign's luminance, as a multiple of what a white emissive factor of 1 gives.
SIGN_LUMINANCE = 0.15
REC709_LUMINANCE = (0.2126, 0.7152, 0.0722)

SIGNS = [
    {"name": "white", "color": [1.0, 1.0, 1.0]},
    {"name": "yellow", "color": [1.0, 1.0, 0.0]},
    {"name": "orange", "color": [1.0, 0.25, 0.0]},
    {"name": "green", "color": [0.0, 1.0, 0.0]},
    {"name": "cyan", "color": [0.0, 1.0, 1.0]},
    {"name": "magenta", "color": [1.0, 0.0, 1.0]},
    {"name": "red", "color": [1.0, 0.0, 0.0]},
    {"name": "blue", "color": [0.0, 0.0, 1.0]},
]


def sig(value, digits=7):
    return float(f"{value:.{digits}g}")


def strength(color):
    return sig(SIGN_LUMINANCE / sum(w * c for w, c in zip(REC709_LUMINANCE, color)))


def centre(index):
    row, column = divmod(index, len(COLUMNS_X))
    return COLUMNS_X[column], ROWS_Y[row]


def rect_px(index, camera):
    scale = (HEIGHT / 2.0) / (camera[2] * math.tan(math.radians(FOV_DEGREES / 2.0)))
    x, y = centre(index)
    half = SIGN_SIZE / 2.0
    box = [WIDTH / 2.0 + (x - half - camera[0]) * scale, HEIGHT / 2.0 - (y + half - camera[1]) * scale,
           WIDTH / 2.0 + (x + half - camera[0]) * scale, HEIGHT / 2.0 - (y - half - camera[1]) * scale]
    # Inset, and clipped to the frame.
    return [max(int(math.ceil(box[0])) + 8, 0), max(int(math.ceil(box[1])) + 8, 0),
            min(int(box[2]) - 8, WIDTH), min(int(box[3]) - 8, HEIGHT)]


def build_gltf():
    binary, buffer_views, accessors = bytearray(), [], []

    def view(data, target):
        while len(binary) % 4:
            binary.append(0)
        buffer_views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data),
                             "target": target})
        binary.extend(data)
        return len(buffer_views) - 1

    def floats(values):
        accessor = {"bufferView": view(b"".join(struct.pack("<fff", *v) for v in values), 34962),
                    "componentType": 5126, "count": len(values), "type": "VEC3"}
        stored = [struct.unpack("<fff", struct.pack("<fff", *v)) for v in values]
        accessor["min"] = [min(v[i] for v in stored) for i in range(3)]
        accessor["max"] = [max(v[i] for v in stored) for i in range(3)]
        accessors.append(accessor)
        return len(accessors) - 1

    materials, primitives = [], []

    def quad(x0, y0, x1, y1, z, material):
        accessors.append({"bufferView": view(struct.pack("<6H", 0, 1, 2, 0, 2, 3), 34963),
                          "componentType": 5123, "count": 6, "type": "SCALAR"})
        indices = len(accessors) - 1
        positions = [(sig(x0), sig(y0), z), (sig(x1), sig(y0), z), (sig(x1), sig(y1), z),
                     (sig(x0), sig(y1), z)]
        primitives.append({"attributes": {"POSITION": floats(positions),
                                          "NORMAL": floats([(0.0, 0.0, 1.0)] * 4)},
                           "indices": indices, "material": material})

    def emitter(name, color, value):
        materials.append({
            "name": name,
            "pbrMetallicRoughness": {"baseColorFactor": [0.0, 0.0, 0.0, 1.0],
                                     "metallicFactor": 0.0, "roughnessFactor": 1.0},
            "emissiveFactor": color,
            "extensions": {"KHR_materials_emissive_strength": {"emissiveStrength": value}}})
        return len(materials) - 1

    quad(-6.0, -4.0, 6.0, 4.0, WALL_Z, emitter("wall", [1.0, 1.0, 1.0], WALL_LEVEL))
    half = SIGN_SIZE / 2.0
    for index, sign in enumerate(SIGNS):
        x, y = centre(index)
        quad(x - half, y - half, x + half, y + half, 0.0,
             emitter(sign["name"], sign["color"], strength(sign["color"])))

    gltf = {
        "asset": {"version": "2.0", "generator": GENERATOR},
        "extensionsUsed": ["KHR_materials_emissive_strength"],
        "scene": 0,
        "scenes": [{"name": "equal-luminance signs", "nodes": [0]}],
        "nodes": [{"name": "signs", "mesh": 0}],
        "meshes": [{"name": "signs", "primitives": primitives}],
        "materials": materials,
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(binary),
                     "uri": "data:application/octet-stream;base64," +
                            base64.b64encode(bytes(binary)).decode("ascii")}],
    }
    return ((json.dumps(gltf, indent=1, ensure_ascii=True) + "\n").encode("ascii"),
            len(primitives), len(materials))


def guid(sub_ordinal, source_key):
    """UUIDv7-shaped and deterministic, in a block of its own (0x01A1D0...05)."""
    tail = hashlib.sha256(f"{FILE}/{source_key}".encode("ascii")).hexdigest()[:12]
    timestamp = 0x01A1D0000000 + 5
    return (f"{timestamp >> 16:08x}-{timestamp & 0xFFFF:04x}-{0x7000 | (sub_ordinal & 0xFFF):04x}-"
            f"{0x8000 | ((sub_ordinal >> 12) & 0x3FFF):04x}-{tail}")


def build_sidecar(primitive_count, material_count):
    subassets, ordinal = [], 1
    for index in range(material_count):
        key = f"materials/{index}"
        subassets.append({"guid": guid(ordinal, key), "assetType": "iridium.material",
                          "sourceKey": key})
        ordinal += 1
    for index in range(primitive_count):
        key = f"nodes/0/meshes/0/primitives/{index}"
        subassets.append({"guid": guid(ordinal, key), "assetType": "iridium.model-primitive",
                          "sourceKey": key})
        ordinal += 1
    subassets.sort(key=lambda entry: entry["sourceKey"])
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
            "transparency_policies": {},
        }},
        "subassets": subassets,
        "tags": ["m9d-d7-perceived-brightness-fixture", "tracked"],
    }
    return (json.dumps(sidecar, indent=2, ensure_ascii=True) + "\n").encode("ascii")


def generate():
    gltf, primitive_count, material_count = build_gltf()
    sidecar = build_sidecar(primitive_count, material_count)
    sidecar_name = FILE + ".iridium.meta"

    def fixture(identifier, camera, shown, behaviour):
        return {
            "id": identifier,
            "revision": 1,
            "required": True,
            "source_asset": FILE,
            "environment": {"kind": "procedural_constant", "constant_linear_rgb": [0.0, 0.0, 0.0]},
            "camera": {"id": identifier.replace("_v1", "_cam_v1"), "position": list(camera),
                       "target": [camera[0], camera[1], camera[2] - 1.0], "up": [0.0, 1.0, 0.0],
                       "vertical_fov_degrees": FOV_DEGREES, "near": 0.05, "far": 100.0},
            "scene_factory": {"kind": "composition", "entities": [{"id": "signs", "node": 0}]},
            "lights": [],
            "output_label": identifier,
            "warmup_frames": 16,
            "measured_frames": 8,
            "content_files": [
                {"path": FILE, "sha256": hashlib.sha256(gltf).hexdigest()},
                {"path": sidecar_name, "sha256": hashlib.sha256(sidecar).hexdigest()},
            ],
            "expected_behavior": behaviour,
            "unavailable_capabilities": [],
            "perceived_brightness_evaluation": {
                "schema": "iridium.m9d.perceived_brightness_fixture.v1",
                "resolution": [WIDTH, HEIGHT],
                "convention": "Pixel rectangles are [x0, y0, x1, y1), origin top-left, in the "
                              "scene-linear capture.",
                "sidecar": sidecar_name,
                "sign_luminance": SIGN_LUMINANCE,
                "signs": [{"name": SIGNS[index]["name"],
                           "color_linear_rec709": SIGNS[index]["color"],
                           "strength": strength(SIGNS[index]["color"]),
                           "rect_px": rect_px(index, camera)} for index in shown],
            },
        }

    manifest = {
        "schema_version": 1,
        "generator": GENERATOR,
        "fixtures": [
            fixture("m9d_hk_signs_v1", CAMERA, range(len(SIGNS)), [
                "Eight glowing signs, four across and two down, all of the same luminance: "
                "white, yellow, orange, green, cyan, magenta, red, blue.",
                "As authored, the blue and red signs look brighter than the white one. With "
                "emissive balance they look alike and measure dimmer."]),
            fixture("m9d_hk_saturated_v1", (1.5, -0.85, 2.6), (6, 7), [
                "The red and blue signs fill most of the frame.",
                "Auto exposure by luminance treats them like white signs of that luminance; "
                "by perceived brightness it exposes them darker."]),
            fixture("m9d_hk_neutral_v1", (-2.25, 0.85, 1.6), (0,), [
                "The white sign fills the frame.",
                "Auto exposure is the same by luminance and by perceived brightness."]),
        ],
    }
    manifest_bytes = (json.dumps(manifest, indent=1, ensure_ascii=True) + "\n").encode("ascii")
    return {FILE: gltf, sidecar_name: sidecar, "hk-manifest.v1.json": manifest_bytes}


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
        print("perceived-brightness fixture is up to date")
    return status


if __name__ == "__main__":
    sys.exit(main())
