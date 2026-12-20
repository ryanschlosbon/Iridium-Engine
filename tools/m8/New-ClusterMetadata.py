"""Writes the cluster-cook variant of a model's .iridium.meta (generate_clusters on,
M8.2) for M8 cooks. The source meta is read from the local asset library; the variant
goes to out/m8/meta and is never committed.

    python tools/m8/New-ClusterMetadata.py <source .iridium.meta> <output .clusters.iridium.meta>
"""
import json
import sys


def main(source: str, output: str) -> None:
    with open(source, 'rb') as f:
        raw = f.read()
    newline = '\r\n' if b'\r\n' in raw else '\n'
    meta = json.loads(raw.decode('utf-8'))
    meta['settings']['values']['generate_clusters'] = True
    text = json.dumps(meta, indent=2) + '\n'
    with open(output, 'w', encoding='utf-8', newline=newline) as f:
        f.write(text)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
