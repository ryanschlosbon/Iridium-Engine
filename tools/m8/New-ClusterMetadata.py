"""Writes the cluster-cook variant of a model's .iridium.meta (generate_clusters on,
M8.2) for M8 cooks. The source meta is read from the local asset library; the variant
goes to out/m8/meta and is never committed.

    python tools/m8/New-ClusterMetadata.py <source .iridium.meta> <output .clusters.iridium.meta> [64|keep|coverage|nothin]

A third argument of 64 also sets cluster_triangles_64 (the M8.8 candidate); keep sets
cluster_keep_source_vertices (M8b.3: no per-level vertex fitting); coverage sets
cluster_preserve_coverage (M8b.5: thin geometry keeps its covered area); nothin clears
cluster_thin_coverage (M8b.8: double-sided primitives preserve coverage by default).
"""
import json
import sys


def main(source: str, output: str, option: str = '') -> None:
    with open(source, 'rb') as f:
        raw = f.read()
    newline = '\r\n' if b'\r\n' in raw else '\n'
    meta = json.loads(raw.decode('utf-8'))
    meta['settings']['values']['generate_clusters'] = True
    if option == '64':
        meta['settings']['values']['cluster_triangles_64'] = True
    if option == 'keep':
        meta['settings']['values']['cluster_keep_source_vertices'] = True
    if option == 'nothin':
        meta['settings']['values']['cluster_thin_coverage'] = False
    if option == 'coverage':
        meta['settings']['values']['cluster_preserve_coverage'] = True
    text = json.dumps(meta, indent=2) + '\n'
    with open(output, 'w', encoding='utf-8', newline=newline) as f:
        f.write(text)


if __name__ == '__main__':
    if len(sys.argv) not in (3, 4) or (len(sys.argv) == 4 and sys.argv[3] not in ('64', 'keep', 'coverage', 'nothin')):
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2], sys.argv[3] if len(sys.argv) == 4 else '')
