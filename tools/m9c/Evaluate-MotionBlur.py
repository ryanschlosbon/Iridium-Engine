"""M9c C7b motion-blur evaluation (harness tooling only).

Scores the captures of tools/m9c/Run-MotionBlurEvaluation.ps1: each candidate's frame (measured
frame 180, benchmark 300) of each fixture against the fixture's shutter-accumulation reference:
  - meanRel / p99: relative luminance error |L - Lref| / (Lref + 0.01), mean and 99th percentile;
  - tmRMSE: RMSE of a fixed tone map (x8 exposure, x/(1+x), 1/2.2) over the frame;
  - tmRMSE@motion: the same over the pixels where blur matters, i.e. where the reference
    differs from the baseline (an unblurred candidate, ideally TAA-resolved so aliasing is not
    counted) by more than 5% (smoothed);
  - fine@motion: the RMSE of the tone-mapped error minus its local mean (about 3 px): the
    fine-scale part (hatch, stripes, sampling noise).
Lower is better everywhere. Standard library plus numpy.

usage:
  python tools/m9c/Evaluate-MotionBlur.py --reference REF --baseline BASE --candidates A,B,...
      [--root out/m9/captures] [--out FILE.json]
"""
import argparse
import glob
import json
import os
import sys

import numpy as np

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
FIXTURES = ['TF-pan', 'TF-disocclude', 'TF-reactive', 'MB-car', 'MB-strafe']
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
               f'{root}/{label}/{fixture}/*/*mf180.pfm')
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


def score(candidate, reference, motion):
    lc, lr = candidate @ LUMA, reference @ LUMA
    relative = np.abs(lc - lr) / (lr + 0.01)
    error = (tone(candidate) - tone(reference)).mean(axis=2)
    fine = error - smooth(error, 3)
    return {
        'meanRel': float(relative.mean()),
        'p99': float(np.percentile(relative, 99)),
        'tmRMSE': float(np.sqrt((error ** 2).mean())),
        'tmRMSEmotion': float(np.sqrt((error[motion] ** 2).mean())),
        'fineMotion': float(np.sqrt((fine[motion] ** 2).mean())),
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--reference', required=True)
    parser.add_argument('--baseline', required=True)
    parser.add_argument('--candidates', required=True)
    parser.add_argument('--root', default=os.path.join(ROOT, 'out', 'm9', 'captures'))
    parser.add_argument('--out')
    args = parser.parse_args()
    candidates = [c for c in args.candidates.split(',') if c]
    results = {}
    for fixture in FIXTURES:
        reference = find(args.root, args.reference, fixture, reference=True)
        baseline = find(args.root, args.baseline, fixture)
        if reference is None or baseline is None:
            print(f'== {fixture}: missing reference or baseline, skipped')
            continue
        lr = reference @ LUMA
        motion = smooth(np.abs(lr - baseline @ LUMA) / (lr + 0.01), 2) > 0.05
        print(f'== {fixture}  (blur-relevant area {100.0 * motion.mean():.1f}%)')
        print(f'  {"candidate":24} {"meanRel":>8} {"p99":>6} {"tmRMSE":>7} {"tmRMSE@motion":>13} {"fine@motion":>11}')
        for label in [args.baseline] + candidates:
            image = find(args.root, label, fixture)
            if image is None:
                print(f'  {label:24} missing')
                continue
            s = score(image, reference, motion)
            results.setdefault(fixture, {})[label] = s
            print(f'  {label:24} {s["meanRel"]:8.4f} {s["p99"]:6.3f} {s["tmRMSE"]:7.4f} '
                  f'{s["tmRMSEmotion"]:13.4f} {s["fineMotion"]:11.4f}')
    if args.out:
        with open(args.out, 'w', encoding='utf-8') as stream:
            json.dump({'reference': args.reference, 'baseline': args.baseline, 'results': results},
                      stream, indent=1)
    return 0


if __name__ == '__main__':
    sys.exit(main())
