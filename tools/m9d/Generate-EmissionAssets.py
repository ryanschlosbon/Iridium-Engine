"""M9d D4: generates the temperature-emission fixture.

Twelve flat emissive panels, front on at native 4K, with no lights and a black
environment, so a panel's scene-linear value is its emission and nothing else. Each
panel has its own material. The model itself is plain glTF; the temperature emission
is an Iridium material edit, so it lives in the sidecar:

    emission_panels.gltf                    the model
    emission_panels.gltf.iridium.meta       with the emission edits ("on")
    emission_panels.off.sidecar.json        the same model with no edits ("off"; not
                                            named *.iridium.meta, so the editor's catalog
                                            sees one sidecar per asset)
    emission-manifest.v1.json               the fixture and what each panel should be

Row 1  colour only: the authored brightness with a blackbody's hue.
Row 2  physical: the luminance Planck's law gives, times the emissivity.
Row 3  the authored colour's brightness is kept; the emissive texture is a mask by
       its luminance in both modes; and a panel with no edit, as a control.

tools/m9d/Run-EmissionEvaluation.ps1 captures it and tools/m9d/Evaluate-Blackbody.py
scores it against its own integration of Planck's law.

    python tools/m9d/Generate-EmissionAssets.py [--check]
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
GENERATOR = "Iridium M9d temperature emission fixture generator (tools/m9d/Generate-EmissionAssets.py)"
FILE = "emission_panels.gltf"
EXTENSION = "IRIDIUM_materials_emission_temperature"

WIDTH, HEIGHT, FOV_DEGREES = 3840, 2160, 40.0
CAMERA = (0.0, 0.0, 5.0)
COLUMNS, ROWS = 4, 3
PANEL_PX = (760, 520)
MARGIN_PX = ((WIDTH - COLUMNS * PANEL_PX[0]) // (COLUMNS + 1),
             (HEIGHT - ROWS * PANEL_PX[1]) // (ROWS + 1))

WHITE = [1.0, 1.0, 1.0]
ORANGE = [1.0, 0.5, 0.25]
# Emissive textures: flat sRGB colours. Index into TEXTURES, or None.
TEXTURES = [(255, 128, 0), (128, 128, 128)]

# mode: 0 as authored, 1 colour only, 2 physical.
PANELS = [
    # Row 1: colour only, authored white at strength 1.
    {"name": "colour_1500k", "factor": WHITE, "strength": 1.0, "mode": 1, "kelvin": 1500.0},
    {"name": "colour_2700k", "factor": WHITE, "strength": 1.0, "mode": 1, "kelvin": 2700.0},
    {"name": "colour_5600k", "factor": WHITE, "strength": 1.0, "mode": 1, "kelvin": 5600.0},
    {"name": "colour_12000k", "factor": WHITE, "strength": 1.0, "mode": 1, "kelvin": 12000.0},
    # Row 2: physical. The imported material is black: the edit alone makes it glow.
    {"name": "physical_1000k", "factor": [0.0, 0.0, 0.0], "strength": 1.0, "mode": 2,
     "kelvin": 1000.0, "emissivity": 1.0},
    {"name": "physical_1500k", "factor": [0.0, 0.0, 0.0], "strength": 1.0, "mode": 2,
     "kelvin": 1500.0, "emissivity": 1.0},
    {"name": "physical_2042k_half", "factor": [0.0, 0.0, 0.0], "strength": 1.0, "mode": 2,
     "kelvin": 2042.0, "emissivity": 0.5},
    {"name": "physical_3200k_2pct", "factor": [0.0, 0.0, 0.0], "strength": 1.0, "mode": 2,
     "kelvin": 3200.0, "emissivity": 0.02},
    # Row 3.
    {"name": "colour_2700k_orange_x4", "factor": ORANGE, "strength": 4.0, "mode": 1,
     "kelvin": 2700.0},
    {"name": "colour_2700k_orange_mask", "factor": WHITE, "strength": 2.0, "mode": 1,
     "kelvin": 2700.0, "texture": 0},
    {"name": "physical_1500k_grey_mask", "factor": WHITE, "strength": 1.0, "mode": 2,
     "kelvin": 1500.0, "emissivity": 1.0, "texture": 1},
    {"name": "authored_orange_x2", "factor": ORANGE, "strength": 2.0, "mode": 0},
]


def sig(value, digits=7):
    return float(f"{value:.{digits}g}")


def png_chunk(kind, data):
    return (struct.pack(">I", len(data)) + kind + data +
            struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))


def flat_png(code, size=16):
    rows = b"".join(b"\x00" + bytes(code) * size for _ in range(size))
    return (b"\x89PNG\r\n\x1a\n" +
            png_chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)) +
            png_chunk(b"IDAT", zlib.compress(rows, 9)) + png_chunk(b"IEND", b""))


def pixels_per_metre():
    return (HEIGHT / 2.0) / (CAMERA[2] * math.tan(math.radians(FOV_DEGREES / 2.0)))


def unproject(px, py):
    scale = pixels_per_metre()
    return (sig(CAMERA[0] + (px - WIDTH / 2.0) / scale),
            sig(CAMERA[1] + (HEIGHT / 2.0 - py) / scale), 0.0)


def panel_rect(index):
    row, column = divmod(index, COLUMNS)
    x0 = MARGIN_PX[0] + column * (PANEL_PX[0] + MARGIN_PX[0])
    y0 = MARGIN_PX[1] + row * (PANEL_PX[1] + MARGIN_PX[1])
    return [x0, y0, x0 + PANEL_PX[0], y0 + PANEL_PX[1]]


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

    materials, primitives, primitive_keys = [], [], []
    for index, panel in enumerate(PANELS):
        x0, y0, x1, y1 = panel_rect(index)
        (left, top, _), (right, bottom, _) = unproject(x0, y0), unproject(x1, y1)
        positions = [(left, bottom, 0.0), (right, bottom, 0.0), (right, top, 0.0), (left, top, 0.0)]
        uvs = [(0.0, 1.0), (1.0, 1.0), (1.0, 0.0), (0.0, 0.0)]
        material = {"name": panel["name"],
                    "pbrMetallicRoughness": {"baseColorFactor": [0.0, 0.0, 0.0, 1.0],
                                             "metallicFactor": 0.0, "roughnessFactor": 1.0},
                    "emissiveFactor": panel["factor"]}
        if panel["strength"] != 1.0:
            material["extensions"] = {"KHR_materials_emissive_strength":
                                      {"emissiveStrength": panel["strength"]}}
        if "texture" in panel:
            material["emissiveTexture"] = {"index": panel["texture"]}
        materials.append(material)
        accessors.append({"bufferView": view(struct.pack("<6H", 0, 1, 2, 0, 2, 3), 34963),
                          "componentType": 5123, "count": 6, "type": "SCALAR"})
        indices = len(accessors) - 1
        primitives.append({
            "attributes": {"POSITION": floats(positions, "VEC3"),
                           "NORMAL": floats([(0.0, 0.0, 1.0)] * 4, "VEC3"),
                           "TEXCOORD_0": floats(uvs, "VEC2")},
            "indices": indices, "material": index})
        primitive_keys.append(f"nodes/0/meshes/0/primitives/{index}")

    gltf = {
        "asset": {"version": "2.0", "generator": GENERATOR},
        "extensionsUsed": ["KHR_materials_emissive_strength"],
        "scene": 0,
        "scenes": [{"name": "emission panels", "nodes": [0]}],
        "nodes": [{"name": "panels", "mesh": 0}],
        "meshes": [{"name": "panels", "primitives": primitives}],
        "materials": materials,
        "samplers": [{"magFilter": 9728, "minFilter": 9728, "wrapS": 33071, "wrapT": 33071}],
        "textures": [{"sampler": 0, "source": index} for index in range(len(TEXTURES))],
        "images": [{"name": f"mask_{index}", "mimeType": "image/png",
                    "uri": "data:image/png;base64," +
                           base64.b64encode(flat_png(code)).decode("ascii")}
                   for index, code in enumerate(TEXTURES)],
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(binary),
                     "uri": "data:application/octet-stream;base64," +
                            base64.b64encode(bytes(binary)).decode("ascii")}],
    }
    return (json.dumps(gltf, indent=1, ensure_ascii=True) + "\n").encode("ascii"), primitive_keys


def guid(sub_ordinal, source_key):
    """UUIDv7-shaped and deterministic, in a block of its own (0x01A1D0...02)."""
    tail = hashlib.sha256(f"{FILE}/{source_key}".encode("ascii")).hexdigest()[:12]
    timestamp = 0x01A1D0000000 + 2
    return (f"{timestamp >> 16:08x}-{timestamp & 0xFFFF:04x}-{0x7000 | (sub_ordinal & 0xFFF):04x}-"
            f"{0x8000 | ((sub_ordinal >> 12) & 0x3FFF):04x}-{tail}")


def build_sidecar(primitive_keys, with_edits):
    subassets, ordinal, material_guids = [], 1, []
    for index in range(len(PANELS)):
        key = f"materials/{index}"
        material_guids.append(guid(ordinal, key))
        subassets.append({"guid": material_guids[-1], "assetType": "iridium.material",
                          "sourceKey": key})
        ordinal += 1
    for key in primitive_keys:
        subassets.append({"guid": guid(ordinal, key), "assetType": "iridium.model-primitive",
                          "sourceKey": key})
        ordinal += 1
    for index in range(len(TEXTURES)):
        key = f"images/{index}"
        subassets.append({"guid": guid(ordinal, key), "assetType": "iridium.texture",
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
    if with_edits:
        edits = {}
        for index, panel in enumerate(PANELS):
            if panel["mode"] == 0:
                continue
            patch = {f"/extensions/{EXTENSION}/mode": panel["mode"],
                     f"/extensions/{EXTENSION}/temperature": panel["kelvin"]}
            if "emissivity" in panel:
                patch[f"/extensions/{EXTENSION}/emissivity"] = panel["emissivity"]
            edits[material_guids[index]] = {"schema_version": 1, "values": patch}
        values["material_overrides"] = edits
    sidecar = {
        "schemaVersion": 1,
        "assetGuid": guid(0, ""),
        "assetType": "iridium.model",
        # The current importer: material edits are not part of the legacy revision 7
        # the frozen fixtures pin.
        "importer": {"id": "iridium.gltf-model", "version": 8},
        "settings": {"schemaVersion": 2, "values": values},
        "subassets": subassets,
        "tags": ["m9d-d4-emission-fixture", "tracked"],
    }
    return (json.dumps(sidecar, indent=2, ensure_ascii=True) + "\n").encode("ascii")


def generate():
    gltf, primitive_keys = build_gltf()
    on = build_sidecar(primitive_keys, True)
    off = build_sidecar(primitive_keys, False)
    on_name, off_name = FILE + ".iridium.meta", "emission_panels.off.sidecar.json"
    panels = []
    for index, panel in enumerate(PANELS):
        record = {"name": panel["name"], "rect_px": panel_rect(index),
                  "authored_factor_linear_rec709": panel["factor"],
                  "authored_strength": panel["strength"], "mode": panel["mode"]}
        if panel["mode"] != 0:
            record["kelvin"] = panel["kelvin"]
            record["emissivity"] = panel.get("emissivity", 1.0)
        if "texture" in panel:
            record["texture_srgb"] = list(TEXTURES[panel["texture"]])
        panels.append(record)
    manifest = {
        "schema_version": 1,
        "generator": GENERATOR,
        "fixtures": [{
            "id": "m9d_emission_panels_v1",
            "revision": 1,
            "required": True,
            "source_asset": FILE,
            "environment": {"kind": "procedural_constant", "constant_linear_rgb": [0.0, 0.0, 0.0]},
            "camera": {"id": "m9d_emission_cam_v1", "position": list(CAMERA),
                       "target": [CAMERA[0], CAMERA[1], CAMERA[2] - 1.0], "up": [0.0, 1.0, 0.0],
                       "vertical_fov_degrees": FOV_DEGREES, "near": 0.05, "far": 100.0},
            "scene_factory": {"kind": "composition", "entities": [{"id": "panels", "node": 0}]},
            "lights": [],
            "output_label": "m9d_emission_panels_v1",
            "warmup_frames": 16,
            "measured_frames": 8,
            "content_files": [
                {"path": FILE, "sha256": hashlib.sha256(gltf).hexdigest()},
                {"path": on_name, "sha256": hashlib.sha256(on).hexdigest()},
                {"path": off_name, "sha256": hashlib.sha256(off).hexdigest()},
            ],
            "expected_behavior": [
                "Twelve emissive panels, four across and three down, front on at native 4K, "
                "with no lights: the scene-linear capture is each panel's emission.",
                "With the emission edits: rows 1 and 3 take a blackbody's hue at the authored "
                "brightness, row 2 the luminance of a body at that temperature; an emissive "
                "texture scales by its luminance; the last panel is as authored.",
                "Without the edits: every panel is its authored emission.",
            ],
            "unavailable_capabilities": [],
            "emission_evaluation": {
                "schema": "iridium.m9d.emission_fixture.v1",
                "resolution": [WIDTH, HEIGHT],
                "nits_to_scene": 1.0e-4,
                "convention": "Pixel rectangles are [x0, y0, x1, y1), origin top-left, in the "
                              "scene-linear capture. Mode 0 is as authored, 1 colour only, "
                              "2 physical.",
                "sidecars": {"on": on_name, "off": off_name},
                "panels": panels,
            },
        }],
    }
    manifest_bytes = (json.dumps(manifest, indent=1, ensure_ascii=True) + "\n").encode("ascii")
    return {FILE: gltf, on_name: on, off_name: off, "emission-manifest.v1.json": manifest_bytes}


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
        print("emission fixture is up to date")
    return status


if __name__ == "__main__":
    sys.exit(main())
