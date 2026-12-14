"""Summarize M7.9.4 publication-matrix runs (tools/m7r/Run-PublishMatrix.ps1).

For each <case>.jsonl (CPU profile with the scripted-changes header), from the first
event's application frame to the end of the profile:
  - each event's apply time (the event frame's own work: synchronous publication, or
    only queuing a staged one);
  - the worst CPU frame inside the staging window (event to settled + 3 frames) and its
    offset, the median frame before the event, and the worst frame after the window
    (steady state: environmental spikes);
  - the largest texture-stream tick and frame-fence wait inside the window;
  - staged work: bytes, textures, geometry parts and swaps
    (asset.revision_stage.*), the frame of the last swap;
  - progressive level streaming after a first publication (asset.texture_stream.*):
    bytes, and the frame at which nothing is pending;
  - the largest per-frame upload (upload.bytes) and texture-stream CPU time.

    python tools/m7r/Summarize-PublishWindows.py out/m7r/publish/<label>
"""
import json
import statistics
import sys
from pathlib import Path


def load(path):
    frames, events = {}, []
    with open(path, encoding='utf-8') as stream:
        for line in stream:
            if not line.strip():
                continue
            record = json.loads(line)
            kind = record.get('type')
            if kind == 'frame':
                names = {}
                for event in record['cpu_events']:
                    names[event['name']] = max(names.get(event['name'], 0), event['duration_ns'])
                counters = record.get('counters', {})
                if isinstance(counters, list):
                    counters = {c['name']: c['value'] for c in counters}
                frames[record['frame_id']] = {
                    'total': names.get('cpu.frame.total', 0) / 1e6,
                    'stream': names.get('cpu.asset_runtime.texture_stream', 0) / 1e6,
                    'fence': names.get('cpu.renderer.frame_fence_wait', 0) / 1e6,
                    'harness': names.get('cpu.qualification.scripted_changes', 0) / 1e6,
                    'counters': counters,
                }
            elif kind == 'scripted_changes':
                events = record.get('applied_events', [])
    return frames, events


def summarize(path):
    frames, events = load(path)
    if not events:
        return {'case': path.stem, 'error': 'no applied events'}
    first = events[0]['application_frame']
    before = [frames[f]['total'] for f in frames if f < first]
    window = sorted(f for f in frames if f >= first)

    def total(name):
        return sum(frames[f]['counters'].get(name, 0) for f in window)

    def last_frame(name):
        hits = [f for f in window if frames[f]['counters'].get(name, 0)]
        return hits[-1] - first if hits else None

    settled = None
    for f in window:
        c = frames[f]['counters']
        if not c.get('asset.revision_stage.pending', 0) and not c.get('asset.texture_stream.pending', 0) \
                and f > first:
            settled = f - first
            break
    largest_upload = max(window, key=lambda f: frames[f]['counters'].get('upload.bytes', 0))
    # The staging window: the event frame to 3 frames after everything settled
    # (synchronous events: the event frame and the 3 after it). Frames after it
    # are steady state; their worst is reported apart (environmental spikes).
    end = first + (settled or 1) + 3
    inside = [f for f in window if f <= end]
    outside = [f for f in window if f > end]
    worst = max(inside, key=lambda f: frames[f]['total'])
    worst_outside = max(outside, key=lambda f: frames[f]['total']) if outside else None
    return {
        'case': path.stem,
        'events': [{'action': e['action'], 'count': e.get('count'),
                    'offset': e['application_frame'] - first,
                    'apply_ms': round(e['apply_ns'] / 1e6, 2)} for e in events],
        'median_before_ms': round(statistics.median(before), 3) if before else None,
        'worst_ms': round(frames[worst]['total'], 2), 'worst_offset': worst - first,
        'worst_harness_ms': round(frames[worst]['harness'], 2),
        'worst_outside_ms': round(frames[worst_outside]['total'], 2) if worst_outside else None,
        'max_fence_ms': round(max(frames[f]['fence'] for f in inside), 2),
        'staged_mb': round(total('asset.revision_stage.bytes') / 1e6, 1),
        'staged_textures': total('asset.revision_stage.textures'),
        'geometry_parts': total('asset.revision_stage.geometry_parts'),
        'texture_parts': total('asset.revision_stage.texture_parts'),
        'swaps': total('asset.revision_stage.swapped'),
        'last_swap_offset': last_frame('asset.revision_stage.swapped'),
        'tick_mb': round(total('asset.texture_stream.bytes') / 1e6, 1),
        # M7.9.4c: uploads with deferred visibility (no frame waits on them).
        'deferred_mb': round(total('upload.deferred_bytes') / 1e6, 1),
        'stream_levels': total('asset.texture_stream.levels'),
        'settled_offset': settled,
        'largest_upload_mb': round(frames[largest_upload]['counters'].get('upload.bytes', 0) / 1e6, 1),
        'largest_upload_offset': largest_upload - first,
        'max_stream_ms': round(max(frames[f]['stream'] for f in window), 2),
        'frames_over_2x': sum(1 for f in inside
                              if before and frames[f]['total'] > 2 * statistics.median(before)),
    }


def main():
    root = Path(sys.argv[1])
    rows = [summarize(path) for path in sorted(root.glob('*.jsonl'))]
    (root / 'summary.json').write_text(json.dumps(rows, indent=2), encoding='utf-8')
    lines = ['| Case | Apply ms | Median ms | Worst in window ms (+frame) | >2x frames | '
             'Max tick ms | Max fence wait ms | Staged MB (tex / tex parts / arena parts) | Swap at | Settled at | '
             'Largest upload MB (+frame) | Deferred MB | Worst outside ms |',
             '|---|---|---:|---|---:|---:|---:|---|---:|---:|---|---:|---:|']
    for r in rows:
        if 'error' in r:
            lines.append(f"| {r['case']} | {r['error']} |")
            continue
        apply = ' / '.join(str(e['apply_ms']) for e in r['events'])
        lines.append(
            f"| {r['case']} | {apply} | {r['median_before_ms']} | {r['worst_ms']} (+{r['worst_offset']}) | "
            f"{r['frames_over_2x']} | {r['max_stream_ms']} | {r['max_fence_ms']} | "
            f"{r['staged_mb']} ({r['staged_textures']} / {r['texture_parts']} / "
            f"{r['geometry_parts']}) | "
            f"{'' if r['last_swap_offset'] is None else '+' + str(r['last_swap_offset'])} "
            f"({r['swaps']}) | "
            f"{'' if r['settled_offset'] is None else '+' + str(r['settled_offset'])} | "
            f"{r['largest_upload_mb']} (+{r['largest_upload_offset']}) | {r['deferred_mb']} | "
            f"{r['worst_outside_ms']} |")
    text = '\n'.join(lines) + '\n'
    (root / 'summary.md').write_text(text, encoding='utf-8')
    print(text)


if __name__ == '__main__':
    main()
