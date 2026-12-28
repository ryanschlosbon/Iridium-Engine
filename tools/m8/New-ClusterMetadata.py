"""Writes the cluster-cook variant of a model's .iridium.meta (generate_clusters on,
M8.2) for M8 cooks. The source meta is read from the local asset library; the variant
goes to out/m8/meta and is never committed.

    python tools/m8/New-ClusterMetadata.py <source .iridium.meta> <output .clusters.iridium.meta> [64]

A third argument of 64 also sets cluster_triangles_64 (the M8.8 candidate).
"""
import json
import sys


def main(source: str, output: str, small: bool = False) -> None:
    with open(source, 'rb') as f:
        raw = f.read()
    newline = '\r\n' if b'\r\n' in raw else '\n'
    meta = json.loads(raw.decode('utf-8'))
    meta['settings']['values']['generate_clusters'] = True
    if small:
        meta['settings']['values']['cluster_triangles_64'] = True
    text = json.dumps(meta, indent=2) + '\n'
    with open(output, 'w', encoding='utf-8', newline=newline) as f:
        f.write(text)


if __name__ == '__main__':
    if len(sys.argv) not in (3, 4) or (len(sys.argv) == 4 and sys.argv[3] != '64'):
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2], len(sys.argv) == 4)
