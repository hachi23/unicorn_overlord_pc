# SPDX-License-Identifier: GPL-2.0-or-later
"""Compare matched castle patches. Displacements point from A to B."""
import argparse
import json
from pathlib import Path
from statistics import median

try:
    import numpy as np
except ImportError:
    np = None

SIZE = 40
BASE = [(1124, 282), (1172, 282), (1220, 282)]
MOTION = [(1070, 266), (1120, 266), (1170, 266)]
DRIFT = (-50, 50)
PAN = (-450, 50)  # Probe saw -192 during motion and about -350 after release.


def read(path):
    from PIL import Image

    with Image.open(path) as image:
        if image.size != (1280, 720):
            raise ValueError(f'{path}: expected 1280x720')
        return np.asarray(image.convert('L'), dtype=np.float32)


def patch(image, x, y):
    return image[y:y + SIZE, x:x + SIZE]


def sharpness(p):
    p = np.asarray(p, dtype=float)
    center = 2 * p[1:-1, 1:-1]
    xx = p[1:-1, :-2] + p[1:-1, 2:] - center
    yy = p[:-2, 1:-1] + p[2:, 1:-1] - center
    return {name: float(np.sqrt(np.mean(d * d))) for name, d in
            [('laplacian', xx + yy), ('horizontal', xx), ('vertical', yy)]}


def sums(a):
    integral = np.pad(a.cumsum(0).cumsum(1), ((1, 0), (1, 0)))
    n = SIZE
    return (integral[n:, n:] - integral[:-n, n:]
            - integral[n:, :-n] + integral[:-n, :-n])


def match(a, b, x, y, bounds):
    p = patch(a, x, y).astype(float)
    p -= p.mean()
    left, top = max(0, x + bounds[0]), max(0, y - 50)
    region = b[top:y + 50 + SIZE, left:x + bounds[1] + SIZE].astype(float)
    # Circular correlation is exact on valid windows. Avoid a 4-D patch array.
    spectrum = np.fft.rfft2(region) * np.fft.rfft2(p, region.shape, axes=(0, 1)).conj()
    energy = sums(region * region) - sums(region) ** 2 / p.size
    norm = np.sqrt(np.maximum(energy, 0) * (p * p).sum())
    dot = np.fft.irfft2(spectrum, region.shape, axes=(0, 1))
    scores = np.full_like(norm, -np.inf)
    np.divide(dot[:norm.shape[0], :norm.shape[1]], norm, out=scores, where=norm > 0)
    if not np.isfinite(scores).any():
        return None
    i, j = map(int, np.unravel_index(scores.argmax(), scores.shape))
    peak = float(scores[i, j])
    scores[max(0, i-5):i+6, max(0, j-5):j+6] = -np.inf
    return left + j - x, top + i - y, peak, peak - max(-1., float(scores.max()))


def distance(a, b):
    return max(abs(a[k] - b[k]) for k in ('dx', 'dy'))


def compare(a, b, kind):
    pan = kind == 'pan'
    bounds = PAN if pan else DRIFT
    rows = []
    for x, y in MOTION if kind == 'moving' else BASE:
        row = dict(x=x, y=y, accepted=False)
        rows.append(row)
        hit = match(a, b, x, y, bounds)
        if hit is None:
            row['reason'] = 'flat'
            continue
        dx, dy, score, margin = hit
        row.update(dx=dx, dy=dy, ncc=score, margin=margin)
        back = match(b, a, x + dx, y + dy, (-bounds[1], -bounds[0]))
        error = max(abs(dx + back[0]), abs(dy + back[1])) if back else None
        row['reverse_error'] = error
        if score < (0.60 if pan else 0.90):
            row['reason'] = 'low_ncc'
        elif margin < 0.05:
            row['reason'] = 'ambiguous'
        elif error is None or error > 2:
            row['reason'] = 'reverse'
        elif kind == 'stationary' and (score <= .98 or max(abs(dx), abs(dy)) > 1):
            row['reason'] = 'control'

    candidates = [r for r in rows if 'reason' not in r]
    # Require a unique agreeing pair or unanimous agreement.
    pairs = [(r, s) for i, r in enumerate(candidates)
             for s in candidates[:i] if distance(r, s) <= 2]
    good = candidates if len(pairs) == 3 else list(pairs[0]) if len(pairs) == 1 else []
    for r in candidates:
        if r not in good:
            r['reason'] = 'inconsistent'
            continue
        r['accepted'] = True
        if not pan:
            x, y = r['x'], r['y']
            r['a'] = sharpness(patch(a, x, y))
            r['b'] = sharpness(patch(b, x + r['dx'], y + r['dy']))
    result = dict(patches=rows, accepted=len(good))
    for k in ('dx', 'dy'):
        result[k] = median(r[k] for r in good) if good else None
    if pan:
        result['confirmed'] = bool(good) and result['dx'] < -50
    else:
        ratios = [r['b']['laplacian'] / r['a']['laplacian']
                  for r in good if r['a']['laplacian']]
        result['median_ratio_b_over_a'] = median(ratios) if ratios else None
    return result


def analyze(dir_a, dir_b):
    (a, am), (b, bm) = [[read(Path(d) / name) for name in ('base.png', 'motion.png')]
                        for d in (dir_a, dir_b)]
    result = dict(stationary=compare(a, b, 'stationary'), moving=compare(am, bm, 'moving'),
                pan_a=compare(a, am, 'pan'), pan_b=compare(b, bm, 'pan'))
    result['comparable'] = bool(result['stationary']['accepted'] and result['moving']['accepted']
                                and result['pan_a']['confirmed'] and result['pan_b']['confirmed'])
    if not result['comparable']:
        result['moving']['median_ratio_b_over_a'] = None
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dir_a')
    parser.add_argument('dir_b')
    args = parser.parse_args()
    if np is None:
        parser.error('pan analysis requires NumPy')
    try:
        print(json.dumps(analyze(args.dir_a, args.dir_b), allow_nan=False, indent=2))
    except (OSError, ValueError, ImportError) as exc:
        parser.error(str(exc))
