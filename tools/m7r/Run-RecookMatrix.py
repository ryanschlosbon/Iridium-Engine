# M7.9.4 cook edit-case matrix (docs/milestones/M7-completion.md, M7.9.4).
#
# For each model, copies its source folder from the local asset library to a scratch
# root outside the repository, then cooks a sequence of edit cases with
# IridiumCookAsset (--child-artifacts on, the editor's product form) against one DDC
# that starts empty. Each case records:
#   - the DDC entries it wrote, by artifact type (the exact rebuild set: a texture child,
#     a per-primitive LOD entry, the model parent);
#   - preparation (receipt-hit or source-parse) and parent status;
#   - the progress-log summaries (texture views built/hit, LOD results reused/generated)
#     and per-stage wall spans;
#   - for the one-texture case, how many views the edited image feeds.
# Superseded edits: cold cooks against fresh DDCs, stopped at fractions of the cold
# cook's wall time (--cancel-after-ms), report the cancellation latency and the stage it landed in; one
# more cook then completes against the last cancelled DDC and keeps the children the
# cancelled cooks stored.
#
# Usage (from the repository root, Release tools built):
#   python tools/m7r/Run-RecookMatrix.py --label m7c-794 [--models alfa-lod porsche930]
#       [--cancel-fractions 0.1 0.3 0.5 0.7 0.9] [--keep-work]
# Output: out/m7r/recook/<label>/<model>/{matrix.json, <case>.stderr.txt}, plus
# out/m7r/recook/<label>/summary.md. Wall times are indicative unless the machine is
# idle; entry counts, statuses and hashes are exact.
import argparse, collections, json, os, pathlib, re, shutil, struct, subprocess, sys, tempfile, time

REPO = pathlib.Path(__file__).resolve().parents[2]
PROGRESS = re.compile(
    r'IRIDIUM_COOK_PROGRESS stage=(\S+)(?: completed=(\d+) total=(\d+))? elapsed_ms=(\d+) detail="(.*)"')


def local_asset_root():
    env = os.environ.get('IRIDIUM_LOCAL_ASSET_ROOT')
    if env:
        return pathlib.Path(env)
    for candidate in (REPO / 'iridium.local.json',):
        if candidate.exists():
            return pathlib.Path(json.loads(candidate.read_text(encoding='utf-8-sig'))['localAssetRoot'])
    raise SystemExit('No local asset root (iridium.local.json or IRIDIUM_LOCAL_ASSET_ROOT).')


# folder: the source folder under the local root; gltf: the file inside it; meta: the
# metadata to cook with (repo-relative), else the sidecar beside the source.
MODELS = {
    'alfa-lod': {'folder': 'models/alfa_romeo', 'gltf': 'alfa_romeo.gltf',
                 'meta': 'out/m7r/meta/alfa_romeo.lod.iridium.meta'},
    'alfa': {'folder': 'models/alfa_romeo', 'gltf': 'alfa_romeo.gltf', 'meta': None},
    'porsche930': {'folder': 'porsche911930t', 'gltf': 'porsche911930t.gltf', 'meta': None},
    'porsche911': {'folder': 'models/porsche_911_carrera4s', 'gltf': 'porsche_911_carrera4s.gltf',
                   'meta': None},
}


def ddc_entries(ddc):
    """Every artifact in the DDC: path -> artifact type (header bytes 48..80)."""
    entries = {}
    for path in ddc.glob('*/*.irartifact'):
        with open(path, 'rb') as handle:
            header = handle.read(80)
        entries[str(path)] = header[48:80].split(b'\0')[0].decode('ascii', 'replace')
    return entries


