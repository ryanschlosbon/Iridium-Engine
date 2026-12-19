"""M9d D5: generates the thin-film fixture.

Twelve flat panels, front on at native 4K, each with a thin film (glTF
KHR_materials_iridescence) of a different thickness and index over a black base. One
directional light shines straight at them and the environment is black, so each
panel shows only the highlight of its specular lobe. Light, normal and (nearly) view
line up, so that highlight is proportional to the film's reflectance: a capture
divided, pixel by pixel, by the same capture with thin films turned off is the
film's reflectance over the base's.

    thin_film_panels.gltf                  the model (plain glTF)
    thin_film_panels.gltf.iridium.meta     its sidecar
    thin-film-manifest.v1.json             the fixture and each panel's film

Rows 1 and 2: films of index 1.33 (a soap film) on a dielectric, 100 to 1,200 nm.
Row 3: films of index 1.8 (an oxide) on grey metal, and two other indices.

tools/m9d/Run-ThinFilmEvaluation.ps1 captures it and tools/m9d/Evaluate-ThinFilm.py
scores it against its own spectral integration of the Airy formula.

    python tools/m9d/Generate-ThinFilmAssets.py [--check]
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
GENERATOR = "Iridium M9d thin-film fixture generator (tools/m9d/Generate-ThinFilmAssets.py)"
FILE = "thin_film_panels.gltf"

WIDTH, HEIGHT, FOV_DEGREES = 3840, 2160, 40.0
CAMERA = (0.0, 0.0, 5.0)
COLUMNS, ROWS = 4, 3
PANEL_PX = (760, 520)
MARGIN_PX = ((WIDTH - COLUMNS * PANEL_PX[0]) // (COLUMNS + 1),
             (HEIGHT - ROWS * PANEL_PX[1]) // (ROWS + 1))
ROUGHNESS = 0.5
ILLUMINANCE_LUX = 20000.0

# base_f0: the base's normal-incidence reflectance. A dielectric of index 1.5 is 0.04;
# a metal's is its base colour.
PANELS = [
    {"name": "soap_100nm", "ior": 1.33, "thickness": 100.0, "base_f0": 0.04},
    {"name": "soap_200nm", "ior": 1.33, "thickness": 200.0, "base_f0": 0.04},
    {"name": "soap_300nm", "ior": 1.33, "thickness": 300.0, "base_f0": 0.04},
    {"name": "soap_400nm", "ior": 1.33, "thickness": 400.0, "base_f0": 0.04},
    {"name": "soap_500nm", "ior": 1.33, "thickness": 500.0, "base_f0": 0.04},
    {"name": "soap_650nm", "ior": 1.33, "thickness": 650.0, "base_f0": 0.04},
    {"name": "soap_850nm", "ior": 1.33, "thickness": 850.0, "base_f0": 0.04},
    {"name": "soap_1200nm", "ior": 1.33, "thickness": 1200.0, "base_f0": 0.04},
    {"name": "oxide_150nm_metal", "ior": 1.8, "thickness": 150.0, "base_f0": 0.8},
    {"name": "oxide_350nm_metal", "ior": 1.8, "thickness": 350.0, "base_f0": 0.8},
    {"name": "dense_400nm", "ior": 2.2, "thickness": 400.0, "base_f0": 0.04},
    {"name": "light_250nm", "ior": 1.2, "thickness": 250.0, "base_f0": 0.04},
]


def sig(value, digits=7):
    return float(f"{value:.{digits}g}")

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
        metal = panel["base_f0"] != 0.04
        # Black diffuse either way: a dielectric with a black base colour, or a metal
        # whose base colour is its reflectance.
        base = [panel["base_f0"]] * 3 + [1.0] if metal else [0.0, 0.0, 0.0, 1.0]
        materials.append({
            "name": panel["name"],
            "pbrMetallicRoughness": {"baseColorFactor": base,
                                     "metallicFactor": 1.0 if metal else 0.0,
                                     "roughnessFactor": ROUGHNESS},
            "extensions": {"KHR_materials_iridescence": {
                "iridescenceFactor": 1.0, "iridescenceIor": panel["ior"],
                "iridescenceThicknessMinimum": 0.0,
                "iridescenceThicknessMaximum": panel["thickness"]}}})
        accessors.append({"bufferView": view(struct.pack("<6H", 0, 1, 2, 0, 2, 3), 34963),
                          "componentType": 5123, "count": 6, "type": "SCALAR"})
        indices = len(accessors) - 1
        primitives.append({
            "attributes": {"POSITION": floats(positions, "VEC3"),
                           "NORMAL": floats([(0.0, 0.0, 1.0)] * 4, "VEC3")},
            "indices": indices, "material": index})
        primitive_keys.append(f"nodes/0/meshes/0/primitives/{index}")

    gltf = {
        "asset": {"version": "2.0", "generator": GENERATOR},
        "extensionsUsed": ["KHR_materials_iridescence"],
        "scene": 0,
        "scenes": [{"name": "thin film panels", "nodes": [0]}],
        "nodes": [{"name": "panels", "mesh": 0}],
        "meshes": [{"name": "panels", "primitives": primitives}],
        "materials": materials,
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(binary),
                     "uri": "data:application/octet-stream;base64," +
                            base64.b64encode(bytes(binary)).decode("ascii")}],
    }
    return (json.dumps(gltf, indent=1, ensure_ascii=True) + "\n").encode("ascii"), primitive_keys


def guid(sub_ordinal, source_key):
    """UUIDv7-shaped and deterministic, in a block of its own (0x01A1D0...03)."""
    tail = hashlib.sha256(f"{FILE}/{source_key}".encode("ascii")).hexdigest()[:12]
    timestamp = 0x01A1D0000000 + 3
    return (f"{timestamp >> 16:08x}-{timestamp & 0xFFFF:04x}-{0x7000 | (sub_ordinal & 0xFFF):04x}-"
            f"{0x8000 | ((sub_ordinal >> 12) & 0x3FFF):04x}-{tail}")


def build_sidecar(primitive_keys):
    subassets, ordinal = [], 1
    for index in range(len(PANELS)):
        key = f"materials/{index}"
        subassets.append({"guid": guid(ordinal, key), "assetType": "iridium.material",
                          "sourceKey": key})
        ordinal += 1
    for key in primitive_keys:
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
        "tags": ["m9d-d5-thin-film-fixture", "tracked"],
    }
    return (json.dumps(sidecar, indent=2, ensure_ascii=True) + "\n").encode("ascii")


def generate():
    gltf, primitive_keys = build_gltf()
    sidecar = build_sidecar(primitive_keys)
    sidecar_name = FILE + ".iridium.meta"
    panels = [{"name": panel["name"], "rect_px": panel_rect(index), "film_ior": panel["ior"],
               "thickness_nm": panel["thickness"], "base_f0": panel["base_f0"]}
              for index, panel in enumerate(PANELS)]
    manifest = {
        "schema_version": 1,
        "generator": GENERATOR,
        "fixtures": [{
            "id": "m9d_thin_film_panels_v1",
            "revision": 1,
            "required": True,
            "source_asset": FILE,
            "environment": {"kind": "procedural_constant", "constant_linear_rgb": [0.0, 0.0, 0.0]},
            "camera": {"id": "m9d_thin_film_cam_v1", "position": list(CAMERA),
                       "target": [CAMERA[0], CAMERA[1], CAMERA[2] - 1.0], "up": [0.0, 1.0, 0.0],
                       "vertical_fov_degrees": FOV_DEGREES, "near": 0.05, "far": 100.0},
            "scene_factory": {"kind": "composition", "entities": [{"id": "panels", "node": 0}]},
            # A light's emission axis is +Z; the panels face +Z, so it turns round.
            "lights": [{"type": "directional", "position": [0.0, 0.0, 0.0],
                        "rotation_degrees": [0.0, 180.0, 0.0],
                        "color_linear_rec709": [1.0, 1.0, 1.0],
                        "illuminance_lux": ILLUMINANCE_LUX, "range_meters": 1.0,
                        "casts_shadows": False, "priority": 0}],
            "output_label": "m9d_thin_film_panels_v1",
            "warmup_frames": 16,
            "measured_frames": 8,
            "content_files": [
                {"path": FILE, "sha256": hashlib.sha256(gltf).hexdigest()},
                {"path": sidecar_name, "sha256": hashlib.sha256(sidecar).hexdigest()},
            ],
            "expected_behavior": [
                "Twelve film-coated panels, four across and three down, front on at native 4K, "
                "lit head-on by one white directional light with a black environment.",
                "Each panel's highlight, divided by the same capture with thin films off, is "
                "the film's reflectance over the base's reflectance.",
            ],
            "unavailable_capabilities": [],
            "thin_film_evaluation": {
                "schema": "iridium.m9d.thin_film_fixture.v1",
                "resolution": [WIDTH, HEIGHT],
                "camera_position": list(CAMERA),
                "vertical_fov_degrees": FOV_DEGREES,
                "convention": "Pixel rectangles are [x0, y0, x1, y1), origin top-left, in the "
                              "scene-linear capture. The panels lie in the plane z = 0.",
                "sidecar": sidecar_name,
                "panels": panels,
            },
        }],
    }
    manifest_bytes = (json.dumps(manifest, indent=1, ensure_ascii=True) + "\n").encode("ascii")
    return {FILE: gltf, sidecar_name: sidecar, "thin-film-manifest.v1.json": manifest_bytes}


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
        print("thin-film fixture is up to date")
    return status


if __name__ == "__main__":
    sys.exit(main())
