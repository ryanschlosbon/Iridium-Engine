#!/usr/bin/env python3
"""Generates the M9d D3 wide-gamut texture fixture (assets/benchmarks/m9d).

    python tools/m9d/Generate-GamutAssets.py            (rewrite the files)
    python tools/m9d/Generate-GamutAssets.py --check    (fail if they are out of date)

One model, gamut_charts.gltf, with three small chart textures: the same twelve code
values read as Display P3, as Rec.2020 and as ACEScg. Each chart is shown three ways
(three rows of quads, one column per gamut):

    emissive   an emissive texture on a black surface: the scene-linear capture is the
               emissive colour
    albedo     a base colour texture on a rough dielectric: black without lights; the
               base-color debug view shows the base colour (both opaque paths)
    unlit      a base colour texture on a KHR_materials_unlit surface: the scene-linear
               capture is the base colour (the forward material path)

The Display P3 and Rec.2020 PNGs declare their gamut in a cICP chunk; no code point
exists for AP1, so the ACEScg chart is tagged by name. Two sidecars cook the model:

    gamut_charts.gltf.iridium.meta          "texture_color_spaces": from-file, from-file,
                                            acescg (the colours are read correctly)
    gamut_charts.untagged.sidecar.json      no setting: glTF's rule, every image is sRGB
                                            (not named *.iridium.meta: it repeats the
                                            asset's IDs, and the editor's catalog must
                                            see one sidecar per asset)

The manifest records, per patch, where it lands on screen, the ACEScg colour it should
produce (`truth_acescg`) and what reading it as sRGB produces (`srgb_read_acescg`).
Everything is engine-authored and deterministic; no third-party content.
"""

import argparse
import base64
import hashlib
import json
import math
import pathlib
import struct
import sys
import zlib

REPO = pathlib.Path(__file__).resolve().parents[2]
OUT = REPO / "assets" / "benchmarks" / "m9d"
GENERATOR = "Iridium M9d wide-gamut texture fixture generator (tools/m9d/Generate-GamutAssets.py)"

WIDTH, HEIGHT, FOV_DEGREES = 3840, 2160, 40.0
CAMERA = (0.0, 0.0, 5.0)

# Twelve patches, four across and three down: the primaries and secondaries at full
# code value, half-level primaries, an orange, a grey and white.
PATCH_COLUMNS, PATCH_ROWS, PATCH_PIXELS = 4, 3, 16
CODES = [
    (255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0),
    (0, 255, 255), (255, 0, 255), (128, 0, 0), (0, 128, 0),
    (0, 0, 128), (255, 128, 0), (128, 128, 128), (255, 255, 255),
]

D65 = (0.3127, 0.3290)
ACES_WHITE = (0.32168, 0.33767)
GAMUTS = [
    # key, setting, cICP (primaries, transfer) or None, primaries
    ("display-p3", "from-file", (12, 13), ((0.680, 0.320), (0.265, 0.690), (0.150, 0.060), D65)),
    ("rec2020", "from-file", (9, 13), ((0.708, 0.292), (0.170, 0.797), (0.131, 0.046), D65)),
    ("acescg", "acescg", None, ((0.713, 0.293), (0.165, 0.830), (0.128, 0.044), ACES_WHITE)),
]
AP1 = GAMUTS[2][3]
ROWS = ["emissive", "albedo", "unlit"]

# The engine's frozen linear Rec.709 -> ACEScg matrix (src/renderer/color/SceneColor.cpp).
REC709_TO_ACESCG = [
    [0.6130974024, 0.3395231462, 0.0473794514],
    [0.0701937225, 0.9163538791, 0.0134523984],
    [0.0206155929, 0.1095697729, 0.8698146342],
]


# --- Colour math ------------------------------------------------------------------------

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


def rgb_to_xyz(primaries):
    red, green, blue, white = primaries
    columns = [xy_to_xyz(red), xy_to_xyz(green), xy_to_xyz(blue)]
    m = [[columns[c][r] for c in range(3)] for r in range(3)]
    scale = mat_vec(mat_inverse(m), xy_to_xyz(white))
    return [[m[r][c] * scale[c] for c in range(3)] for r in range(3)]


BRADFORD = [[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367], [0.0389, -0.0685, 1.0296]]


def bradford(source_white, destination_white):
    s = mat_vec(BRADFORD, xy_to_xyz(source_white))
    d = mat_vec(BRADFORD, xy_to_xyz(destination_white))
    scale = [[d[0] / s[0], 0, 0], [0, d[1] / s[1], 0], [0, 0, d[2] / s[2]]]
    return mat_mul(mat_inverse(BRADFORD), mat_mul(scale, BRADFORD))


