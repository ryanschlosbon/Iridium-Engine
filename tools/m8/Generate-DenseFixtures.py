"""Generates the M8 procedural dense-geometry fixtures as glTF (one binary buffer each).

Engine-owned, licence-free test content for virtualized geometry: the generator is
committed, the output is not (it is hundreds of megabytes and fully reproducible).

    python tools/m8/Generate-DenseFixtures.py                 # full size, out/m8/fixtures
    python tools/m8/Generate-DenseFixtures.py --preset small  # a few thousand triangles
    python tools/m8/Generate-DenseFixtures.py --out <dir> --only terrain,sphere

Fixtures (full preset):
  dense_terrain   4.19M triangles: a 40 m displaced, subdivided height field with
                  eight octaves of detail; an open surface with a border.
  dense_sphere    2.10M triangles: a closed, welded cube-sphere of radius 1 m displaced
                  along its normal; curved silhouettes everywhere.
  thin_detail     1.3M triangles: 150,000 bent blades 4 mm wide and a lattice of 6 mm
                  rods; thin, high-frequency, sub-pixel geometry (double-sided).
  dense_wall      379K triangles: a closed, welded 4 m x 3 m x 0.4 m slab with coursed,
                  displaced faces; the wall and floor piece of the generated scenes
                  (tools/m8/Generate-SceneManifest.py).
  plant           17K triangles: a 1 m shrub of 36 thin stems and 8,000 leaves as real
                  geometry (double-sided); the unit of the M8b.7 foliage prototype.
  plant_patch     3.9M triangles: 225 of those shrubs merged into one 10 m mesh, the
                  same layout the meadow scene instances one by one.

Everything derives from integer hashing and IEEE add, multiply, divide and square
root (no trigonometry or library noise), so the bytes do not depend on a maths
library. The script prints each file's SHA-256.
"""
import argparse
import hashlib
import json
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
F32 = np.float32


def hash_u32(*coords, seed=0):
    """Integer lattice hash to uint32 (wrapping arithmetic)."""
    h = np.full(np.broadcast(*coords).shape, (0x9E3779B9 + seed * 0x85EBCA6B) & 0xFFFFFFFF, dtype=np.uint32)
    with np.errstate(over='ignore'):
        for i, c in enumerate(coords):
            h ^= np.asarray(c).astype(np.int64).astype(np.uint32) * np.uint32((0x27D4EB2F, 0x165667B1, 0xC2B2AE35)[i % 3])
            h = (h ^ (h >> np.uint32(15))) * np.uint32(0x2C1B3C6D)
            h = (h ^ (h >> np.uint32(12))) * np.uint32(0x297A2D39)
            h ^= h >> np.uint32(15)
    return h


def hash_unit(*coords, seed=0):
    """Hash to float64 in [0, 1)."""
    return hash_u32(*coords, seed=seed).astype(np.float64) / 4294967296.0


def value_noise(points, seed):
    """Smooth value noise in [-1, 1] at float64 points of shape (..., D), D = 2 or 3."""
    cell = np.floor(points)
    t = points - cell
    t = t * t * (3.0 - 2.0 * t)
    cell = cell.astype(np.int64)
    dims = points.shape[-1]
    total = np.zeros(points.shape[:-1])
    for corner in range(1 << dims):
        weight = np.ones(points.shape[:-1])
        coords = []
        for d in range(dims):
            bit = (corner >> d) & 1
            weight = weight * (t[..., d] if bit else 1.0 - t[..., d])
            coords.append(cell[..., d] + bit)
        total += weight * (hash_unit(*coords, seed=seed) * 2.0 - 1.0)
    return total


def fractal(points, octaves, seed):
    total = np.zeros(points.shape[:-1])
    amplitude, frequency = 1.0, 1.0
    for octave in range(octaves):
        total += amplitude * value_noise(points * frequency, seed + octave)
        amplitude *= 0.5
        frequency *= 2.03
    return total


