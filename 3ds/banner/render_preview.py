#!/usr/bin/env python3
"""Tiny software rasteriser to preview banner.glb from the HOME Menu camera.

    python render_preview.py banner.glb banner-camera.gltf preview.png
           [--yaw DEG] [--stereo] [--scale N] [--bg dark]

Z-buffer, perspective-correct nearest-neighbour texturing, back-face culling
(counter-clockwise = front, like the console) and one directional light along
the view axis with no ambient term, which is what pycgfx sets up.
Handles exactly what make_banner_model.py writes: one node, one primitive,
float POSITION/NORMAL/TEXCOORD_0, 16-bit indices, an embedded PNG.
Only the standard library and Pillow are needed.
"""

import argparse
import io
import json
import math
import struct

from PIL import Image


def load_glb(path):
    data = open(path, "rb").read()
    magic, _, _ = struct.unpack_from("<4sII", data, 0)
    assert magic == b"glTF"
    json_len = struct.unpack_from("<I", data, 12)[0]
    doc = json.loads(data[20:20 + json_len])
    blob = data[20 + json_len + 8:]

    def view(i):
        bv = doc["bufferViews"][i]
        return blob[bv["byteOffset"]:bv["byteOffset"] + bv["byteLength"]]

    def accessor(i, fmt, width):
        acc = doc["accessors"][i]
        raw = view(acc["bufferView"])
        flat = struct.unpack_from("<%d%s" % (acc["count"] * width, fmt), raw, 0)
        return [flat[k:k + width] for k in range(0, len(flat), width)] if width > 1 else list(flat)

    prim = doc["meshes"][0]["primitives"][0]
    attrs = prim["attributes"]
    image = doc["images"][doc["textures"][0]["source"]]
    return {
        "pos": accessor(attrs["POSITION"], "f", 3),
        "nrm": accessor(attrs["NORMAL"], "f", 3),
        "uv": accessor(attrs["TEXCOORD_0"], "f", 2),
        "idx": accessor(prim["indices"], "H", 1),
        "tex": Image.open(io.BytesIO(view(image["bufferView"]))).convert("RGB"),
    }


def load_camera(path):
    doc = json.load(open(path))
    cam = doc["cameras"][0]["perspective"]
    node = next(n for n in doc["nodes"] if "camera" in n)
    return node["translation"], cam["yfov"], cam["aspectRatio"]


def render(model, cam_pos, yfov, aspect, width, height, yaw_deg=0.0, eye=0.0, dark=False):
    tex = model["tex"]
    tw, th = tex.size
    texels = tex.load()
    f = 1.0 / math.tan(yfov / 2)
    cy, sy = math.cos(math.radians(yaw_deg)), math.sin(math.radians(yaw_deg))
    dist = cam_pos[2]

    # backdrop: soft vertical gradient
    img = Image.new("RGB", (width, height))
    out = img.load()
    for y in range(height):
        t = y / (height - 1)
        c = (int(40 - 20 * t), int(44 - 20 * t), int(60 - 24 * t)) if dark else \
            (int(236 - 30 * t), int(240 - 26 * t), int(246 - 18 * t))
        for x in range(width):
            out[x, y] = c
    zbuf = [[1e30] * width for _ in range(height)]

    verts = []
    for p, n in zip(model["pos"], model["nrm"]):
        # optional turn of the model about the Y axis (what a sway would do)
        x, z = cy * p[0] + sy * p[2], -sy * p[0] + cy * p[2]
        nx, nz = cy * n[0] + sy * n[2], -sy * n[0] + cy * n[2]
        vx, vy, vz = x - cam_pos[0] - eye, p[1] - cam_pos[1], z - cam_pos[2]
        w = -vz
        ndc_x = f / aspect * vx / w + (f / aspect * eye / dist)   # zero parallax at z=0
        ndc_y = f * vy / w
        verts.append(((ndc_x * 0.5 + 0.5) * width, (0.5 - ndc_y * 0.5) * height, w,
                      max(0.0, nz), ndc_x, ndc_y))

    idx, uv = model["idx"], model["uv"]
    for t in range(0, len(idx), 3):
        a, b, c = idx[t], idx[t + 1], idx[t + 2]
        (x0, y0, w0, l0, *_), (x1, y1, w1, l1, *_), (x2, y2, w2, l2, *_) = \
            verts[a], verts[b], verts[c]
        area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)
        if area >= 0:          # screen y points down, so CCW front faces are negative
            continue
        min_x, max_x = max(0, int(min(x0, x1, x2))), min(width - 1, int(max(x0, x1, x2)) + 1)
        min_y, max_y = max(0, int(min(y0, y1, y2))), min(height - 1, int(max(y0, y1, y2)) + 1)
        (ua, va), (ub, vb), (uc, vc) = uv[a], uv[b], uv[c]
        for py in range(min_y, max_y + 1):
            sy_ = py + 0.5
            row = zbuf[py]
            for px in range(min_x, max_x + 1):
                sx_ = px + 0.5
                e0 = ((x1 - sx_) * (y2 - sy_) - (x2 - sx_) * (y1 - sy_)) / area
                e1 = ((x2 - sx_) * (y0 - sy_) - (x0 - sx_) * (y2 - sy_)) / area
                e2 = 1.0 - e0 - e1
                if e0 < 0 or e1 < 0 or e2 < 0:
                    continue
                q0, q1, q2 = e0 / w0, e1 / w1, e2 / w2
                inv = q0 + q1 + q2
                depth = 1.0 / inv
                if depth >= row[px]:
                    continue
                row[px] = depth
                u = (q0 * ua + q1 * ub + q2 * uc) * depth
                v = (q0 * va + q1 * vb + q2 * vc) * depth
                r, g, bl = texels[min(tw - 1, max(0, int(u * tw))),
                                  min(th - 1, max(0, int(v * th)))]
                light = (q0 * l0 + q1 * l1 + q2 * l2) * depth
                out[px, py] = (int(r * light), int(g * light), int(bl * light))

    xs = [v[4] for v in verts]
    ys = [v[5] for v in verts]
    return img, (min(xs), max(xs), min(ys), max(ys))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("glb")
    ap.add_argument("camera")
    ap.add_argument("out")
    ap.add_argument("--yaw", type=float, default=0.0, help="turn the model about Y")
    ap.add_argument("--stereo", action="store_true", help="left | right eye side by side")
    ap.add_argument("--scale", type=int, default=2, help="1 = 400x240 (3DS top screen)")
    ap.add_argument("--bg", choices=["light", "dark"], default="light")
    args = ap.parse_args()

    model = load_glb(args.glb)
    cam_pos, yfov, aspect = load_camera(args.camera)
    w, h = 400 * args.scale, 240 * args.scale
    dark = args.bg == "dark"
    if args.stereo:
        left, _ = render(model, cam_pos, yfov, aspect, w, h, args.yaw, -0.9, dark)
        right, _ = render(model, cam_pos, yfov, aspect, w, h, args.yaw, 0.9, dark)
        img = Image.new("RGB", (w * 2 + 8, h), (0, 0, 0))
        img.paste(left, (0, 0))
        img.paste(right, (w + 8, 0))
    else:
        img, (x0, x1, y0, y1) = render(model, cam_pos, yfov, aspect, w, h, args.yaw, 0.0, dark)
        print("screen coverage (NDC, -1..1): x %.2f..%.2f  y %.2f..%.2f" % (x0, x1, y0, y1))
    img.save(args.out)
    print("wrote", args.out, img.size)


if __name__ == "__main__":
    main()
