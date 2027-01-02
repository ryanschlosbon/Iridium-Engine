"""Converts a binary PLY triangle scan (positions and triangles) to glTF with one
binary buffer, for local testing of very dense meshes (for example Stanford Lucy,
which is research-only content: the output stays in the local asset library and is
never committed).

    python -I tools/m8/Convert-PlyToGltf.py <scan.ply> <output directory> <name>
        [--height 2.0] [--z-up]

The mesh is centred on the ground plane's origin and scaled to --height metres.
Normals are area-weighted; texture coordinates are a planar projection (the scan has
none). Only the PLY subset scans use is read: float x, y, z per vertex and a list of
three int indices per face, little or big endian.
"""
import argparse
import hashlib
import json
from pathlib import Path

import numpy as np


def read_ply(path):
    with open(path, 'rb') as stream:
        if stream.readline().strip() != b'ply':
            raise SystemExit('not a PLY file')
        endian = None
        elements = []
        while True:
            line = stream.readline()
            if not line:
                raise SystemExit('PLY header is not terminated')
            words = line.decode('ascii').split()
            if not words or words[0] == 'comment':
                continue
            if words[0] == 'format':
                endian = {'binary_little_endian': '<', 'binary_big_endian': '>'}.get(words[1])
                if endian is None:
                    raise SystemExit('only binary PLY is supported')
            elif words[0] == 'element':
                elements.append((words[1], int(words[2]), []))
            elif words[0] == 'property':
                elements[-1][2].append(words[1:])
            elif words[0] == 'end_header':
                break
        scalar = {'char': 'i1', 'uchar': 'u1', 'short': 'i2', 'ushort': 'u2', 'int': 'i4',
                  'uint': 'u4', 'float': 'f4', 'double': 'f8', 'int8': 'i1', 'uint8': 'u1',
                  'int16': 'i2', 'uint16': 'u2', 'int32': 'i4', 'uint32': 'u4',
                  'float32': 'f4', 'float64': 'f8'}
        positions = indices = None
        for name, count, properties in elements:
            if name == 'vertex':
                fields = [(p[1], endian + scalar[p[0]]) for p in properties]
                data = np.fromfile(stream, dtype=np.dtype(fields), count=count)
                positions = np.stack([data['x'], data['y'], data['z']], axis=1).astype('<f4')
            elif name == 'face':
                if len(properties) != 1 or properties[0][0] != 'list':
                    raise SystemExit('faces must be a single index list')
                fields = [('n', endian + scalar[properties[0][1]]),
                          ('i', endian + scalar[properties[0][2]], (3,))]
                data = np.fromfile(stream, dtype=np.dtype(fields), count=count)
                if not np.all(data['n'] == 3):
                    raise SystemExit('only triangles are supported')
                indices = data['i'].astype('<u4')
            else:
                raise SystemExit(f'unsupported PLY element {name}')
    if positions is None or indices is None:
        raise SystemExit('PLY has no vertices or no faces')
    return positions, indices


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('ply')
    parser.add_argument('out')
    parser.add_argument('name')
    parser.add_argument('--height', type=float, default=2.0)
    parser.add_argument('--z-up', action='store_true')
    arguments = parser.parse_args()

    positions, indices = read_ply(arguments.ply)
    if arguments.z_up:
        positions = np.stack([positions[:, 0], positions[:, 2], -positions[:, 1]], axis=1)
    low, high = positions.min(axis=0), positions.max(axis=0)
    scale = arguments.height / float(high[1] - low[1])
    centre = np.array([(low[0] + high[0]) * 0.5, low[1], (low[2] + high[2]) * 0.5], dtype='f8')
    positions = ((positions.astype('f8') - centre) * scale).astype('<f4')

    a, b, c = positions[indices[:, 0]], positions[indices[:, 1]], positions[indices[:, 2]]
    face = np.cross((b - a).astype('f8'), (c - a).astype('f8'))
    normals = np.zeros((len(positions), 3), dtype='f8')
    for corner in range(3):
        for axis in range(3):
            normals[:, axis] += np.bincount(indices[:, corner], weights=face[:, axis],
                                            minlength=len(positions))
    length = np.linalg.norm(normals, axis=1)
    normals[length == 0.0] = (0.0, 1.0, 0.0)
    length[length == 0.0] = 1.0
    normals = (normals / length[:, None]).astype('<f4')
    uvs = np.stack([positions[:, 0], positions[:, 1]], axis=1).astype('<f4')

    name = arguments.name
    out = Path(arguments.out)
    out.mkdir(parents=True, exist_ok=True)
    indices = np.ascontiguousarray(indices.reshape(-1), dtype='<u4')
    parts = [indices, np.ascontiguousarray(positions), np.ascontiguousarray(normals),
             np.ascontiguousarray(uvs)]
    views, offset = [], 0
    for part, target in zip(parts, (34963, 34962, 34962, 34962)):
        views.append({'buffer': 0, 'byteOffset': offset, 'byteLength': part.nbytes,
                      'target': target})
        offset += part.nbytes
    document = {
        'asset': {'version': '2.0', 'generator': 'Iridium M8 Convert-PlyToGltf'},
        'scene': 0,
        'scenes': [{'nodes': [0]}],
        'nodes': [{'name': name, 'mesh': 0}],
        'meshes': [{'name': name, 'primitives': [{
            'attributes': {'POSITION': 1, 'NORMAL': 2, 'TEXCOORD_0': 3},
            'indices': 0, 'material': 0, 'mode': 4}]}],
        'materials': [{'name': name, 'pbrMetallicRoughness': {
            'baseColorFactor': [0.8, 0.78, 0.74, 1.0], 'metallicFactor': 0.0,
            'roughnessFactor': 0.55}}],
        'accessors': [
            {'bufferView': 0, 'componentType': 5125, 'count': int(indices.size),
             'type': 'SCALAR'},
            {'bufferView': 1, 'componentType': 5126, 'count': int(len(positions)),
             'type': 'VEC3', 'min': [float(v) for v in positions.min(axis=0)],
             'max': [float(v) for v in positions.max(axis=0)]},
            {'bufferView': 2, 'componentType': 5126, 'count': int(len(normals)),
             'type': 'VEC3'},
            {'bufferView': 3, 'componentType': 5126, 'count': int(len(uvs)), 'type': 'VEC2'},
        ],
        'bufferViews': views,
        'buffers': [{'uri': f'{name}.bin', 'byteLength': offset}],
    }
    digest = hashlib.sha256()
    with open(out / f'{name}.bin', 'wb') as stream:
        for part in parts:
            data = part.tobytes()
            stream.write(data)
            digest.update(data)
    (out / f'{name}.gltf').write_bytes((json.dumps(document, indent=2) + '\n').encode('utf-8'))
    print(f'{name}: {len(positions):,} vertices, {indices.size // 3:,} triangles, '
          f'{offset / 2**20:.0f} MiB, sha256 {digest.hexdigest()[:16]}')


if __name__ == '__main__':
    main()
