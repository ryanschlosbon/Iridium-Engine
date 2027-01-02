#!/usr/bin/env python3
"""M7.8 shadow evaluation: scores candidate captures against the light-area
ground truth of tools/m78/Run-ShadowGroundTruth.ps1. Harness tooling only.

For each fixture, with luminance tone-mapped as L / (1 + L):
  - rmse: root mean square error against the reference over the whole image;
  - rmse@diff: the same over the pixels where the candidates differ from each other
    by more than 0.01 (the shadow pixels the comparison is about; with one candidate,
    where it differs from the reference by more than 0.01);
  - mean: mean tone-mapped luminance (an energy check against the reference).
The reference is anti-aliased by its jitter phases and the candidates are captured
with anti-aliasing off, so geometric edges add the same error to every candidate.

  python tools/m78/Evaluate-Shadows.py --reference sh-ref --candidates sh-conv,sh-virt \
      --fixtures TF-static,TF-thin [--png out/m9/captures/sh-review.png]
"""
import argparse
import glob
import sys

import numpy as np

LUMA = np.array([0.2126, 0.7152, 0.0722])


def read_pfm(path):
    with open(path, 'rb') as handle:
        kind = handle.readline().strip()
        width, height = map(int, handle.readline().split())
        scale = float(handle.readline())
        channels = 3 if kind == b'PF' else 1
        data = np.frombuffer(handle.read(width * height * channels * 4),
                             dtype='<f4' if scale < 0 else '>f4')
    return data.reshape(height, width, channels)[::-1].astype(np.float64)


def find(root, label, fixture):
    paths = [p for p in glob.glob(f'{root}/{label}/{fixture}/**/*.pfm', recursive=True)
             if 'frames' not in p.replace('\\', '/').split('/')]
    return paths[0] if paths else None


def tone(image):
    return image / (1.0 + image)


def rmse(error, mask=None):
    values = error if mask is None else error[mask]
    return float(np.sqrt((values ** 2).mean())) if values.size else float('nan')


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--root', default='out/m9/captures')
    parser.add_argument('--reference', required=True)
    parser.add_argument('--candidates', required=True, help='comma-separated labels')
    parser.add_argument('--fixtures', required=True, help='comma-separated fixture keys')
    parser.add_argument('--png', help='write reference and candidate crops here')
    args = parser.parse_args()
    candidates = [c for c in args.candidates.split(',') if c]
    rows = []
    for fixture in [f for f in args.fixtures.split(',') if f]:
        reference_path = find(args.root, args.reference, fixture)
        paths = [find(args.root, label, fixture) for label in candidates]
        if reference_path is None or any(p is None for p in paths):
            print(f'== {fixture}: missing reference or candidate, skipped')
            continue
        reference = read_pfm(reference_path)
        images = [read_pfm(p) for p in paths]
        reference_luma = tone(reference @ LUMA)
        lumas = [tone(image @ LUMA) for image in images]
        if len(lumas) > 1:
            mask = np.zeros(reference_luma.shape, dtype=bool)
            for luma in lumas[1:]:
                mask |= np.abs(luma - lumas[0]) > 0.01
        else:
            mask = np.abs(lumas[0] - reference_luma) > 0.01
        print(f'== {fixture}: reference mean {reference_luma.mean():.4f}, '
              f'{int(mask.sum())} pixels in the comparison')
        for label, luma in zip(candidates, lumas):
            error = luma - reference_luma
            print(f'   {label:24s} rmse {rmse(error):.5f}  rmse@diff {rmse(error, mask):.5f}  '
                  f'mean {luma.mean():.4f}')
        rows.append((fixture, reference, images, mask))
    if args.png and rows:
        from PIL import Image
        tile_width, tile_height = 640, 360
        sheet = Image.new('RGB', (tile_width * (1 + len(candidates)), tile_height * len(rows)))
        for row, (fixture, reference, images, mask) in enumerate(rows):
            ys, xs = np.nonzero(mask)
            centre_y = int(np.median(ys)) if len(ys) else reference.shape[0] // 2
            centre_x = int(np.median(xs)) if len(xs) else reference.shape[1] // 2
            top = max(0, min(reference.shape[0] - tile_height, centre_y - tile_height // 2))
            left = max(0, min(reference.shape[1] - tile_width, centre_x - tile_width // 2))
            for column, image in enumerate([reference] + images):
                crop = np.clip(tone(image[top:top + tile_height, left:left + tile_width]), 0, 1)
                sheet.paste(Image.fromarray((crop ** (1 / 2.2) * 255).astype(np.uint8)),
                            (tile_width * column, tile_height * row))
        sheet.save(args.png)
        print(f'wrote {args.png} (columns: reference, {", ".join(candidates)})')
    return 0


if __name__ == '__main__':
    sys.exit(main())
