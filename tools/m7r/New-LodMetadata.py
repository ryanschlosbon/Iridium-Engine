"""Writes the LOD-cook variant of a model's .iridium.meta (M7.5 topology-transactional
LOD settings, importer version 8) for qualification cooks. The source meta is read
from the local asset library; the variant goes to out/m7r/meta and is never committed.

    python tools/m7r/New-LodMetadata.py <source .iridium.meta> <output .lod.iridium.meta>
"""
import json
import sys

LOD_SETTINGS = {
    'generate_lods': True,
    'lod_allow_boundary_collapse': True,
    'lod_split_boundary_fans': True,
    'lod_transactional_orientation': True,
    'lod_transactional_topology': True,
}


def main(source: str, output: str) -> None:
    with open(source, 'rb') as f:
        raw = f.read()
    newline = '\r\n' if b'\r\n' in raw else '\n'
    meta = json.loads(raw.decode('utf-8'))
    meta['importer']['version'] = 8
    # Same key order as the M7.5 hand-made Alfa variant: LOD settings follow the
    # first setting (bake_node_transforms).
    values = list(meta['settings']['values'].items())
    values = values[:1] + list(LOD_SETTINGS.items()) + [
        (k, v) for k, v in values[1:] if k not in LOD_SETTINGS]
    meta['settings']['values'] = dict(values)
    text = json.dumps(meta, indent=2) + '\n'
    with open(output, 'w', encoding='utf-8', newline=newline) as f:
        f.write(text)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
