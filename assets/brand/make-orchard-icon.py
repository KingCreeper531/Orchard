"""Draw the Orchard app icon: an apple orchard (trees with red fruit on a green
hill under a sky) inside a macOS-style rounded-square tile. Original artwork,
no Apple logo shapes. Writes PNGs at several sizes and a multi-size .ico."""
import math, os, sys
from PIL import Image, ImageDraw, ImageFilter

out_dir = sys.argv[1]
S = 2048                      # supersampled canvas (final 1024)
k = S / 1024


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(len(a)))


def vgrad(w, h, top, bottom):
    g = Image.new("RGBA", (w, h))
    d = ImageDraw.Draw(g)
    for y in range(h):
        d.line([(0, y), (w, y)], fill=lerp(top, bottom, y / max(1, h - 1)))
    return g


def squircle_mask(size, box, n=5.0):
    """Superellipse mask like the macOS icon shape."""
    m = Image.new("L", (size, size), 0)
    x0, y0, x1, y1 = box
    cx, cy, a, b = (x0 + x1) / 2, (y0 + y1) / 2, (x1 - x0) / 2, (y1 - y0) / 2
    pts = []
    for i in range(720):
        t = 2 * math.pi * i / 720
        c, s = math.cos(t), math.sin(t)
        pts.append((cx + a * math.copysign(abs(c) ** (2 / n), c),
                    cy + b * math.copysign(abs(s) ** (2 / n), s)))
    ImageDraw.Draw(m).polygon(pts, fill=255)
    return m


# Tile occupies the standard 824/1024 grid with room for a shadow.
pad = 100 * k
box = (pad, pad, S - pad, S - pad)
tile_w = int(S - 2 * pad)
mask = squircle_mask(S, box)

art = Image.new("RGBA", (S, S), (0, 0, 0, 0))
# Sky
art.alpha_composite(vgrad(S, S, (120, 196, 255, 255), (214, 238, 255, 255)))
d = ImageDraw.Draw(art)

# Sun glow
sun = Image.new("RGBA", (S, S), (0, 0, 0, 0))
ImageDraw.Draw(sun).ellipse([680 * k, 150 * k, 800 * k, 270 * k], fill=(255, 236, 160, 255))
art.alpha_composite(sun.filter(ImageFilter.GaussianBlur(6 * k)))


def hill(y_top, color_top, color_bottom, bulge):
    layer = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    m = Image.new("L", (S, S), 0)
    pts = [(0, S)]
    for i in range(0, 101):
        x = S * i / 100
        y = y_top - bulge * math.sin(math.pi * i / 100)
        pts.append((x, y))
    pts.append((S, S))
    ImageDraw.Draw(m).polygon(pts, fill=255)
    g = vgrad(S, S, color_top, color_bottom)
    layer.paste(g, (0, 0), m)
    return layer


# Far hill, then near hill
art.alpha_composite(hill(640 * k, (126, 196, 96, 255), (88, 160, 70, 255), 50 * k))


