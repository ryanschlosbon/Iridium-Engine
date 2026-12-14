"""Generates assets/m7c-gate-manifest.v1.json, the M7 acceptance-gate scene
(docs/milestones/M7-completion.md, M7.12; ROADMAP M7 acceptance gate): three
high-fidelity assets (the 1975 911 930 Turbo, the Alfa Romeo and the 911 Carrera 4S)
side by side on a ground plane under a shadowed sun, in five cases: static, moving,
off-screen, occluded and LOD. Prints how many asset bounds intersect each camera
frustum at 16:9. Content hashes come from the local asset library
(IRIDIUM_LOCAL_ASSET_ROOT, else iridium.local.json); only hashes enter the manifest.

    python tools/m7r/Generate-GateManifest.py
"""
import hashlib
import json
import math
import os
import re
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
OUT = REPO / 'assets' / 'm7c-gate-manifest.v1.json'
ASPECT = 3840 / 2160


def local_asset_root():
    configured = os.environ.get('IRIDIUM_LOCAL_ASSET_ROOT', '').strip()
    if not configured:
        config = REPO / 'iridium.local.json'
        if config.is_file():
            configured = json.loads(config.read_text(encoding='utf-8')).get('localAssetRoot', '').strip()
    if not configured:
        raise SystemExit('No local asset root (IRIDIUM_LOCAL_ASSET_ROOT or iridium.local.json).')
    return Path(configured)


LOCAL = local_asset_root()

P911 = 'models/porsche_911_carrera4s/porsche_911_carrera4s.gltf'
P930 = 'porsche911930t/porsche911930t.gltf'
ALFA = 'models/alfa_romeo/alfa_romeo.gltf'
CONTACT = 'benchmarks/m5/directional-shadow-contact.gltf'
# Cooked-model bounds (IridiumInspectCookedModel), as in Generate-OwnerCaseManifest.py.
BOUNDS = {
    P911: ((-1.390, -0.633, -2.476), (1.360, 0.626, 2.602)),
    P930: ((-1.558, 0.095, -2.892), (1.558, 1.966, 3.341)),
    ALFA: ((-0.840, -0.020, -2.281), (0.840, 1.291, 1.853)),
}


