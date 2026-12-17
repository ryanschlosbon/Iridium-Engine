"""M9c C9 lens-effect evaluation (harness tooling only).

Checks the output-pass lens effects against their definitions, from final-sdr captures taken
with the identity operator (the 8-bit sRGB code of the exposed linear scene, clamped to 1;
decoded here):

  - vignette: the per-pixel ratio candidate / baseline against the stylistic formula
    exp2(-stops * r^falloff) and the natural one (cos^4 times the cat's-eye overlap, raised to
    the strength) over unclipped pixels;
  - chromatic aberration: the per-channel mean ratio over the frame (neutral colours stay
    neutral, energy is kept) and the colour difference it adds near edges;
  - grain: the log2 ratio's mean and standard deviation by luminance band against
    sigma / (1 + response * L / 0.18), its correlation between two frames (new grain per frame)
    and the repeatability of one frame.

Standard library plus numpy.

usage:
  python tools/m9c/Evaluate-LensEffects.py --root out/m9/captures --fixture DOF-lab
      --baseline LABEL [--stylistic LABEL:STOPS,FALLOFF,ROUNDNESS]
      [--natural LABEL:FNUMBER,STRENGTH,VFOV_DEG] [--chromatic LABEL]
      [--grain LABEL:INTENSITY,RESPONSE] [--grain-repeat LABEL] [--out FILE.json]
"""
import argparse
import glob
import json
import math
import sys

import numpy as np

LUMA = np.array([0.2126, 0.7152, 0.0722], dtype=np.float64)   # linear sRGB (Rec.709) Y


def read_pfm(path):
    with open(path, 'rb') as stream:
        stream.readline()
        width, height = map(int, stream.readline().split())
        scale = float(stream.readline())
        data = np.frombuffer(stream.read(), dtype='<f4' if scale < 0 else '>f4')
    return data.reshape(height, width, 3)[::-1].astype(np.float64)


def read_tga_linear(path):
    """A 32-bit uncompressed TGA (BGRA, the engine's capture layout) as linear RGB."""
    with open(path, 'rb') as stream:
        header = stream.read(18)
        id_length, image_type, depth = header[0], header[2], header[16]
        width = header[12] | (header[13] << 8)
        height = header[14] | (header[15] << 8)
        if image_type != 2 or depth != 32:
            sys.exit(f'unsupported TGA {path}')
        stream.read(id_length)
        data = np.frombuffer(stream.read(width * height * 4), dtype=np.uint8)
    image = data.reshape(height, width, 4)[..., [2, 1, 0]].astype(np.float64) / 255.0
    if not (header[17] & 0x20):   # bottom-up rows
        image = image[::-1]
    return np.where(image <= 0.04045, image / 12.92, ((image + 0.055) / 1.055) ** 2.4)


def frames(root, label, fixture):
    paths = sorted(glob.glob(f'{root}/{label}/{fixture}/*/*.tga')) or \
        sorted(glob.glob(f'{root}/{label}/{fixture}/*/*.pfm'))
    if not paths:
        sys.exit(f'no captures for {label}/{fixture}')
    return [read_tga_linear(p) if p.endswith('.tga') else read_pfm(p) for p in paths]


def ndc(shape):
    h, w = shape[:2]
    x = (np.arange(w) + 0.5) / w * 2.0 - 1.0
    y = (np.arange(h) + 0.5) / h * 2.0 - 1.0
    return np.meshgrid(x, y)


def circle_overlap(r, d):
    d = np.asarray(d, dtype=np.float64)
    out = np.ones_like(d)
    out[d >= 1.0 + r] = 0.0
    mid = (d > 1.0 - r) & (d < 1.0 + r)
    dm = d[mid]
    r2 = r * r
    a1 = r2 * np.arccos(np.clip((dm * dm + r2 - 1.0) / (2.0 * dm * r), -1.0, 1.0))
    a2 = np.arccos(np.clip((dm * dm + 1.0 - r2) / (2.0 * dm), -1.0, 1.0))
    k = 0.5 * np.sqrt(np.maximum((-dm + r + 1.0) * (dm + r - 1.0) * (dm - r + 1.0) * (dm + r + 1.0), 0.0))
    out[mid] = np.clip((a1 + a2 - k) / (math.pi * r2), 0.0, 1.0)
    return out