def tree(cx, base_y, scale, apples, shade=1.0):
    layer = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    ld = ImageDraw.Draw(layer, "RGBA")
    s = scale * k
    # trunk
    tw, th = 60 * s, 250 * s
    ld.rounded_rectangle([cx - tw / 2, base_y - th, cx + tw / 2, base_y], radius=14 * s,
                         fill=lerp((120, 78, 46), (0, 0, 0), 1 - shade) + (255,))
    # two branches
    ld.line([(cx, base_y - 150 * s), (cx - 70 * s, base_y - 230 * s)], fill=(120, 78, 46, 255), width=int(22 * s))
    ld.line([(cx, base_y - 170 * s), (cx + 75 * s, base_y - 245 * s)], fill=(120, 78, 46, 255), width=int(22 * s))
    # canopy: overlapping circles, darker underneath, lighter on top
    dark = lerp((46, 128, 58), (0, 0, 0), 1 - shade)
    mid = lerp((64, 160, 70), (0, 0, 0), 1 - shade)
    light = lerp((104, 194, 92), (0, 0, 0), 1 - shade)
    cy = base_y - 360 * s
    blobs = [(-150, 30, 135), (150, 30, 135), (0, 60, 150), (-85, -80, 140), (90, -80, 140), (0, -150, 130)]
    for dx, dy, r in blobs:
        ld.ellipse([cx + (dx - r) * s, cy + (dy - r + 18) * s, cx + (dx + r) * s, cy + (dy + r + 18) * s], fill=dark + (255,))
    for dx, dy, r in blobs:
        ld.ellipse([cx + (dx - r) * s, cy + (dy - r) * s, cx + (dx + r) * s, cy + (dy + r) * s], fill=mid + (255,))
    hl = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    hd = ImageDraw.Draw(hl)
    for dx, dy, r in [(-60, -150, 70), (60, -110, 60), (-130, -40, 50)]:
        hd.ellipse([cx + (dx - r) * s, cy + (dy - r) * s, cx + (dx + r) * s, cy + (dy + r) * s], fill=light + (110,))
    layer.alpha_composite(hl.filter(ImageFilter.GaussianBlur(10 * s)))
    ld = ImageDraw.Draw(layer)
    # apples: plain round fruit with a highlight
    for dx, dy in apples:
        r = 38 * s
        x, y = cx + dx * s, cy + dy * s
        ld.ellipse([x - r, y - r, x + r, y + r], fill=(206, 32, 40, 255))
        ld.ellipse([x - r * 0.95, y - r * 0.95, x + r * 0.8, y + r * 0.8], fill=(232, 52, 52, 255))
        ld.ellipse([x - r * 0.55, y - r * 0.6, x - r * 0.1, y - r * 0.15], fill=(255, 196, 186, 255))
    return layer


# Back row (smaller, slightly muted), then the hero tree in front
art.alpha_composite(tree(285 * k, 650 * k, 0.42, [(-90, 20), (70, -60), (40, 60), (-20, -120)], shade=0.88))
art.alpha_composite(tree(740 * k, 650 * k, 0.42, [(-60, -40), (90, 30), (-110, 60), (20, -130)], shade=0.88))

art.alpha_composite(hill(770 * k, (110, 186, 82, 255), (62, 132, 52, 255), 60 * k))
# mowed rows on the near hill
rows = Image.new("RGBA", (S, S), (0, 0, 0, 0))
rd = ImageDraw.Draw(rows)
for i in range(-6, 7):
    rd.line([(S / 2 + i * 30 * k, 760 * k), (S / 2 + i * 130 * k, S)], fill=(255, 255, 255, 22), width=int(14 * k))
art.alpha_composite(rows)

art.alpha_composite(tree(512 * k, 845 * k, 0.78,
                         [(-150, 40), (-40, -40), (95, 50), (150, -60), (-120, -150), (30, -200), (10, 110), (-190, -40)]))

# Top sheen like macOS icons
sheen = Image.new("RGBA", (S, S), (0, 0, 0, 0))
sheen.paste(vgrad(S, S // 2, (255, 255, 255, 50), (255, 255, 255, 0)), (0, 0))
art.alpha_composite(sheen)

# Clip to the squircle
tile = Image.new("RGBA", (S, S), (0, 0, 0, 0))
tile.paste(art, (0, 0), mask)

# Thin inner edge
edge = Image.new("RGBA", (S, S), (0, 0, 0, 0))
inner = squircle_mask(S, (box[0] + 3 * k, box[1] + 3 * k, box[2] - 3 * k, box[3] - 3 * k))
ring = Image.new("L", (S, S), 0)
ring.paste(mask)
ring.paste(0, (0, 0), inner)
edge.paste((0, 0, 0, 40), (0, 0), ring)
tile.alpha_composite(edge)

# Drop shadow
shadow = Image.new("RGBA", (S, S), (0, 0, 0, 0))
sm = squircle_mask(S, (box[0], box[1] + 24 * k, box[2], box[3] + 24 * k))
shadow.paste((0, 0, 0, 90), (0, 0), sm)
shadow = shadow.filter(ImageFilter.GaussianBlur(28 * k))
final = Image.alpha_composite(shadow, tile).resize((1024, 1024), Image.LANCZOS)

os.makedirs(out_dir, exist_ok=True)
for n in (16, 24, 32, 48, 64, 128, 256, 512, 1024):
    final.resize((n, n), Image.LANCZOS).save(os.path.join(out_dir, f"orchard-{n}.png"))
final.save(os.path.join(out_dir, "orchard.ico"), sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
print("ok")
