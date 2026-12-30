"""Builds a folder of labelled comparison images from four M8 dense capture sets
(indexed, virtualized, and each with triangles coloured), for review by eye without
running the engine.

    python tools/m8/Build-ReviewFolder.py <indexed> <virtualized> <tri indexed> <tri virtualized> [--out out/m8/review]

Per fixture it writes:
  NN_<fixture>__A_overview.png   the four full frames, half size, captioned
  NN_<fixture>__B_detail.png     a 1:1 crop where the two paths differ most:
                                 indexed, virtualized, difference x8
and a README.txt listing every fixture with what to look for and how much differs.
"""
import glob
import json
import os
import sys

import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageFont

ROOT = os.path.join('out', 'm8', 'captures')
ORDER = ['washington', 'mammoth', 'intel_sponza', 'khronos_sponza', 'intel_ivy', 'terrain',
         'sphere', 'thin']
LOOK = {
    'washington': 'A 16.9M-triangle scan. Silhouette, drapery folds and the face should match.',
    'mammoth': 'A 35.2M-triangle scan. Bone edges, ribs and tusks should match.',
    'intel_sponza': 'A full scene, 401 parts. Arches, column capitals, lamps, shadows.',
    'khronos_sponza': 'Alpha-masked plants and two-sided cloth. Leaf edges and banners.',
    'intel_ivy': 'Dense two-sided foliage. Leaf density and thin stems.',
    'terrain': 'Procedural terrain. Ridge lines against the sky and self-shadowing.',
    'sphere': 'Procedural bumpy sphere. Silhouette bumps and crease lines.',
    'thin': 'KNOWN WEAK POINT: grass-like blades. The virtualized image thins out with '
            'distance; judge how objectionable it is.',
}
VIEW = {
    'far': 'far view (the model is small on screen)',
    'mid': 'middle distance',
    'close': 'close-up',
    'strafe': 'camera moving sideways (tests the occlusion late pass)',
    'walk': 'camera walking through (tests the occlusion late pass)',
    'cut': 'first frame after a camera cut (no occlusion history)',
    'grid': '16 instances of one model',
    'transforms': 'scaled, squashed, mirrored, spinning and moving instances '
                  '(the dark one is the mirrored instance, wrong on both paths)',
    'nave': 'down the nave',
    'plants': 'close to a wall',
}


def font(size):
    for name in ('segoeui.ttf', 'arial.ttf'):
        path = os.path.join(os.environ.get('WINDIR', r'C:\Windows'), 'Fonts', name)
        if os.path.isfile(path):
            return ImageFont.truetype(path, size)
    return ImageFont.load_default()


def load(label, key):
    files = glob.glob(os.path.join(ROOT, label, key, 'final-sdr', '*.tga'))
    return Image.open(files[0]).convert('RGB') if files else None


def caption(image, text, size=30, fill=(255, 255, 255)):
    draw = ImageDraw.Draw(image)
    face = font(size)
    box = draw.textbbox((0, 0), text, font=face)
    draw.rectangle((0, 0, box[2] + 28, box[3] + 22), fill=(0, 0, 0))
    draw.text((14, 8), text, font=face, fill=fill)
    return image


def split(key):
    for asset in sorted(ORDER, key=len, reverse=True):
        if key.startswith(asset + '_'):
            return asset, key[len(asset) + 1:]
    return key, ''