def to_acescg(primaries):
    """Linear RGB in `primaries` to ACEScg, Bradford between the whites."""
    if primaries == AP1:
        return [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]]
    return mat_mul(mat_inverse(rgb_to_xyz(AP1)),
                   mat_mul(bradford(primaries[3], AP1[3]), rgb_to_xyz(primaries)))


def decode_srgb(encoded):
    return encoded / 12.92 if encoded <= 0.04045 else ((encoded + 0.055) / 1.055) ** 2.4


def sig(value, digits=9):
    return float(f"{value:.{digits}g}")


# --- PNG --------------------------------------------------------------------------------

def png_chunk(kind, data):
    return (struct.pack(">I", len(data)) + kind + data +
            struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))


def chart_png(cicp):
    width, height = PATCH_COLUMNS * PATCH_PIXELS, PATCH_ROWS * PATCH_PIXELS
    rows = bytearray()
    for y in range(height):
        rows.append(0)   # filter type: none
        for x in range(width):
            rows.extend(CODES[(y // PATCH_PIXELS) * PATCH_COLUMNS + x // PATCH_PIXELS])
    png = b"\x89PNG\r\n\x1a\n"
    png += png_chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    if cicp is not None:
        # Colour primaries, transfer function, matrix coefficients (0: RGB), full range.
        png += png_chunk(b"cICP", bytes([cicp[0], cicp[1], 0, 1]))
    png += png_chunk(b"IDAT", zlib.compress(bytes(rows), 9))
    png += png_chunk(b"IEND", b"")
    return png


# --- Geometry ---------------------------------------------------------------------------

def pixels_per_metre():
    return (HEIGHT / 2.0) / (CAMERA[2] * math.tan(math.radians(FOV_DEGREES / 2.0)))


def unproject(px, py):
    scale = pixels_per_metre()
    return (sig(CAMERA[0] + (px - WIDTH / 2.0) / scale, 7),
            sig(CAMERA[1] + (HEIGHT / 2.0 - py) / scale, 7), 0.0)


# Each quad covers a whole number of pixels per patch, so patch edges fall on pixels.
QUAD_PX = (PATCH_COLUMNS * 280, PATCH_ROWS * 200)   # 1120 x 600
MARGIN_PX = ((WIDTH - 3 * QUAD_PX[0]) // 4, (HEIGHT - 3 * QUAD_PX[1]) // 4)


def quad_rect(row, column):
    x0 = MARGIN_PX[0] + column * (QUAD_PX[0] + MARGIN_PX[0])
    y0 = MARGIN_PX[1] + row * (QUAD_PX[1] + MARGIN_PX[1])
    return x0, y0, x0 + QUAD_PX[0], y0 + QUAD_PX[1]


def material(row, texture):
    reference = {"index": texture}
    if row == "emissive":
        return {"name": f"emissive_{texture}",
                "pbrMetallicRoughness": {"baseColorFactor": [0.0, 0.0, 0.0, 1.0],
                                         "metallicFactor": 0.0, "roughnessFactor": 1.0},
                "emissiveFactor": [1.0, 1.0, 1.0], "emissiveTexture": reference}
    result = {"name": f"{row}_{texture}",
              "pbrMetallicRoughness": {"baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                                       "baseColorTexture": reference,
                                       "metallicFactor": 0.0, "roughnessFactor": 1.0}}
    if row == "unlit":
        result["extensions"] = {"KHR_materials_unlit": {}}
    return result


def build_gltf(images):
    binary, buffer_views, accessors = bytearray(), [], []

    def view(data, target):
        while len(binary) % 4:
            binary.append(0)
        buffer_views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data),
                             "target": target})
        binary.extend(data)
        return len(buffer_views) - 1

    def floats(values, kind):
        width = len(values[0])
        accessor = {"bufferView": view(b"".join(struct.pack("<" + "f" * width, *v) for v in values),
                                       34962),
                    "componentType": 5126, "count": len(values), "type": kind}
        if kind == "VEC3":
            stored = [struct.unpack("<fff", struct.pack("<fff", *v)) for v in values]
            accessor["min"] = [min(v[i] for v in stored) for i in range(3)]
            accessor["max"] = [max(v[i] for v in stored) for i in range(3)]
        accessors.append(accessor)
        return len(accessors) - 1

    materials, meshes, nodes, primitive_keys = [], [], [], []
    for row_index, row in enumerate(ROWS):
        primitives = []
        for column in range(len(GAMUTS)):
            x0, y0, x1, y1 = quad_rect(row_index, column)
            top_left, bottom_right = unproject(x0, y0), unproject(x1, y1)
            left, top, right, bottom = top_left[0], top_left[1], bottom_right[0], bottom_right[1]
            # Counter-clockwise seen from +Z; v = 0 is the top of the image.
            positions = [(left, bottom, 0.0), (right, bottom, 0.0), (right, top, 0.0), (left, top, 0.0)]
            uvs = [(0.0, 1.0), (1.0, 1.0), (1.0, 0.0), (0.0, 0.0)]
            materials.append(material(row, column))
            accessors.append({"bufferView": view(struct.pack("<6H", 0, 1, 2, 0, 2, 3), 34963),
                              "componentType": 5123, "count": 6, "type": "SCALAR"})
            indices = len(accessors) - 1
            primitives.append({
                "attributes": {"POSITION": floats(positions, "VEC3"),
                               "NORMAL": floats([(0.0, 0.0, 1.0)] * 4, "VEC3"),
                               "TEXCOORD_0": floats(uvs, "VEC2")},
                "indices": indices, "material": len(materials) - 1})
            primitive_keys.append(f"nodes/{row_index}/meshes/{row_index}/primitives/{column}")
        meshes.append({"name": row, "primitives": primitives})
        nodes.append({"name": row, "mesh": row_index})

    gltf = {
        "asset": {"version": "2.0", "generator": GENERATOR},
        "extensionsUsed": ["KHR_materials_unlit"],
        "scene": 0,
        "scenes": [{"name": "gamut charts", "nodes": list(range(len(nodes)))}],
        "nodes": nodes,
        "meshes": meshes,
        "materials": materials,
        # Nearest filtering and clamped edges: every screen pixel of a patch reads the
        # patch's own texel.
        "samplers": [{"magFilter": 9728, "minFilter": 9728, "wrapS": 33071, "wrapT": 33071}],
        "textures": [{"sampler": 0, "source": index} for index in range(len(images))],
        "images": [{"name": GAMUTS[index][0], "mimeType": "image/png",
                    "uri": "data:image/png;base64," + base64.b64encode(png).decode("ascii")}
                   for index, png in enumerate(images)],
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(binary),
                     "uri": "data:application/octet-stream;base64," +
                            base64.b64encode(bytes(binary)).decode("ascii")}],
    }
    text = json.dumps(gltf, indent=1, ensure_ascii=True) + "\n"
    return text.encode("ascii"), primitive_keys, len(materials)


