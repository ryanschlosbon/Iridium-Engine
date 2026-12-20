"""Re-pins benchmark-manifest content hashes after a deliberate content change.

Benchmark manifests under assets/ pin each content file as
{ "path": ..., "sha256": ... } and refuse to load on a mismatch. After an
intended change (for example an importer upgrade of a model sidecar, M8.0) this
rewrites the pins of the named files, and only those, to the files' current
hashes. Formatting is untouched: only the 64 hex digits change.

    python tools/m8/Repin-ContentHashes.py <root-relative path> [...]   # dry run
    python tools/m8/Repin-ContentHashes.py --write <root-relative path> [...]

Paths are relative to an asset root, as manifests write them
(models/alfa_romeo/alfa_romeo.gltf.iridium.meta). Project content under assets/
wins over the local asset library (IRIDIUM_LOCAL_ASSET_ROOT, else
iridium.local.json here or in the main checkout).
"""
import hashlib
import json
import os
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]


def local_asset_root():
    configured = os.environ.get('IRIDIUM_LOCAL_ASSET_ROOT', '').strip()
    candidates = [REPO]
    git = REPO / '.git'
    if git.is_file():   # a worktree: fall back to the main checkout's file
        match = re.match(r'gitdir:\s*(.+)', git.read_text(encoding='utf-8').strip())
        if match:
            candidates.append(Path(match.group(1)).resolve().parents[2])
    for base in candidates:
        if configured:
            break
        config = base / 'iridium.local.json'
        if config.is_file():
            configured = json.loads(config.read_text(encoding='utf-8')).get('localAssetRoot', '').strip()
    return Path(configured) if configured else None


def sha256(path):
    digest = hashlib.sha256()
    with open(path, 'rb') as stream:
        for block in iter(lambda: stream.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def main():
    arguments = sys.argv[1:]
    write = '--write' in arguments
    paths = [a for a in arguments if a != '--write']
    if not paths:
        raise SystemExit(__doc__)
    local = local_asset_root()
    current = {}
    for relative in paths:
        resolved = REPO / 'assets' / relative
        if not resolved.is_file() and local:
            resolved = local / relative
        if not resolved.is_file():
            raise SystemExit(f'Not found in any asset root: {relative}')
        current[relative] = sha256(resolved)

    total = 0
    for manifest in sorted((REPO / 'assets').rglob('*.json')):
        text = manifest.read_bytes().decode('utf-8')
        changed = 0
        for relative, digest in current.items():
            pattern = re.compile(
                r'("path"\s*:\s*"' + re.escape(relative) + r'"\s*,\s*"sha256"\s*:\s*")([0-9a-f]{64})(")')

            def replace(match):
                nonlocal changed
                if match.group(2) != digest:
                    changed += 1
                return match.group(1) + digest + match.group(3)

            text = pattern.sub(replace, text)
        if changed:
            total += changed
            print(f'{changed:3d}  {manifest.relative_to(REPO).as_posix()}')
            if write:
                manifest.write_bytes(text.encode('utf-8'))
    for relative, digest in current.items():
        print(f'{digest}  {relative}')
    print(f'{total} pin(s) {"rewritten" if write else "would change (dry run; pass --write)"}.')


if __name__ == '__main__':
    main()