def area_normals(positions, indices):
    p = positions.astype(np.float64)
    tri = indices.reshape(-1, 3)
    face = np.cross(p[tri[:, 1]] - p[tri[:, 0]], p[tri[:, 2]] - p[tri[:, 0]])
    normals = np.zeros_like(p)
    for k in range(3):
        np.add.at(normals, tri[:, k], face)
    length = np.sqrt((normals * normals).sum(axis=1, keepdims=True))
    normals = np.where(length > 0.0, normals / np.where(length > 0.0, length, 1.0), np.array([0.0, 1.0, 0.0]))
    return normals.astype(F32)


def grid_indices(rows, columns):
    """Two triangles per cell of a (rows + 1) x (columns + 1) vertex grid."""
    r, c = np.meshgrid(np.arange(rows, dtype=np.uint32), np.arange(columns, dtype=np.uint32), indexing='ij')
    a = r * np.uint32(columns + 1) + c
    b = a + np.uint32(1)
    d = a + np.uint32(columns + 1)
    e = d + np.uint32(1)
    return np.stack([a, d, b, b, d, e], axis=-1).reshape(-1)


def write_gltf(out, name, positions, normals, uvs, indices, base_color, double_sided=False):
    positions = np.ascontiguousarray(positions, dtype='<f4')
    normals = np.ascontiguousarray(normals, dtype='<f4')
    uvs = np.ascontiguousarray(uvs, dtype='<f4')
    indices = np.ascontiguousarray(indices, dtype='<u4')
    parts = [indices.tobytes(), positions.tobytes(), normals.tobytes(), uvs.tobytes()]
    views, offset = [], 0
    for part, target in zip(parts, (34963, 34962, 34962, 34962)):
        views.append({'buffer': 0, 'byteOffset': offset, 'byteLength': len(part), 'target': target})
        offset += len(part)
    document = {
        'asset': {'version': '2.0', 'generator': 'Iridium M8 Generate-DenseFixtures'},
        'scene': 0,
        'scenes': [{'nodes': [0]}],
        'nodes': [{'name': name, 'mesh': 0}],
        'meshes': [{'name': name, 'primitives': [{
            'attributes': {'POSITION': 1, 'NORMAL': 2, 'TEXCOORD_0': 3},
            'indices': 0, 'material': 0, 'mode': 4}]}],
        'materials': [{
            'name': name,
            'doubleSided': double_sided,
            'pbrMetallicRoughness': {'baseColorFactor': base_color, 'metallicFactor': 0.0, 'roughnessFactor': 0.6}}],
        'accessors': [
            {'bufferView': 0, 'componentType': 5125, 'count': int(indices.size), 'type': 'SCALAR'},
            {'bufferView': 1, 'componentType': 5126, 'count': int(len(positions)), 'type': 'VEC3',
             'min': [float(v) for v in positions.min(axis=0)], 'max': [float(v) for v in positions.max(axis=0)]},
            {'bufferView': 2, 'componentType': 5126, 'count': int(len(normals)), 'type': 'VEC3'},
            {'bufferView': 3, 'componentType': 5126, 'count': int(len(uvs)), 'type': 'VEC2'},
        ],
        'bufferViews': views,
        'buffers': [{'uri': f'{name}.bin', 'byteLength': offset}],
    }
    out.mkdir(parents=True, exist_ok=True)
    digest = hashlib.sha256()
    with open(out / f'{name}.bin', 'wb') as stream:
        for part in parts:
            stream.write(part)
            digest.update(part)
    text = (json.dumps(document, indent=2) + '\n').encode('utf-8')
    (out / f'{name}.gltf').write_bytes(text)
    print(f'{name}: {indices.size // 3:,} triangles, {len(positions):,} vertices, '
          f'{offset / 1048576:.0f} MiB\n  bin  sha256 {digest.hexdigest()}\n  gltf sha256 {hashlib.sha256(text).hexdigest()}')


TERRAIN_SIZE = 40.0