def ratio_check(base, cand, expected):
    valid = (base.min(axis=2) > 0.02) & (base.max(axis=2) < 0.8) & (cand.max(axis=2) < 0.99)
    ratio = (cand[valid] / base[valid]).mean(axis=1)
    err = np.abs(ratio - expected[valid])
    return {'pixels': int(valid.sum()), 'meanAbsError': float(err.mean()),
            'p99AbsError': float(np.percentile(err, 99)), 'maxAbsError': float(err.max()),
            'cornerExpected': float(expected[0, 0]), 'minExpected': float(expected.min())}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default='out/m9/captures')
    ap.add_argument('--fixture', default='DOF-lab')
    ap.add_argument('--baseline', required=True)
    ap.add_argument('--stylistic')
    ap.add_argument('--natural')
    ap.add_argument('--chromatic')
    ap.add_argument('--grain')
    ap.add_argument('--grain-repeat')
    ap.add_argument('--out')
    args = ap.parse_args()

    base_frames = frames(args.root, args.baseline, args.fixture)
    base = base_frames[0]
    h, w = base.shape[:2]
    x, y = ndc(base.shape)
    result = {'fixture': args.fixture, 'extent': [w, h]}

    if args.stylistic:
        label, values = args.stylistic.split(':')
        stops, falloff, roundness = map(float, values.split(','))
        weight = 1.0 + (w / h - 1.0) * roundness
        r = np.sqrt(((x * weight) ** 2 + y ** 2) / (weight * weight + 1.0))
        expected = np.exp2(-stops * r ** falloff)
        result['stylistic'] = ratio_check(base, frames(args.root, label, args.fixture)[0], expected)

    if args.natural:
        label, values = args.natural.split(':')
        fnumber, strength, vfov = map(float, values.split(','))
        tan_y = math.tan(math.radians(vfov) * 0.5)
        tan_x = tan_y * w / h
        tan = np.sqrt((x * tan_x) ** 2 + (y * tan_y) ** 2)
        cos2 = 1.0 / (1.0 + tan * tan)
        rho = min(max(1.4 / fnumber, 0.01), 1.0)
        natural = cos2 * cos2 * circle_overlap(rho, 0.6 * tan)
        expected = natural ** strength
        result['natural'] = ratio_check(base, frames(args.root, label, args.fixture)[0], expected)

    if args.chromatic:
        cand = frames(args.root, args.chromatic, args.fixture)[0]
        valid = (base.max(axis=2) < 0.99) & (cand.max(axis=2) < 0.99)
        means = cand[valid].mean(axis=0) / np.maximum(base[valid].mean(axis=0), 1e-9)
        # Colour difference added: |(R - B)| relative to luminance, frame mean, and at the centre.
        def chroma(img):
            return np.abs(img[..., 0] - img[..., 2]) / (img @ LUMA + 0.01)
        added = chroma(cand) - chroma(base)
        cy, cx = h // 2, w // 2
        centre = np.abs(cand[cy - 8:cy + 8, cx - 8:cx + 8] - base[cy - 8:cy + 8, cx - 8:cx + 8]).max()
        result['chromatic'] = {'channelMeanRatio': [float(v) for v in means],
                               'addedChromaMean': float(added[valid].mean()),
                               'addedChromaP99': float(np.percentile(added[valid], 99)),
                               'centreMaxAbsDifference': float(centre)}

    if args.grain:
        label, values = args.grain.split(':')
        intensity, response = map(float, values.split(','))
        cand_frames = frames(args.root, label, args.fixture)
        cand = cand_frames[0]
        yb = base @ LUMA
        yc = cand @ LUMA
        valid = (base.min(axis=2) > 0.005) & (cand.max(axis=2) < 0.99) & (base.max(axis=2) < 0.6)
        log_ratio = np.log2(np.maximum(yc, 1e-9) / np.maximum(yb, 1e-9))
        bands = []
        edges = [0.005, 0.02, 0.05, 0.1, 0.2, 0.4, 0.6]
        for lo, hi in zip(edges[:-1], edges[1:]):
            band = valid & (yb >= lo) & (yb < hi)
            if band.sum() < 2000:
                continue
            lum = float(yb[band].mean())
            sigma = 0.5 * intensity / (1.0 + response * lum / 0.18)
            bands.append({'luminance': [lo, hi], 'pixels': int(band.sum()),
                          'meanLog2': float(log_ratio[band].mean()),
                          'meanLinearRatio': float((yc[band] / yb[band]).mean()),
                          'stdLog2': float(log_ratio[band].std()), 'expectedStd': sigma})
        grain = {'bands': bands}
        if len(cand_frames) > 1 and len(base_frames) > 1:
            other = np.log2(np.maximum(cand_frames[1] @ LUMA, 1e-9) /
                            np.maximum(base_frames[1] @ LUMA, 1e-9))
            both = valid & np.isfinite(other)
            grain['frameCorrelation'] = float(np.corrcoef(log_ratio[both], other[both])[0, 1])
        if args.grain_repeat:
            repeat = frames(args.root, args.grain_repeat, args.fixture)[0]
            grain['repeatMaxAbsDifference'] = float(np.abs(repeat - cand).max())
        result['grain'] = grain

    text = json.dumps(result, indent=2)
    print(text)
    if args.out:
        with open(args.out, 'w', encoding='utf-8') as stream:
            stream.write(text + '\n')


if __name__ == '__main__':
    main()
