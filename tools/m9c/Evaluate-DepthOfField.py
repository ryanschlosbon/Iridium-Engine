"""M9c C8 depth-of-field evaluation (harness tooling only).

Scores the captures of tools/m9c/Run-DepthOfFieldEvaluation.ps1: each candidate's held frame of
each fixture against the fixture's aperture-accumulation reference:
  - meanRel / p99: relative luminance error |L - Lref| / (Lref + 0.01), mean and 99th percentile;
  - tmRMSE: RMSE of a fixed tone map (x8 exposure, x/(1+x), 1/2.2) over the frame;
  - tmRMSE@dof: the same over the pixels where defocus matters, i.e. where the reference differs
    from the baseline (a candidate without depth of field) by more than 5% (smoothed);
  - fine@dof: the RMSE of the tone-mapped error minus its local mean (about 3 px): the fine-scale
    part (tap patterns, dotted bokeh, edge steps);
  - energy@dof: mean candidate luminance over the reference's, over the same pixels (1 = the
    defocus moved light without gaining or losing it).
  - with --region X,Y,W,H (e.g. DOF-lab's highlight grid): energy@region (total luminance over
    the reference's) and tmRMSE@region.
Lower is better except energy (1 is best). Standard library plus numpy.

usage:
  python tools/m9c/Evaluate-DepthOfField.py --reference REF --baseline BASE --candidates A,B,...
      [--fixtures MB-strafe,...] [--root out/m9/captures] [--out FILE.json]
      [--region X,Y,W,H] [--png DIR [--crop X,Y,W,H]]
"""
import argparse
import glob
import json
import os
import struct
import sys
import zlib

import numpy as np

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
LUMA = np.array([0.2722, 0.6741, 0.0537], dtype=np.float32)   # fixed weights (the AP1 Y row)


def read_pfm(path):
    with open(path, 'rb') as stream:
        stream.readline()
        width, height = map(int, stream.readline().split())
        scale = float(stream.readline())
        data = np.frombuffer(stream.read(), dtype='<f4' if scale < 0 else '>f4')
    return data.reshape(height, width, 3)[::-1].copy()


def find(root, label, fixture, reference=False):
    pattern = (f'{root}/{label}/{fixture}/reference/*.pfm' if reference else
               f'{root}/{label}/{fixture}/*/*.pfm')
    matches = sorted(glob.glob(pattern))
    return read_pfm(matches[0]) if matches else None


def tone(image):
    x = image * 8.0
    return np.clip((x / (1.0 + x)) ** (1.0 / 2.2), 0.0, 1.0).astype(np.float32)


def box(image, radius):
    """Mean over a (2r+1)^2 window, edges clamped (cumulative sums, separable)."""
    out = image.astype(np.float32)
    for axis in (0, 1):
        moved = np.moveaxis(out, axis, 0)
        n = moved.shape[0]
        sums = np.cumsum(np.concatenate([np.zeros((1,) + moved.shape[1:], np.float32), moved]), 0)
        low = np.clip(np.arange(n) - radius, 0, n)
        high = np.clip(np.arange(n) + radius + 1, 0, n)
        moved = (sums[high] - sums[low]) / (high - low).reshape((-1,) + (1,) * (moved.ndim - 1))
        out = np.moveaxis(moved, 0, axis)
    return out


def smooth(image, radius):   # three box passes, about Gaussian
    for _ in range(3):
        image = box(image, radius)
    return image