def main():
    arguments = [a for a in sys.argv[1:] if not a.startswith('--')]
    out = sys.argv[sys.argv.index('--out') + 1] if '--out' in sys.argv else os.path.join('out', 'm8', 'review')
    if '--out' in sys.argv:
        arguments = [a for a in arguments if a != out]
    if len(arguments) != 4:
        sys.exit(__doc__)
    indexed_label, virtual_label, tri_indexed_label, tri_virtual_label = arguments
    os.makedirs(out, exist_ok=True)
    keys = [os.path.basename(os.path.dirname(p))
            for p in glob.glob(os.path.join(ROOT, virtual_label, '*', 'final-sdr'))]
    keys.sort(key=lambda k: (ORDER.index(split(k)[0]) if split(k)[0] in ORDER else 99,
                             ['far', 'mid', 'close'].index(split(k)[1])
                             if split(k)[1] in ('far', 'mid', 'close') else 9, k))
    stats = {}
    for label in (virtual_label,):
        path = os.path.join(ROOT, label, 'hashes.json')
        if os.path.isfile(path):
            stats = json.load(open(path, encoding='utf-8-sig'))
    lines = ['M8 gate 2 review: indexed (the comparator) against virtualized (cluster hierarchy',
             'through mesh shaders). Captured at 3840x2160, SDR, hidden window, no TAA.',
             '',
             'Each fixture has two images:',
             '  A_overview  the four full frames at half size: indexed, virtualized, and both with',
             '              every triangle coloured (triangle size shows the level of detail).',
             '              A single-part scan shows no colours on the indexed side: that path',
             '              draws it without the stage that colours triangles.',
             '  B_detail    a 1:1 pixel crop where the two differ most: indexed, virtualized, and',
             '              the difference multiplied by 8.',
             '',
             '"Differs" is the share of pixels off by more than 8 of 255 in any channel.',
             '']
    for number, key in enumerate(keys, 1):
        asset, view = split(key)
        indexed, virtual = load(indexed_label, key), load(virtual_label, key)
        if indexed is None or virtual is None:
            continue
        tri_indexed = load(tri_indexed_label, key) or Image.new('RGB', indexed.size)
        tri_virtual = load(tri_virtual_label, key) or Image.new('RGB', indexed.size)
        difference = ImageChops.difference(indexed, virtual)
        values = np.asarray(difference).max(axis=2)
        share = float((values > 8).mean()) * 100.0
        title = f'{number:02d}  {key}: {VIEW.get(view, view)}'
        look = LOOK.get(asset, '')

        width, height = indexed.size
        half = (width // 2, height // 2)
        band = 150
        sheet = Image.new('RGB', (width, height + band), (24, 24, 24))
        draw = ImageDraw.Draw(sheet)
        draw.text((24, 14), title, font=font(46), fill=(255, 255, 255))
        draw.text((24, 76), f'Look for: {look}   Differs: {share:.3f}% of pixels.',
                  font=font(30), fill=(210, 210, 210))
        panels = [(indexed, 'INDEXED (comparator)'), (virtual, 'VIRTUALIZED'),
                  (tri_indexed, 'INDEXED, triangles coloured'),
                  (tri_virtual, 'VIRTUALIZED, triangles coloured')]
        for index, (image, text) in enumerate(panels):
            panel = caption(image.resize(half, Image.LANCZOS), text)
            sheet.paste(panel, ((index % 2) * half[0], band + (index // 2) * half[1]))
        stem = f'{number:02d}_{key}'
        sheet.save(os.path.join(out, f'{stem}__A_overview.png'), optimize=False)

        # 1:1 crop centred on the densest block of differing pixels.
        crop = (1280, 1080)
        block = 40
        grid = (values > 8)[:height // block * block, :width // block * block]
        grid = grid.reshape(height // block, block, width // block, block).sum(axis=(1, 3))
        if grid.max() > 0:
            row, column = np.unravel_index(int(grid.argmax()), grid.shape)
            centre = (column * block + block // 2, row * block + block // 2)
        else:
            centre = (width // 2, height // 2)
        left = min(max(centre[0] - crop[0] // 2, 0), width - crop[0])
        top = min(max(centre[1] - crop[1] // 2, 0), height - crop[1])
        box = (left, top, left + crop[0], top + crop[1])
        detail = Image.new('RGB', (crop[0] * 3, crop[1] + band), (24, 24, 24))
        draw = ImageDraw.Draw(detail)
        draw.text((24, 14), title + '   (1:1 pixels)', font=font(46), fill=(255, 255, 255))
        draw.text((24, 76), f'Crop at x {left}..{left + crop[0]}, y {top}..{top + crop[1]}, '
                  f'where the two differ most.   Look for: {look}', font=font(30),
                  fill=(210, 210, 210))
        parts = [(indexed.crop(box), 'INDEXED (comparator)'), (virtual.crop(box), 'VIRTUALIZED'),
                 (difference.crop(box).point(lambda x: min(255, x * 8)), 'DIFFERENCE x8')]
        for index, (image, text) in enumerate(parts):
            detail.paste(caption(image, text), (index * crop[0], band))
        detail.save(os.path.join(out, f'{stem}__B_detail.png'), optimize=False)
        lines.append(f'{number:02d}  {key:24} differs {share:6.3f}%   {VIEW.get(view, view)}')
        lines.append(f'      {look}')
        print(lines[-2])
    with open(os.path.join(out, 'README.txt'), 'w', encoding='utf-8', newline='\r\n') as stream:
        stream.write('\n'.join(lines) + '\n')
    print(out)


if __name__ == '__main__':
    main()