# --- Sidecars and manifest ---------------------------------------------------------------

FILE = "gamut_charts.gltf"


def guid(sub_ordinal, source_key):
    """UUIDv7-shaped and deterministic, in a block of its own (0x01A1D0...)."""
    tail = hashlib.sha256(f"{FILE}/{source_key}".encode("ascii")).hexdigest()[:12]
    timestamp = 0x01A1D0000000 + 1
    return (f"{timestamp >> 16:08x}-{timestamp & 0xFFFF:04x}-{0x7000 | (sub_ordinal & 0xFFF):04x}-"
            f"{0x8000 | ((sub_ordinal >> 12) & 0x3FFF):04x}-{tail}")


def build_sidecar(material_count, primitive_keys, tagged):
    subassets, ordinal, image_guids = [], 1, []
    for index in range(material_count):
        key = f"materials/{index}"
        subassets.append({"guid": guid(ordinal, key), "assetType": "iridium.material",
                          "sourceKey": key})
        ordinal += 1
    for key in primitive_keys:
        subassets.append({"guid": guid(ordinal, key), "assetType": "iridium.model-primitive",
                          "sourceKey": key})
        ordinal += 1
    for index in range(len(GAMUTS)):
        key = f"images/{index}"
        image_guids.append(guid(ordinal, key))
        subassets.append({"guid": image_guids[-1], "assetType": "iridium.texture",
                          "sourceKey": key})
        ordinal += 1
    subassets.sort(key=lambda entry: entry["sourceKey"])
    values = {
        "bake_node_transforms": True,
        "generate_missing_tangents": True,
        "import_scale": 1.0,
        "preserve_rt_geometry": True,
        "transparency_execution_mode": "classified",
        "transparency_policies": {},
    }
    if tagged:
        values["texture_color_spaces"] = {
            image_guids[index]: GAMUTS[index][1] for index in range(len(GAMUTS))}
    sidecar = {
        "schemaVersion": 1,
        "assetGuid": guid(0, ""),
        "assetType": "iridium.model",
        "importer": {"id": "iridium.gltf-model", "version": 7},
        "settings": {"schemaVersion": 2, "values": values},
        "subassets": subassets,
        "tags": ["m9d-d3-gamut-fixture", "tracked"],
    }
    return (json.dumps(sidecar, indent=2, ensure_ascii=True) + "\n").encode("ascii")