def score(candidate, reference, mask, region=None):
    lc, lr = candidate @ LUMA, reference @ LUMA
    relative = np.abs(lc - lr) / (lr + 0.01)
    error = (tone(candidate) - tone(reference)).mean(axis=2)
    fine = error - smooth(error, 3)
    extra = {}
    if region:
        x, y, w, h = region
        extra = {'energyRegion': float(lc[y:y + h, x:x + w].sum() /
                                       max(lr[y:y + h, x:x + w].sum(), 1e-9)),
                 'tmRMSEregion': float(np.sqrt((error[y:y + h, x:x + w] ** 2).mean()))}
    return extra | {
        'meanRel': float(relative.mean()),
        'p99': float(np.percentile(relative, 99)),
        'tmRMSE': float(np.sqrt((error ** 2).mean())),
        'tmRMSEdof': float(np.sqrt((error[mask] ** 2).mean())),
        'fineDof': float(np.sqrt((fine[mask] ** 2).mean())),
        'energyDof': float(lc[mask].mean() / max(lr[mask].mean(), 1e-9)),
    }


def write_png(path, image):
    """8-bit RGB PNG of a tone-mapped image (top row first)."""
    rgb = (np.clip(image, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)
    height, width = rgb.shape[:2]
    raw = b''.join(b'\x00' + rgb[y].tobytes() for y in range(height))

    def chunk(kind, data):
        return (struct.pack('>I', len(data)) + kind + data +
                struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff))
    with open(path, 'wb') as stream:
        stream.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height,
                     8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--reference', required=True)
    parser.add_argument('--baseline', required=True)
    parser.add_argument('--candidates', default='')
    parser.add_argument('--fixtures', default='MB-strafe')
    parser.add_argument('--root', default=os.path.join(ROOT, 'out', 'm9', 'captures'))
    parser.add_argument('--out')
    parser.add_argument('--region', help='X,Y,W,H scored for energy and error on its own')
    parser.add_argument('--png', help='write tone-mapped PNGs (reference, baseline, candidates) here')
    parser.add_argument('--crop', help='X,Y,W,H of the PNGs (default: the whole frame)')
    args = parser.parse_args()
    candidates = [c for c in args.candidates.split(',') if c]
    region = tuple(map(int, args.region.split(','))) if args.region else None
    results = {}
    for fixture in [f for f in args.fixtures.split(',') if f]:
        reference = find(args.root, args.reference, fixture, reference=True)
        baseline = find(args.root, args.baseline, fixture)
        if reference is None or baseline is None:
            print(f'== {fixture}: missing reference or baseline, skipped')
            continue
        lr = reference @ LUMA
        mask = smooth(np.abs(lr - baseline @ LUMA) / (lr + 0.01), 2) > 0.05
        print(f'== {fixture}  (defocus-relevant area {100.0 * mask.mean():.1f}%)')
        print(f'  {"candidate":24} {"meanRel":>8} {"p99":>6} {"tmRMSE":>7} {"tmRMSE@dof":>10} '
              f'{"fine@dof":>8} {"energy@dof":>10}')
        images = {'reference': reference}
        for label in [args.baseline] + candidates:
            image = find(args.root, label, fixture)
            if image is None:
                print(f'  {label:24} missing')
                continue
            images[label] = image
            s = score(image, reference, mask, region)
            results.setdefault(fixture, {})[label] = s
            tail = (f'  region: energy {s["energyRegion"]:.4f} tmRMSE {s["tmRMSEregion"]:.4f}'
                    if region else '')
            print(f'  {label:24} {s["meanRel"]:8.4f} {s["p99"]:6.3f} {s["tmRMSE"]:7.4f} '
                  f'{s["tmRMSEdof"]:10.4f} {s["fineDof"]:8.4f} {s["energyDof"]:10.4f}{tail}')
        if args.png:
            os.makedirs(args.png, exist_ok=True)
            for label, image in images.items():
                if args.crop:
                    x, y, w, h = map(int, args.crop.split(','))
                    image = image[y:y + h, x:x + w]
                write_png(os.path.join(args.png, f'{fixture}__{label}.png'), tone(image))
    if args.out:
        with open(args.out, 'w', encoding='utf-8') as stream:
            json.dump({'reference': args.reference, 'baseline': args.baseline, 'results': results},
                      stream, indent=1)
    return 0


if __name__ == '__main__':
    sys.exit(main())