def sha(path):
    # Project-owned fixture content (assets/benchmarks) first, else the local library.
    h = hashlib.sha256()
    resolved = REPO / 'assets' / path
    if not resolved.is_file():
        resolved = LOCAL / path
    with open(resolved, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def content(*sources):
    files = []
    for source in sources:
        files.append({'path': source, 'sha256': sha(source)})
        try:
            files.append({'path': source + '.iridium.meta', 'sha256': sha(source + '.iridium.meta')})
        except FileNotFoundError:
            pass
    return files


def look_at(eye, target, up=(0, 1, 0)):
    eye, target, up = map(np.array, (eye, target, up))
    f = target - eye
    f = f / np.linalg.norm(f)
    s = np.cross(f, up)
    s = s / np.linalg.norm(s)
    u = np.cross(s, f)
    m = np.identity(4)
    m[0, :3], m[1, :3], m[2, :3] = s, u, -f
    m[0, 3], m[1, 3], m[2, 3] = -s @ eye, -u @ eye, f @ eye
    return m


def perspective(fov, aspect, near, far):
    t = math.tan(math.radians(fov) / 2)
    m = np.zeros((4, 4))
    m[0, 0] = 1 / (aspect * t)
    m[1, 1] = 1 / t
    m[2, 2] = far / (near - far)
    m[2, 3] = -(far * near) / (far - near)
    m[3, 2] = -1
    return m


def visible(cam, boxes):
    vp = perspective(cam['vertical_fov_degrees'], ASPECT, cam['near'], cam['far']) @ \
        look_at(cam['position'], cam['target'])
    count = 0
    for lo, hi in boxes:
        corners = np.array([[x, y, z, 1] for x in (lo[0], hi[0]) for y in (lo[1], hi[1]) for z in (lo[2], hi[2])])
        clip = corners @ vp.T
        w = clip[:, 3]
        outside = (np.all(clip[:, 0] < -w) or np.all(clip[:, 0] > w) or np.all(clip[:, 1] < -w) or
                   np.all(clip[:, 1] > w) or np.all(clip[:, 2] < 0) or np.all(clip[:, 2] > w))
        count += 0 if outside else 1
    return count


def camera(cid, position, target, fov=45.0, near=0.05, far=250.0):
    return {'id': cid, 'position': [float(v) for v in position], 'target': [float(v) for v in target],
            'up': [0.0, 1.0, 0.0], 'vertical_fov_degrees': float(fov), 'near': near, 'far': far}


ENV = {'kind': 'procedural_constant', 'constant_linear_rgb': [0.18, 0.21, 0.24]}
# A shadowed sun, so missing casters (culling, LOD, occlusion) show as missing shadows.
SUN = {
    'type': 'directional', 'position': [0.0, 0.0, 0.0],
    'rotation_degrees': [50.0, 210.0, 0.0],
    'color_linear_rec709': [1.0, 0.96, 0.9], 'illuminance_lux': 10000.0,
    'range_meters': 1.0, 'casts_shadows': True, 'shadow_quality': 'high', 'priority': 1,
}

# 930 left, Alfa centre, Carrera right, each sitting on y = 0 with a ~1.5 m gap.
PLACEMENT = {
    P930: [-4.0, -0.095, 0.0],
    ALFA: [0.0, 0.02, 0.0],
    P911: [3.6, 0.633, 0.0],
}
BOXES = [tuple(np.array(b) + np.array(PLACEMENT[s]) for b in BOUNDS[s]) for s in (P930, ALFA, P911)]
CARS = ['the 1975 911 930 Turbo (-x)', 'the Alfa Romeo (centre)', 'the 911 Carrera 4S (+x)']


def cars(alfa_motion=None):
    entities = [
        {'id': 'alfa_romeo', 'transform': {'translation': PLACEMENT[ALFA]}},
        {'id': 'porsche_930', 'source_asset': P930, 'transform': {'translation': PLACEMENT[P930]}},
        {'id': 'porsche_911', 'source_asset': P911, 'transform': {'translation': PLACEMENT[P911]}},
    ]
    if alfa_motion:
        entities[0]['motion'] = alfa_motion
    return entities


# The contact fixture's receiver (node 0, an 8 x 6 m quad in z = -1 with a small blocker
# 1 m in front): flattened in z and laid flat as a 32 x 24 m ground, or upright as a wall.
GROUND = {'id': 'ground', 'source_asset': CONTACT, 'node': 0,
          'transform': {'translation': [0.0, 0.0, 0.0], 'rotation_degrees': [-90.0, 0.0, 0.0],
                        'scale': [4.0, 4.0, 0.01]}}

fixtures = []
report = []

STATIC_EYE = (1.5, 2.6, 13.5)
STATIC_TARGET = (-0.2, 0.6, 0.0)


def add(case, cam, entities, expected, extra=None, unavailable=None):
    fid = f'm7c_gate_{case}_v1'
    fixture = {
        'id': fid, 'revision': 1, 'required': False, 'source_asset': ALFA,
        'environment': ENV, 'camera': cam,
        'scene_factory': {'kind': 'composition', 'entities': entities, **(extra or {})},
        'lights': [SUN],
        'output_label': fid[:-3],
        'warmup_frames': 500, 'measured_frames': 2000,
        'content_files': content(ALFA, P930, P911, CONTACT),
        'expected_behavior': [
            'M7 acceptance gate: ' + ', '.join(CARS) + ' side by side on a 32 x 24 m ground plane, '
            'one shadowed (High) directional light and a constant environment.'] + expected,
    }
    if unavailable:
        fixture['unavailable_capabilities'] = unavailable
    fixtures.append(fixture)
    report.append((fid, visible(cam, BOXES), len(BOXES)))


add('static', camera('m7c_gate_static_camera_v1', STATIC_EYE, STATIC_TARGET),
    cars() + [GROUND],
    ['Static: the camera in front of the three cars, every car inside the main-camera frustum.'])

add('moving', camera('m7c_gate_moving_camera_v1', STATIC_EYE, STATIC_TARGET),
    cars({'kind': 'rotation', 'axis': [0.0, 1.0, 0.0], 'degrees_per_frame': 0.75}) + [GROUND],
    ['Moving: the static view with the camera oscillating sideways and vertically (4 m, 0.6 m, '
     '240-frame period) and the Alfa turning on the spot (0.75 degrees a frame).'],
    {'camera_motion': {'oscillation': {'amplitude': [4.0, 0.6, 0.0], 'period_frames': 240}}})

add('offscreen', camera('m7c_gate_offscreen_camera_v1', STATIC_EYE, (13.0, 0.6, 3.0)),
    cars() + [GROUND],
    ['Off-screen: the camera at the static position turned right; the 911 Carrera 4S stays in view, '
     'the Alfa and the 930 are outside the main-camera frustum (they still enter the sun shadow map).'])

WALL = {'id': 'wall', 'source_asset': CONTACT, 'node': 0,
        'transform': {'translation': [0.0, 3.0, 7.0], 'scale': [1.4, 1.0, 0.01]}}
add('occluded', camera('m7c_gate_occluded_camera_v1', (0.0, 1.7, 14.0), (0.0, 1.2, 0.0)),
    cars() + [GROUND, WALL],
    ['Occluded: an 11.2 x 6 m wall between the camera and the cars hides all three; the cars are inside '
     'the main-camera frustum, so only occlusion can remove them; they still enter the sun shadow map.'])

add('lod', camera('m7c_gate_lod_camera_v1', (0.0, 9.0, 75.0), (-0.2, 0.6, 0.0), fov=30.0),
    cars() + [GROUND],
    ['LOD: the static scene seen from 75 m (30-degree field of view), so the cars cover a few hundred '
     'pixels each; run with LOD-cooked models and --experimental-gpu-lod-error-pixels.'])

manifest = {
    'schema_version': 1,
    'generator': 'Iridium Engine M7.12 gate fixture generator v1',
    'fixtures': fixtures,
}
text = json.dumps(manifest, indent=2)
# Number arrays on one line.
text = re.sub(r'\[\s*(-?[\d.e+-]+(?:,\s*-?[\d.e+-]+)*)\s*\]',
              lambda match: '[' + ', '.join(v.strip() for v in match.group(1).split(',')) + ']', text)
with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
    f.write(text + '\n')
for fid, count, total in report:
    print(f'{fid:32s} cars in frustum {count}/{total}')