def patch_records():
    records = []
    for row_index, row in enumerate(ROWS):
        for column, (key, _, _, primaries) in enumerate(GAMUTS):
            x0, y0, x1, y1 = quad_rect(row_index, column)
            matrix = to_acescg(primaries)
            patch_w, patch_h = QUAD_PX[0] // PATCH_COLUMNS, QUAD_PX[1] // PATCH_ROWS
            patches = []
            for index, code in enumerate(CODES):
                linear = [decode_srgb(c / 255.0) for c in code]
                px0 = x0 + (index % PATCH_COLUMNS) * patch_w
                py0 = y0 + (index // PATCH_COLUMNS) * patch_h
                patches.append({
                    "code": list(code),
                    "rect_px": [px0, py0, px0 + patch_w, py0 + patch_h],
                    "truth_acescg": [sig(v) for v in mat_vec(matrix, linear)],
                    "srgb_read_acescg": [sig(v) for v in mat_vec(REC709_TO_ACESCG, linear)],
                })
            records.append({"row": row, "gamut": key, "rect_px": [x0, y0, x1, y1],
                            "patches": patches})
    return records


def generate():
    images = [chart_png(cicp) for _, _, cicp, _ in GAMUTS]
    gltf, primitive_keys, material_count = build_gltf(images)
    tagged = build_sidecar(material_count, primitive_keys, True)
    untagged = build_sidecar(material_count, primitive_keys, False)
    sidecar_name = FILE + ".iridium.meta"
    untagged_name = "gamut_charts.untagged.sidecar.json"
    manifest = {
        "schema_version": 1,
        "generator": GENERATOR,
        "fixtures": [{
            "id": "m9d_gamut_charts_v1",
            "revision": 1,
            "required": True,
            "source_asset": FILE,
            "environment": {"kind": "procedural_constant", "constant_linear_rgb": [0.0, 0.0, 0.0]},
            "camera": {"id": "m9d_gamut_cam_v1", "position": list(CAMERA),
                       "target": [CAMERA[0], CAMERA[1], CAMERA[2] - 1.0], "up": [0.0, 1.0, 0.0],
                       "vertical_fov_degrees": FOV_DEGREES, "near": 0.05, "far": 100.0},
            "scene_factory": {"kind": "composition", "entities": [
                {"id": row, "node": index} for index, row in enumerate(ROWS)]},
            "lights": [],
            "output_label": "m9d_gamut_charts_v1",
            "warmup_frames": 16,
            "measured_frames": 8,
            "content_files": [
                {"path": FILE, "sha256": hashlib.sha256(gltf).hexdigest()},
                {"path": sidecar_name, "sha256": hashlib.sha256(tagged).hexdigest()},
                {"path": untagged_name, "sha256": hashlib.sha256(untagged).hexdigest()},
            ],
            "expected_behavior": [
                "Nine charts of twelve flat patches: Display P3, Rec.2020 and ACEScg across; "
                "emissive, lit base colour and unlit base colour down, front-on at native 4K.",
                "Scene-linear capture, tagged cook: every emissive and unlit patch equals its "
                "gamut_evaluation truth_acescg; the lit row is black (no lights).",
                "Base-color debug view, tagged cook: every lit-row patch equals its truth_acescg.",
                "Untagged cook: patches equal srgb_read_acescg instead (glTF's sRGB rule).",
            ],
            "unavailable_capabilities": [],
            "gamut_evaluation": {
                "schema": "iridium.m9d.gamut_fixture.v1",
                "resolution": [WIDTH, HEIGHT],
                "exposure_ev": 0.0,
                "convention": "Pixel rectangles are [x0, y0, x1, y1), origin top-left. Colours are "
                              "scene-linear ACEScg: the scene capture's value before exposure.",
                "sidecars": {"tagged": sidecar_name, "untagged": untagged_name},
                "charts": patch_records(),
            },
        }],
    }
    manifest_bytes = (json.dumps(manifest, indent=1, ensure_ascii=True) + "\n").encode("ascii")
    return {FILE: gltf, sidecar_name: tagged, untagged_name: untagged,
            "gamut-manifest.v1.json": manifest_bytes}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true",
                        help="verify the files instead of writing them")
    arguments = parser.parse_args()
    stale = False
    for name, data in generate().items():
        path = OUT / name
        if arguments.check:
            if not path.exists() or path.read_bytes().replace(b"\r\n", b"\n") != data:
                print(f"out of date: {path.relative_to(REPO)}")
                stale = True
        else:
            OUT.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
            print(f"wrote {path.relative_to(REPO)} ({len(data)} bytes)")
    return 1 if stale else 0


if __name__ == "__main__":
    sys.exit(main())