class Matrix:
    def __init__(self, args, name, spec, out):
        self.args, self.name, self.spec, self.out = args, name, spec, out
        self.work = pathlib.Path(args.work) / name
        self.root = self.work / 'root'
        self.model_dir = self.root / spec['folder']
        self.gltf = self.model_dir / spec['gltf']
        self.records = []

    def setup(self, asset_root):
        if self.work.exists():
            shutil.rmtree(self.work)
        shutil.copytree(asset_root / self.spec['folder'], self.model_dir)
        source_meta = (REPO / self.spec['meta']) if self.spec['meta'] else \
            asset_root / self.spec['folder'] / (self.spec['gltf'] + '.iridium.meta')
        self.base_meta = self.work / 'base.meta'
        shutil.copyfile(source_meta, self.base_meta)
        # The copied sidecar must not be the one the cook reads implicitly.
        sidecar = self.model_dir / (self.spec['gltf'] + '.iridium.meta')
        if sidecar.exists():
            sidecar.unlink()
        self.ddc = self.work / 'ddc'
        self.ddc.mkdir(parents=True)

    def write_meta(self, label, mutate):
        meta = json.loads(self.base_meta.read_text(encoding='utf-8-sig'))
        mutate(meta)
        path = self.work / f'{label}.meta'
        path.write_text(json.dumps(meta, indent=2), encoding='utf-8')
        return path

    def cook(self, case, metadata, ddc=None, cancel_ms=None, expect=None):
        ddc = ddc or self.ddc
        before = ddc_entries(ddc)
        command = [str(self.args.cook), '--source', str(self.gltf), '--metadata', str(metadata),
                   '--asset-root', str(self.root), '--ddc', str(ddc), '--child-artifacts', 'on']
        if cancel_ms is not None:
            command += ['--cancel-after-ms', str(cancel_ms)]
        start = time.perf_counter()
        proc = subprocess.run(command, capture_output=True, text=True, encoding='utf-8',
                              errors='replace')
        wall = time.perf_counter() - start
        (self.out / f'{case}.stderr.txt').write_text(proc.stderr, encoding='utf-8')
        stdout = proc.stdout.strip()
        result = json.loads(stdout) if stdout.startswith('{') else {'status': 'unparsed',
                                                                    'raw': stdout[-2000:]}
        after = ddc_entries(ddc)
        written = collections.Counter(kind for path, kind in after.items() if path not in before)
        stages, order, textures, lods = {}, [], None, None
        for line in proc.stderr.splitlines():
            match = PROGRESS.search(line)
            if not match:
                continue
            stage, ms, detail = match.group(1), int(match.group(4)), match.group(5)
            if stage not in stages:
                stages[stage] = [ms, ms]
                order.append(stage)
            stages[stage][1] = ms
            if stage == 'textures' and 'texture views' in detail and 'complete' in detail:
                textures = detail
            if stage == 'geometry-lods' and ('reused' in detail or 'generated' in detail):
                lods = detail
        spans = {}
        for index, stage in enumerate(order):
            end = stages[order[index + 1]][0] if index + 1 < len(order) else stages[stage][1]
            spans[stage] = end - stages[stage][0]
        key = result.get('cookKey')
        parent = ddc / key[:2] / (key[2:] + '.irartifact') if key else None
        record = {
            'case': case, 'exit': proc.returncode, 'wall_s': round(wall, 3),
            'status': result.get('status'), 'preparation': result.get('preparation'),
            'cookKey': key, 'artifactHash': result.get('artifactHash'),
            'parentBytes': parent.stat().st_size if parent and parent.exists() else None,
            'written': dict(sorted(written.items())),
            'textures': textures, 'lods': lods, 'stage_ms': spans,
            'diagnostics': [d for d in result.get('diagnostics', [])
                            if d.get('severity') != 'info'],
        }
        for field in ('cancelAfterMs', 'cancelRequested', 'stageAtCancel', 'cancelLatencyMs'):
            if field in result:
                record[field] = result[field]
        if expect is not None:
            record['expected'] = expect
            record['pass'] = all(expect_value(record, field, value)
                                 for field, value in expect.items())
        self.records.append(record)
        brief = {k: record.get(k) for k in ('case', 'exit', 'wall_s', 'status', 'preparation',
                                            'written', 'pass', 'stageAtCancel', 'cancelLatencyMs')
                 if k in record}
        print(f'[{self.name}] ' + json.dumps(brief), flush=True)
        return record

    def inspect(self, record, ddc=None):
        ddc = ddc or self.ddc
        parent = ddc / record['cookKey'][:2] / (record['cookKey'][2:] + '.irartifact')
        proc = subprocess.run([str(self.args.inspect), str(parent)], capture_output=True,
                              text=True, encoding='utf-8', errors='replace')
        return json.loads(proc.stdout)

    def views_of_image(self, listing, image_index):
        """Distinct texture children (view keys) whose source is image_index."""
        return len({view['viewKey'] for view in listing['textureViewProducts']
                    if view.get('sourceImageIndex') == image_index})