def terrain_height(x, z):
    """Height of the terrain at normalised coordinates in [0, 1] (float64 arrays).

    The scene generator places objects on the terrain with it.
    """
    points = np.stack([x, z], axis=-1) * 6.0
    broad = fractal(points, 8, seed=11)
    ridged = 1.0 - np.abs(fractal(points * 1.7 + 31.5, 6, seed=47))
    fine = fractal(points * 96.0, 3, seed=83)
    return 2.2 * broad + 1.4 * ridged * ridged + 0.03 * fine


def terrain(out, small):
    cells = 64 if small else 1448
    size = TERRAIN_SIZE
    axis = np.arange(cells + 1, dtype=np.float64) / cells
    z, x = np.meshgrid(axis, axis, indexing='ij')
    height = terrain_height(x, z)
    positions = np.stack([(x - 0.5) * size, height, (z - 0.5) * size], axis=-1).reshape(-1, 3).astype(F32)
    uvs = np.stack([x, z], axis=-1).reshape(-1, 2).astype(F32)
    indices = grid_indices(cells, cells)
    write_gltf(out, 'dense_terrain', positions, area_normals(positions, indices), uvs, indices,
               [0.55, 0.5, 0.42, 1.0])


def sphere(out, small):
    m = 16 if small else 418
    # Integer lattice points on the cube surface [0, m]^3, welded across faces.
    a, b = np.meshgrid(np.arange(m + 1, dtype=np.int64), np.arange(m + 1, dtype=np.int64), indexing='ij')
    zero, full = np.zeros_like(a), np.full_like(a, m)
    # (lattice coordinates, flip winding) per face, chosen so triangles face outward.
    faces = [
        (np.stack([full, a, b], axis=-1), False), (np.stack([zero, a, b], axis=-1), True),
        (np.stack([a, full, b], axis=-1), True), (np.stack([a, zero, b], axis=-1), False),
        (np.stack([a, b, full], axis=-1), False), (np.stack([a, b, zero], axis=-1), True),
    ]
    lattice = np.concatenate([f.reshape(-1, 3) for f, _ in faces])
    key = (lattice[:, 0] * (m + 1) + lattice[:, 1]) * (m + 1) + lattice[:, 2]
    unique, inverse = np.unique(key, return_inverse=True)
    welded = np.stack([unique // ((m + 1) * (m + 1)), (unique // (m + 1)) % (m + 1), unique % (m + 1)], axis=-1)
    local = grid_indices(m, m).astype(np.int64)
    per_face = (m + 1) * (m + 1)
    indices = []
    for face, (_, flip) in enumerate(faces):
        tri = inverse[local + face * per_face].reshape(-1, 3)
        if flip:
            tri = tri[:, ::-1]
        indices.append(tri)
    indices = np.concatenate(indices).astype(np.uint32).reshape(-1)

    cube = welded.astype(np.float64) / m * 2.0 - 1.0
    unit = cube / np.sqrt((cube * cube).sum(axis=1, keepdims=True))
    broad = fractal(unit * 2.5 + 7.0, 7, seed=131)
    pits = np.abs(fractal(unit * 9.0 + 3.0, 5, seed=173))
    fine = fractal(unit * 140.0, 3, seed=197)
    radius = 1.0 + 0.16 * broad - 0.07 * pits + 0.004 * fine
    positions = (unit * radius[:, None]).astype(F32)
    # Fix the winding against the outward direction once, from the first triangle.
    tri = indices.reshape(-1, 3)
    p = positions.astype(np.float64)
    outward = (np.cross(p[tri[:, 1]] - p[tri[:, 0]], p[tri[:, 2]] - p[tri[:, 0]]) * p[tri[:, 0]]).sum(axis=1)
    tri = np.where(outward[:, None] < 0.0, tri[:, ::-1], tri)
    indices = np.ascontiguousarray(tri).reshape(-1)
    uvs = (cube[:, :2] * 0.5 + 0.5).astype(F32)
    write_gltf(out, 'dense_sphere', positions, area_normals(positions, indices), uvs, indices,
               [0.7, 0.68, 0.66, 1.0])


def thin_detail(out, small):
    blades = 400 if small else 150_000
    segments = 4
    extent = 12.0
    index = np.arange(blades, dtype=np.int64)
    base = np.stack([(hash_unit(index, seed=301) - 0.5) * extent, np.zeros(blades),
                     (hash_unit(index, seed=302) - 0.5) * extent], axis=-1)
    # A random horizontal unit direction from a hashed vector (no trigonometry).
    side = np.stack([hash_unit(index, seed=303) - 0.5, np.zeros(blades), hash_unit(index, seed=304) - 0.5], axis=-1)
    side /= np.sqrt((side * side).sum(axis=1, keepdims=True)) + 1e-12
    lean = np.stack([-side[:, 2], np.zeros(blades), side[:, 0]], axis=-1)
    height = 0.25 + 0.4 * hash_unit(index, seed=305)
    bend = 0.05 + 0.25 * hash_unit(index, seed=306)
    half_width = 0.002
    rows = np.arange(segments + 1, dtype=np.float64) / segments            # (S + 1,)
    centre = (base[:, None, :] + np.array([0.0, 1.0, 0.0]) * (height[:, None] * rows)[..., None]
              + lean[:, None, :] * (bend[:, None] * rows * rows)[..., None])
    taper = (1.0 - 0.85 * rows)[None, :, None] * half_width
    left = centre - side[:, None, :] * taper
    right = centre + side[:, None, :] * taper
    blade_positions = np.stack([left, right], axis=2).reshape(-1, 3)        # blade, row, side
    blade_uvs = np.stack([np.broadcast_to(np.array([0.0, 1.0]), (blades, segments + 1, 2)),
                          np.broadcast_to(rows[None, :, None], (blades, segments + 1, 2))], axis=-1).reshape(-1, 2)
    quad = np.arange(segments, dtype=np.int64)[None, :] * 2 + index[:, None] * (segments + 1) * 2
    blade_indices = np.stack([quad, quad + 1, quad + 2, quad + 1, quad + 3, quad + 2], axis=-1).reshape(-1)

    # A lattice of thin square rods (6 mm) above the blades.
    rods = 12 if small else 200
    rod_segments = 8 if small else 64
    half = 0.003
    rod_index = np.arange(rods, dtype=np.int64)
    along = np.arange(rod_segments + 1, dtype=np.float64) / rod_segments
    offset = (hash_unit(rod_index, seed=401) - 0.5) * extent
    level = 0.8 + 0.6 * hash_unit(rod_index, seed=402)
    sag = 0.15 * hash_unit(rod_index, seed=403)
    along_x = (rod_index % 2 == 0)
    span = (along - 0.5) * extent
    y = level[:, None] - sag[:, None] * (1.0 - (2.0 * along[None, :] - 1.0) ** 2)
    cx = np.where(along_x[:, None], span[None, :], offset[:, None])
    cz = np.where(along_x[:, None], offset[:, None], span[None, :])
    centre = np.stack([cx, y, cz], axis=-1)                                 # rod, ring, 3
    across = np.where(along_x[:, None], np.array([0.0, 0.0, 1.0]), np.array([1.0, 0.0, 0.0]))
    up = np.array([0.0, 1.0, 0.0])
    corners = np.stack([-across - up, across - up, across + up, -across + up], axis=1) * half   # rod, 4, 3
    rod_positions = (centre[:, :, None, :] + corners[:, None, :, :]).reshape(-1, 3)
    ring = np.arange(rod_segments, dtype=np.int64)[None, :, None] * 4
    corner = np.arange(4, dtype=np.int64)[None, None, :]
    start = rod_index[:, None, None] * (rod_segments + 1) * 4 + ring
    a0 = start + corner
    a1 = start + (corner + 1) % 4
    rod_tris = np.stack([a0, a1, a0 + 4, a1, a1 + 4, a0 + 4], axis=-1).reshape(-1) + len(blade_positions)
    rod_uvs = np.zeros((len(rod_positions), 2))

    positions = np.concatenate([blade_positions, rod_positions]).astype(F32)
    uvs = np.concatenate([blade_uvs, rod_uvs]).astype(F32)
    indices = np.concatenate([blade_indices, rod_tris]).astype(np.uint32)
    write_gltf(out, 'thin_detail', positions, area_normals(positions, indices), uvs, indices,
               [0.35, 0.5, 0.25, 1.0], double_sided=True)


WALL_SIZE = (4.0, 3.0, 0.4)   # x in [-2, 2], y in [0, 3], z in [-0.2, 0.2]


def wall(out, small):
    cells = (16, 12, 2) if small else (320, 240, 32)
    mx, my, mz = cells

    def face(fixed_axis, fixed_value, rows, columns):
        a, b = np.meshgrid(np.arange(rows + 1, dtype=np.int64), np.arange(columns + 1, dtype=np.int64),
                           indexing='ij')
        coords = [None, None, None]
        coords[fixed_axis] = np.full_like(a, fixed_value)
        free = [axis for axis in range(3) if axis != fixed_axis]
        coords[free[0]], coords[free[1]] = a, b
        return np.stack(coords, axis=-1).reshape(-1, 3), grid_indices(rows, columns).astype(np.int64)

    faces = [face(0, 0, my, mz), face(0, mx, my, mz), face(1, 0, mx, mz), face(1, my, mx, mz),
             face(2, 0, mx, my), face(2, mz, mx, my)]
    lattice = np.concatenate([points for points, _ in faces])
    key = (lattice[:, 0] * (my + 1) + lattice[:, 1]) * (mz + 1) + lattice[:, 2]
    unique, inverse = np.unique(key, return_inverse=True)
    welded = np.stack([unique // ((my + 1) * (mz + 1)), (unique // (mz + 1)) % (my + 1), unique % (mz + 1)],
                      axis=-1)
    indices, offset = [], 0
    for points, local in faces:
        indices.append(inverse[local + offset].reshape(-1, 3))
        offset += len(points)
    tri = np.concatenate(indices)

    unit = welded.astype(np.float64) / np.array(cells, dtype=np.float64)
    flat = (unit - np.array([0.5, 0.0, 0.5])) * np.array(WALL_SIZE)
    # The slab is convex: a triangle faces outward when its normal points away from the centre.
    centre = np.array([0.0, WALL_SIZE[1] * 0.5, 0.0])
    outward = (np.cross(flat[tri[:, 1]] - flat[tri[:, 0]], flat[tri[:, 2]] - flat[tri[:, 0]])
               * (flat[tri[:, 0]] + flat[tri[:, 1]] + flat[tri[:, 2]] - 3.0 * centre)).sum(axis=1)
    tri = np.where(outward[:, None] < 0.0, tri[:, ::-1], tri)

    # Each vertex moves along the sum of the normals of the faces it lies on, so the
    # welded edges and corners stay closed. Courses of blocks 50 cm x 25 cm with
    # recessed joints, and three octaves of roughness.
    direction = ((welded == np.array(cells)).astype(np.float64) - (welded == 0).astype(np.float64))
    direction /= np.sqrt((direction * direction).sum(axis=1, keepdims=True))
    course = np.floor(flat[:, 1] / 0.25)
    along = flat[:, 0] + flat[:, 2] + 0.25 * (course % 2.0)
    joint_y = np.abs(flat[:, 1] / 0.25 - course - 0.5) * 2.0
    joint_x = np.abs(along / 0.5 - np.floor(along / 0.5) - 0.5) * 2.0
    joint = np.maximum(joint_x, joint_y)
    recess = np.clip((joint - 0.86) / 0.14, 0.0, 1.0)
    block = hash_unit(np.floor(along / 0.5), course, seed=511)
    rough = fractal(flat * 22.0 + 5.0, 3, seed=523)
    displacement = 0.012 * block + 0.004 * rough - 0.014 * recess * recess
    positions = (flat + direction * displacement[:, None]).astype(F32)
    indices = np.ascontiguousarray(tri).astype(np.uint32).reshape(-1)
    uvs = np.stack([flat[:, 0] + flat[:, 2], flat[:, 1]], axis=-1).astype(F32)
    write_gltf(out, 'dense_wall', positions, area_normals(positions, indices), uvs, indices,
               [0.62, 0.58, 0.52, 1.0])


def unit_rows(vectors):
    return vectors / (np.sqrt((vectors * vectors).sum(axis=-1, keepdims=True)) + 1e-12)


def plant_mesh(small):
    """One shrub about 1 m tall standing at the origin: (positions, uvs, indices)."""
    stems = 6 if small else 36
    leaves = 60 if small else 8000
    segments = 6
    s = np.arange(stems, dtype=np.int64)
    base = np.stack([(hash_unit(s, seed=801) - 0.5) * 0.3, np.zeros(stems),
                     (hash_unit(s, seed=802) - 0.5) * 0.3], axis=-1)
    direction = unit_rows(np.stack([(hash_unit(s, seed=803) - 0.5) * 1.2, np.ones(stems),
                                    (hash_unit(s, seed=804) - 0.5) * 1.2], axis=-1))
    length = 0.5 + 0.5 * hash_unit(s, seed=805)
    droop = direction * np.array([1.0, 0.0, 1.0]) * 0.35

    def centre(stem, t):
        return (base[stem] + direction[stem] * (length[stem] * t)[..., None]
                + droop[stem] * (length[stem] * t * t)[..., None])

    # Stems: tapered tubes of triangular section.
    u = unit_rows(np.cross(direction, np.array([0.0, 0.0, 1.0])))
    v = np.cross(direction, u)
    corners = np.stack([u, -0.5 * u + 0.866 * v, -0.5 * u - 0.866 * v], axis=1)       # stem, 3, 3
    along = np.arange(segments + 1, dtype=np.float64) / segments
    ring_centre = centre(s[:, None], np.broadcast_to(along, (stems, segments + 1)))    # stem, ring, 3
    radius = 0.006 * (1.0 - 0.8 * along)
    stem_positions = (ring_centre[:, :, None, :] + corners[:, None, :, :] * radius[None, :, None, None]).reshape(-1, 3)
    ring = np.arange(segments, dtype=np.int64)[None, :, None] * 3
    corner = np.arange(3, dtype=np.int64)[None, None, :]
    start = s[:, None, None] * (segments + 1) * 3 + ring
    a0 = start + corner
    a1 = start + (corner + 1) % 3
    stem_indices = np.stack([a0, a1, a0 + 3, a1, a1 + 3, a0 + 3], axis=-1).reshape(-1)
    stem_uvs = np.zeros((len(stem_positions), 2))

    # Leaves: a folded diamond of two triangles each, attached along the stems.
    k = np.arange(leaves, dtype=np.int64)
    stem = (hash_u32(k, seed=811) % np.uint32(stems)).astype(np.int64)
    root = centre(stem, 0.25 + 0.75 * hash_unit(k, seed=812))
    axis = unit_rows(np.stack([hash_unit(k, seed=813) - 0.5, (hash_unit(k, seed=814) - 0.2) * 0.8,
                               hash_unit(k, seed=815) - 0.5], axis=-1))
    side = unit_rows(np.cross(axis, np.stack([hash_unit(k, seed=816) - 0.5, np.ones(leaves),
                                              hash_unit(k, seed=817) - 0.5], axis=-1)))
    fold = np.cross(side, axis)
    long = (0.05 + 0.04 * hash_unit(k, seed=818))[:, None]
    wide = (0.018 + 0.012 * hash_unit(k, seed=819))[:, None]
    middle = root + axis * 0.45 * long + fold * 0.004
    leaf_positions = np.stack([root, middle + side * wide, middle - side * wide, root + axis * long],
                              axis=1).reshape(-1, 3)
    leaf_uvs = np.broadcast_to(np.array([[0.5, 0.0], [0.0, 0.45], [1.0, 0.45], [0.5, 1.0]]),
                               (leaves, 4, 2)).reshape(-1, 2)
    first = k[:, None] * 4 + len(stem_positions)
    leaf_indices = (first + np.array([0, 1, 3, 0, 3, 2])).reshape(-1)
    return (np.concatenate([stem_positions, leaf_positions]), np.concatenate([stem_uvs, leaf_uvs]),
            np.concatenate([stem_indices, leaf_indices]))


PLANT_PATCH_SIZE = 10.0
PLANT_PATCH_SIDE = 15


def plant_patch_layout():
    """The shrubs of one patch: x, z, (cosine, sine) of the yaw, and scale (float64).

    The scene generator instances single shrubs with the same layout.
    """
    side = PLANT_PATCH_SIDE
    a, b = np.meshgrid(np.arange(side, dtype=np.int64), np.arange(side, dtype=np.int64), indexing='ij')
    a, b = a.reshape(-1), b.reshape(-1)
    spacing = PLANT_PATCH_SIZE / side
    x = (a + 0.15 + 0.7 * hash_unit(a, b, seed=831)) * spacing - 0.5 * PLANT_PATCH_SIZE
    z = (b + 0.15 + 0.7 * hash_unit(a, b, seed=832)) * spacing - 0.5 * PLANT_PATCH_SIZE
    turn = unit_rows(np.stack([hash_unit(a, b, seed=833) - 0.5, hash_unit(a, b, seed=834) - 0.5], axis=-1))
    scale = 0.7 + 0.6 * hash_unit(a, b, seed=835)
    return x, z, turn, scale


def plant(out, small):
    positions, uvs, indices = plant_mesh(small)
    positions = positions.astype(F32)
    write_gltf(out, 'plant', positions, area_normals(positions, indices), uvs.astype(F32),
               indices.astype(np.uint32), [0.3, 0.46, 0.2, 1.0], double_sided=True)


def plant_patch(out, small):
    positions, uvs, indices = plant_mesh(small)
    x, z, turn, scale = plant_patch_layout()
    cosine, sine = turn[:, 0, None], turn[:, 1, None]
    px, py, pz = positions[None, :, 0], positions[None, :, 1], positions[None, :, 2]
    # A yaw about +y (the engine's convention for rotation_degrees.y), then scale and offset.
    moved = np.stack([(cosine * px + sine * pz) * scale[:, None] + x[:, None],
                      np.broadcast_to(py, (len(x), positions.shape[0])) * scale[:, None],
                      (-sine * px + cosine * pz) * scale[:, None] + z[:, None]], axis=-1).reshape(-1, 3).astype(F32)
    all_indices = (indices[None, :] + np.arange(len(x), dtype=np.int64)[:, None] * len(positions)).reshape(-1)
    write_gltf(out, 'plant_patch', moved, area_normals(moved, all_indices), np.tile(uvs, (len(x), 1)).astype(F32),
               all_indices.astype(np.uint32), [0.3, 0.46, 0.2, 1.0], double_sided=True)


FIXTURES = {'terrain': terrain, 'sphere': sphere, 'thin': thin_detail, 'wall': wall,
            'plant': plant, 'plant_patch': plant_patch}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--out', default=str(REPO / 'out' / 'm8' / 'fixtures'))
    parser.add_argument('--preset', choices=('full', 'small'), default='full')
    parser.add_argument('--only', default='')
    arguments = parser.parse_args()
    wanted = [n for n in arguments.only.split(',') if n] or list(FIXTURES)
    for name in wanted:
        FIXTURES[name](Path(arguments.out), arguments.preset == 'small')


if __name__ == '__main__':
    main()
