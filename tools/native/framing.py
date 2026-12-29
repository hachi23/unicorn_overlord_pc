# SPDX-License-Identifier: GPL-2.0-or-later
"""Measure the additional scenery outside a centered 16:9 frame."""


def center_box(width, height):
    """Return a Pillow crop box, ignoring up to two extra pixels of rounding."""
    w = min(width, round(height * 16 / 9))
    h = min(height, round(width * 9 / 16))
    if width - w <= 2 and height - h <= 2:
        return (0, 0, width, height)
    x, y = (width - w) // 2, (height - h) // 2
    return (x, y, x + w, y + h)


def _metrics(strip, dx, dy):
    from PIL import ImageChops, ImageStat

    # A repeated border can have high contrast along the edge. Measure
    # adjacent pixels across it, excluding the seam with the central frame.
    w, h = strip.size
    contrast = max(ImageStat.Stat(strip).stddev)
    change = 0.0

    def difference(dx, dy):
        return ImageChops.difference(strip.crop((dx, dy, w, h)),
                                     strip.crop((0, 0, w - dx, h - dy)))

    if w > dx and h > dy:
        change = max(ImageStat.Stat(difference(dx, dy)).mean)

    # Require two full repeats and exact agreement across the entire strip.
    depth = w if dx else h
    periodic = any(depth >= 2 * period and
                   difference(dx * period, dy * period).getbbox() is None
                   for period in (2, 3, 4))
    # Low cutoffs in 8-bit channel units keep dim, textured scenery eligible.
    return {'contrast': contrast, 'mean_change': change,
            'detailed': contrast >= 1.0 and change >= 0.1 and not periodic}


def extension_evidence(image):
    """Report each native RGB extension independently, before any resizing."""
    w, h = image.size
    left, top, right, bottom = center_box(w, h)
    if left:
        return {'left': _metrics(image.crop((0, 0, left, h)), 1, 0),
                'right': _metrics(image.crop((right, 0, w, h)), 1, 0)}
    if top:
        return {'top': _metrics(image.crop((0, 0, w, top)), 0, 1),
                'bottom': _metrics(image.crop((0, bottom, w, h)), 0, 1)}
    return {}
