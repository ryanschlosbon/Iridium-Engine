"""Compares two M8 dense capture sets (out/m8/captures/<label>) fixture by fixture and
writes a side-by-side sheet: baseline, candidate, difference x8.

    python tools/m8/Compare-DenseCaptures.py <baseline label> <candidate label> [--only sphere]
"""
import glob
import os
import sys

import numpy as np
from PIL import Image, ImageChops


def main():
    arguments = [a for a in sys.argv[1:] if not a.startswith('--')]
    only = sys.argv[sys.argv.index('--only') + 1] if '--only' in sys.argv else ''
    if '--only' in sys.argv:
        arguments = [a for a in arguments if a != only]
    if len(arguments) != 2:
        sys.exit(__doc__)
    baseline, candidate = arguments
    root = os.path.join('out', 'm8', 'captures')
    rows = []
    for directory in sorted(glob.glob(os.path.join(root, candidate, '*', 'final-sdr'))):
        key = os.path.basename(os.path.dirname(directory))
        if only and not key.startswith(only):
            continue
        a = glob.glob(os.path.join(root, baseline, key, 'final-sdr', '*.tga'))
        b = glob.glob(os.path.join(directory, '*.tga'))
        if not a or not b:
            continue
        first = Image.open(a[0]).convert('RGB')
        second = Image.open(b[0]).convert('RGB')
        difference = ImageChops.difference(first, second)
        values = np.asarray(difference).astype(np.int32)
        changed = int((values.sum(axis=2) > 0).sum())
        large = int((values.max(axis=2) > 8).sum())
        print(f'{key:22} max {values.max():3d}  mean {values.mean():7.4f}  '
              f'changed {changed / values.shape[0] / values.shape[1] * 100:6.2f}%  '
              f'over 8/255 {large / values.shape[0] / values.shape[1] * 100:6.3f}%')
        size = (640, 360)
        rows.append((first.resize(size, Image.LANCZOS), second.resize(size, Image.LANCZOS),
                     difference.resize(size, Image.LANCZOS).point(lambda x: min(255, x * 8))))
    if not rows:
        sys.exit('nothing to compare')
    sheet = Image.new('RGB', (640 * 3, 360 * len(rows)))
    for index, row in enumerate(rows):
        for column, image in enumerate(row):
            sheet.paste(image, (640 * column, 360 * index))
    output = os.path.join(root, candidate, f'compare-vs-{baseline}.png')
    sheet.save(output)
    print(output)


if __name__ == '__main__':
    main()