def section_name(id):
    """A section id as its FourCC (big-endian ASCII), else as text."""
    if isinstance(id, int):
        raw = id.to_bytes(4, 'big')
        if all(32 <= c < 127 for c in raw):
            return raw.decode('ascii')
    return str(id)


def section_changes(base, listing):
    """Parent sections whose bytes differ from the cold cook's (by FourCC)."""
    before = {section['id']: section['sha256'] for section in base['sections']}
    after = {section['id']: section['sha256'] for section in listing['sections']}
    return sorted(section_name(id) for id in before.keys() | after.keys()
                  if before.get(id) != after.get(id))


def expect_value(record, field, value):
    if field == 'written':
        return record['written'] == value
    return record.get(field) == value


def run_model(args, name, asset_root, out_root):
    spec = MODELS[name]
    out = out_root / name
    out.mkdir(parents=True)
    matrix = Matrix(args, name, spec, out)
    matrix.setup(asset_root)
    meta = json.loads(matrix.base_meta.read_text(encoding='utf-8-sig'))
    values = meta['settings']['values']
    lods_on = bool(values.get('generate_lods'))
    model_only = {'iridium.model': 1}

    cold = matrix.cook('0-cold', matrix.base_meta)
    cold_listing = matrix.inspect(cold)
    matrix.cook('1-unchanged', matrix.base_meta,
                expect={'preparation': 'receipt-hit', 'status': 'cache-hit', 'written': {}})

    # Material only: one material's roughness override changes.
    material_guid = next(s['guid'] for s in meta['subassets'] if s['sourceKey'] == 'materials/0')

    def material_edit(m):
        overrides = m['settings']['values'].setdefault('material_overrides', {})
        entry = overrides.setdefault(material_guid, {'schema_version': 1, 'values': {}})
        entry['values']['/pbrMetallicRoughness/roughnessFactor'] = 0.37
    matrix.cook('2-material-only', matrix.write_meta('material', material_edit),
                expect={'status': 'built', 'written': model_only})

    # Policy only: a transparency policy's sheet thickness (models that have one).
    policies = values.get('transparency_policies') or {}
    if policies:
        policy_guid = sorted(policies)[0]

        def policy_edit(m):
            policy = m['settings']['values']['transparency_policies'][policy_guid]
            policy['thin_sheet_thickness_m'] = policy.get('thin_sheet_thickness_m', 0.001) * 2.0
        matrix.cook('3-policy-only', matrix.write_meta('policy', policy_edit),
                    expect={'status': 'built', 'written': model_only})

    # One primitive: nudge vertex 0's TEXCOORD_0.u of mesh 0 / primitive 0 inside its range.
    gltf = json.loads(matrix.gltf.read_text(encoding='utf-8'))
    primitive = gltf['meshes'][0]['primitives'][0]
    accessor = gltf['accessors'][primitive['attributes']['TEXCOORD_0']]
    view = gltf['bufferViews'][accessor['bufferView']]
    binary = matrix.model_dir / gltf['buffers'][view['buffer']]['uri']
    offset = view.get('byteOffset', 0) + accessor.get('byteOffset', 0)
    original_bin = binary.read_bytes()
    edited = bytearray(original_bin)
    u = struct.unpack_from('<f', edited, offset)[0]
    # min/max are optional for TEXCOORD; stay inside them when present.
    low, high = (accessor['min'][0], accessor['max'][0]) if 'min' in accessor else (-1e30, 1e30)
    struct.pack_into('<f', edited, offset,
                     min(high, max(low, u + (1e-3 if u + 1e-3 <= high else -1e-3))))
    binary.write_bytes(bytes(edited))
    # A primitive belongs to the LOD cache only when LODs are on and it is opaque; the
    # expectation allows one entry or none.
    one_primitive = matrix.cook('4-one-primitive', matrix.base_meta,
                                expect={'status': 'built'})
    one_primitive['pass'] = one_primitive['status'] == 'built' and \
        set(one_primitive['written']) <= {'iridium.model', 'iridium.model-lod-levels'} and \
        one_primitive['written'].get('iridium.model') == 1 and \
        one_primitive['written'].get('iridium.model-lod-levels', 0) <= (1 if lods_on else 0)
    binary.write_bytes(original_bin)

    # One texture: trailing bytes after IEND change the image hash; decoders ignore them.
    image_index, image = next((index, entry) for index, entry in enumerate(gltf['images'])
                              if entry.get('uri', '').lower().endswith('.png'))
    texture = matrix.model_dir / image['uri']
    original_png = texture.read_bytes()
    texture.write_bytes(original_png + b'M7.9.4')
    one_texture = matrix.cook('5-one-texture', matrix.base_meta, expect={'status': 'built'})
    feeds = matrix.views_of_image(matrix.inspect(one_texture), image_index)
    one_texture['imageIndex'] = image_index
    one_texture['viewsOfImage'] = feeds
    one_texture['pass'] = one_texture['status'] == 'built' and \
        one_texture['written'] == {'iridium.model': 1, 'iridium.texture': feeds} and feeds > 0
    texture.write_bytes(original_png)

    # A geometry-only setting (LOD models): every LOD regenerates, no texture child.
    if lods_on:
        def geometry_edit(m):
            settings = m['settings']['values']
            settings['lod_transactional_topology'] = not settings.get(
                'lod_transactional_topology', True)
        geometry = matrix.cook('6-geometry-setting', matrix.write_meta('geometry', geometry_edit),
                               expect={'status': 'built'})
        geometry['pass'] = geometry['status'] == 'built' and \
            'iridium.texture' not in geometry['written'] and \
            geometry['written'].get('iridium.model') == 1

    matrix.cook('7-unchanged-after-restore', matrix.base_meta,
                expect={'status': 'cache-hit', 'written': {},
                        'artifactHash': cold['artifactHash']})

    # Superseded edits: cold cooks stopped at fractions of the cold cook's wall time,
    # each against its own DDC, then the newest revision completes against the last
    # cancelled one (reusing whatever children the cancelled cook stored).
    cancel_ddc = None
    for fraction in args.cancel_fractions:
        delay = max(1, int(cold['wall_s'] * 1000 * fraction))
        ddc = matrix.work / f'ddc-cancel-{delay}'
        ddc.mkdir()
        record = matrix.cook(f'8-superseded-cancel-{delay}ms', matrix.base_meta, ddc=ddc,
                             cancel_ms=delay)
        # A stop in preparation reports its cancellation as an error diagnostic;
        # a stop anywhere else must report none.
        record['pass'] = record['status'] == 'cancelled' or (
            record['status'] == 'built' and
            not any(d['severity'] == 'error' for d in record['diagnostics']))
        if record['status'] == 'cancelled':
            cancel_ddc = ddc
    if cancel_ddc is not None:
        newest = matrix.cook('9-newest-after-cancel', matrix.base_meta, ddc=cancel_ddc,
                             expect={'status': 'built', 'artifactHash': cold['artifactHash']})

    for record in matrix.records:
        if record['status'] == 'built' and record['case'][0] in '23456':
            record['sectionsChanged'] = section_changes(cold_listing, matrix.inspect(record))

    report = {'model': name, 'cook': str(args.cook), 'source': spec['folder'] + '/' + spec['gltf'],
              'metadata': spec['meta'] or 'sidecar', 'lods': lods_on,
              'material_guid': material_guid, 'texture_edited': image['uri'],
              'records': matrix.records}
    (out / 'matrix.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
    if not args.keep_work:
        shutil.rmtree(matrix.work)
    return report


def summarize(reports):
    lines = ['| Model | Case | Prep | Parent | Written (model / texture / LOD) | Pass | Wall s | Note |',
             '|---|---|---|---|---|---|---:|---|']
    for report in reports:
        for record in report['records']:
            written = record['written']
            counts = '{} / {} / {}'.format(written.get('iridium.model', 0),
                                          written.get('iridium.texture', 0),
                                          written.get('iridium.model-lod-levels', 0))
            note = ''
            if 'cancelLatencyMs' in record:
                note = 'stop at {} ({} ms), latency {:.1f} ms'.format(
                    record['stageAtCancel'], record['cancelAfterMs'], record['cancelLatencyMs'])
            else:
                parts = []
                if 'viewsOfImage' in record:
                    parts.append(f"image feeds {record['viewsOfImage']} views")
                if 'sectionsChanged' in record:
                    parts.append('sections ' + ','.join(record['sectionsChanged']))
                if record.get('lods'):
                    parts.append(record['lods'])
                note = '; '.join(parts)
            verdict = {True: 'yes', False: '**NO**'}.get(record.get('pass'), '')
            lines.append(f"| {report['model']} | {record['case']} | {record['preparation'] or ''} | "
                         f"{record['status']} | {counts} | {verdict} | {record['wall_s']} | {note} |")
    return '\n'.join(lines) + '\n'


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--label', required=True)
    parser.add_argument('--models', nargs='+', default=['alfa-lod', 'porsche930'],
                        choices=sorted(MODELS))
    parser.add_argument('--cancel-fractions', nargs='*', type=float,
                        default=[0.1, 0.3, 0.5, 0.7, 0.9])
    parser.add_argument('--cook', default=str(REPO / 'out/build/x64-release/bin/IridiumCookAsset.exe'))
    parser.add_argument('--inspect',
                        default=str(REPO / 'out/build/x64-release/bin/IridiumInspectCookedModel.exe'))
    parser.add_argument('--work', default=None,
                        help='scratch root outside the repository (default: %%TEMP%%)')
    parser.add_argument('--keep-work', action='store_true')
    parser.add_argument('--resummarize', action='store_true',
                        help='rewrite summary.md from an existing run\'s matrix.json files')
    args = parser.parse_args()
    if args.resummarize:
        out_root = REPO / 'out/m7r/recook' / args.label
        reports = [json.loads(path.read_text(encoding='utf-8'))
                   for path in sorted(out_root.glob('*/matrix.json'))]
        for report in reports:
            for record in report['records']:
                if 'sectionsChanged' in record:
                    record['sectionsChanged'] = [section_name(id) if isinstance(id, int) else id
                                                 for id in record['sectionsChanged']]
        summary = summarize(reports)
        (out_root / 'summary.md').write_text(summary, encoding='utf-8')
        print(summary)
        return 0
    args.cook, args.inspect = pathlib.Path(args.cook), pathlib.Path(args.inspect)
    if args.work is None:
        args.work = str(pathlib.Path(tempfile.gettempdir()) / f'iridium-recook-{args.label}')
    if pathlib.Path(args.work).resolve().is_relative_to(REPO):
        raise SystemExit('--work must be outside the repository (local content is copied there).')
    out_root = REPO / 'out/m7r/recook' / args.label
    if out_root.exists():
        raise SystemExit(f'Output directory already exists: {out_root}')
    out_root.mkdir(parents=True)
    asset_root = local_asset_root()
    reports = [run_model(args, name, asset_root, out_root) for name in args.models]
    summary = summarize(reports)
    (out_root / 'summary.md').write_text(summary, encoding='utf-8')
    print(summary)
    if not args.keep_work and pathlib.Path(args.work).exists():
        shutil.rmtree(args.work)
    failed = [r['case'] for report in reports for r in report['records'] if r.get('pass') is False]
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
