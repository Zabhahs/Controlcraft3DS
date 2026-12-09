#!/usr/bin/env python3
"""Procedural 3D HOME Menu banner model for "Controlcraft 3DS".

Builds a blocky scene: a grass block, a game controller rising out of a dark
hole in its top face, and a Wi-Fi symbol (dot + three arcs) floating above.

Output: a single binary glTF (.glb) with ONE node, ONE mesh, ONE primitive,
ONE material and ONE embedded 64x64 PNG texture atlas, ready for pycgfx.
All textures are drawn here, pixel by pixel; no third-party art is used.

Usage:
    python make_banner_model.py [out.glb] [--atlas atlas.png] [--animate]

Only the standard library and Pillow are needed.

Units follow the HOME Menu banner camera (pycgfx banner-camera.gltf):
camera at (0, 1, 44.786) looking down -Z, vertical FOV 30 degrees, 5:3.
At z = 0 that shows roughly x in [-20, 20] and y in [-11, 13].
"""

import argparse
import io
import json
import math
import random
import struct

from PIL import Image

# --------------------------------------------------------------------------
# Tunables
# --------------------------------------------------------------------------
VIEW_YAW_DEG = -30.0     # turn of the whole model about Y (shows a side face)
VIEW_PITCH_DEG = 24.0    # tip of the whole model toward the camera (shows top)
FIT_HEIGHT = 17.8        # height of the finished model in banner units
FIT_CENTER = (0.0, 1.0, 0.0)  # where the centre of its bounding box goes

# The HOME Menu lights banners with a single light along the view axis and
# pycgfx materials have no ambient term, so faces turned away from the camera
# would go nearly black.  Instead of the true face normal we store a
# "shading normal" whose Z component equals the brightness we want, computed
# from a virtual sun.  The normal stays unit length and keeps its screen-space
# lean, so it is perfectly ordinary vertex data.
SUN_DIR = (-0.30, 0.60, 0.74)
AMBIENT = 0.45

ATLAS_SIZE = 64


# --------------------------------------------------------------------------
# Small vector helpers
# --------------------------------------------------------------------------
def v_add(a, b): return (a[0] + b[0], a[1] + b[1], a[2] + b[2])
def v_sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def v_mul(a, s): return (a[0] * s, a[1] * s, a[2] * s)
def v_dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def v_cross(a, b):
    return (a[1] * b[2] - a[2] * b[1],
            a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0])


def v_norm(a):
    length = math.sqrt(v_dot(a, a))
    return (a[0] / length, a[1] / length, a[2] / length)


def m_apply(m, v):
    return (v_dot(m[0], v), v_dot(m[1], v), v_dot(m[2], v))


def m_mul(a, b):
    cols = [(b[0][i], b[1][i], b[2][i]) for i in range(3)]
    return tuple(tuple(v_dot(row, c) for c in cols) for row in a)


def rot_x(deg):
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg))
    return ((1, 0, 0), (0, c, -s), (0, s, c))


def rot_y(deg):
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg))
    return ((c, 0, s), (0, 1, 0), (-s, 0, c))


def rot_z(deg):
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg))
    return ((c, -s, 0), (s, c, 0), (0, 0, 1))


IDENTITY = ((1, 0, 0), (0, 1, 0), (0, 0, 1))


# --------------------------------------------------------------------------
# Texture atlas (64x64, drawn procedurally)
# --------------------------------------------------------------------------
# pycgfx stores textures as RGBA4444, so every colour channel is snapped to a
# multiple of 17 here; the PNG is then exactly what the console will show.
def q(c):
    return tuple(int(round(v / 17.0)) * 17 for v in c)


# name -> (x0, y0, x1, y1) in texels
CELLS = {
    "grass":     (0, 0, 16, 16),
    "side":      (16, 0, 32, 16),
    "dirt":      (32, 0, 48, 16),
    "holewall":  (48, 0, 64, 16),
    "body":      (0, 16, 16, 32),
    "holefloor": (16, 16, 32, 32),
    "dark":      (32, 16, 40, 24),   # shoulder buttons, start/select
    "dpad":      (40, 16, 48, 24),
    "red":       (48, 16, 56, 24),
    "green":     (56, 16, 64, 24),
    "blue":      (32, 24, 40, 32),
    "yellow":    (40, 24, 48, 32),
    "white":     (48, 24, 56, 32),
    "outline":   (56, 24, 64, 32),
}


def make_atlas():
    rng = random.Random(3005)
    im = Image.new("RGBA", (ATLAS_SIZE, ATLAS_SIZE), (34, 34, 34, 255))
    px = im.load()

    def put(cell, x, y, colour):
        x0, y0, _, _ = CELLS[cell]
        px[x0 + x, y0 + y] = q(colour) + (255,)

    greens = [(85, 170, 51), (102, 187, 68), (68, 153, 51), (119, 187, 68), (85, 170, 51)]
    dirts = [(136, 85, 51), (119, 68, 34), (153, 102, 68), (136, 85, 51), (102, 68, 34)]

    def dirt_pixel():
        if rng.random() < 0.06:
            return (136, 136, 119)          # small pebble
        return rng.choice(dirts)

    for y in range(16):
        for x in range(16):
            put("grass", x, y, rng.choice(greens))
            put("dirt", x, y, dirt_pixel())
            put("side", x, y, dirt_pixel())
            # hole wall: dirt that fades to black with depth
            fade = max(0.0, 0.55 - y * 0.05)
            put("holewall", x, y, tuple(v * fade for v in rng.choice(dirts)))
            put("holefloor", x, y, rng.choice([(17, 17, 17), (17, 17, 17), (34, 17, 17)]))
            # controller shell: light grey, sparse speckle, lighter rim
            shell = (221, 221, 238) if rng.random() > 0.12 else (204, 204, 221)
            if x in (0, 15) or y in (0, 15):
                shell = (238, 238, 255)
            put("body", x, y, shell)

    # grass lip hanging over the dirt on the side texture, ragged lower edge
    for x in range(16):
        depth = 3 + rng.choice([0, 0, 1, 1, 2])
        for y in range(depth):
            colour = rng.choice(greens)
            if y == depth - 1:
                colour = (68, 136, 51)      # darker fringe
            put("side", x, y, colour)

    def swatch(cell, base, light):
        for y in range(8):
            for x in range(8):
                put(cell, x, y, light if (y < 2 or x < 2) and x < 6 and y < 6 else base)

    swatch("dark", (85, 85, 102), (102, 102, 119))
    swatch("dpad", (51, 51, 68), (68, 68, 85))
    swatch("red", (221, 51, 51), (255, 102, 102))
    swatch("green", (51, 187, 68), (119, 221, 119))
    swatch("blue", (51, 102, 238), (102, 153, 255))
    swatch("yellow", (255, 204, 34), (255, 238, 119))
    swatch("white", (255, 255, 255), (255, 255, 255))
    swatch("outline", (34, 51, 102), (34, 51, 102))
    return im


def cell_uv(cell, u, v):
    """Map (u, v) in [0,1]^2 (v = 0 at the top) into an atlas cell.

    Coordinates are pulled a hair inside the cell so nearest filtering can
    never pick up a neighbouring cell.
    """
    x0, y0, x1, y1 = CELLS[cell]
    inset = 0.03 if (x1 - x0) >= 16 else 1.5   # solid swatches: stay central
    px = x0 + inset + u * (x1 - x0 - 2 * inset)
    py = y0 + inset + v * (y1 - y0 - 2 * inset)
    return (px / ATLAS_SIZE, py / ATLAS_SIZE)


# --------------------------------------------------------------------------
# Mesh builder
# --------------------------------------------------------------------------
class Mesh:
    """Collects quads.  Every quad owns its four vertices (flat shading)."""

    def __init__(self):
        self.pos, self.nrm, self.uv, self.idx = [], [], [], []
        self.glow = []   # per vertex: minimum brightness (0 = fully lit by the sun)

    def quad(self, pts, facing, cell, uvs=None, glow=0.0):
        """Add a quad given as bottom-left, bottom-right, top-right, top-left.

        `facing` is any vector on the outside of the surface; the winding is
        flipped if needed so the front face is counter-clockwise (glTF rule),
        which is what the console's back-face culling expects.
        """
        if uvs is None:
            uvs = [(0, 1), (1, 1), (1, 0), (0, 0)]
        normal = v_norm(v_cross(v_sub(pts[1], pts[0]), v_sub(pts[2], pts[0])))
        order = [0, 1, 2, 3]
        if v_dot(normal, facing) < 0:
            normal = v_mul(normal, -1)
            order = [1, 0, 3, 2]
        base = len(self.pos)
        for i in order:
            self.pos.append(pts[i])
            self.nrm.append(normal)
            self.uv.append(cell_uv(cell, *uvs[i]))
            self.glow.append(glow)
        self.idx += [base, base + 1, base + 2, base, base + 2, base + 3]

    def box(self, centre, size, cell, rot=IDENTITY, origin=(0, 0, 0),
            faces=None, skip="", glow=0.0):
        """Axis-aligned box in a local frame, then rotated and moved.

        `faces` overrides the atlas cell per face, keys: +x -x +y -y +z -z.
        `skip` lists faces to leave out (e.g. "-z" for a hidden back).
        """
        hx, hy, hz = size[0] / 2, size[1] / 2, size[2] / 2
        layout = {
            "+z": ([(-hx, -hy, hz), (hx, -hy, hz), (hx, hy, hz), (-hx, hy, hz)], (0, 0, 1)),
            "-z": ([(hx, -hy, -hz), (-hx, -hy, -hz), (-hx, hy, -hz), (hx, hy, -hz)], (0, 0, -1)),
            "+x": ([(hx, -hy, hz), (hx, -hy, -hz), (hx, hy, -hz), (hx, hy, hz)], (1, 0, 0)),
            "-x": ([(-hx, -hy, -hz), (-hx, -hy, hz), (-hx, hy, hz), (-hx, hy, -hz)], (-1, 0, 0)),
            "+y": ([(-hx, hy, hz), (hx, hy, hz), (hx, hy, -hz), (-hx, hy, -hz)], (0, 1, 0)),
            "-y": ([(-hx, -hy, -hz), (hx, -hy, -hz), (hx, -hy, hz), (-hx, -hy, hz)], (0, -1, 0)),
        }
        for name, (corners, outward) in layout.items():
            if name in skip.split():
                continue
            pts = [v_add(m_apply(rot, v_add(c, centre)), origin) for c in corners]
            self.quad(pts, m_apply(rot, outward), (faces or {}).get(name, cell),
                      glow=glow)


# --------------------------------------------------------------------------
# Scene parts (model space: block top face is the plane y = 0)
# --------------------------------------------------------------------------
BLOCK = 10.0                 # edge length of the grass block
HOLE_X, HOLE_Z = 4.55, 1.8    # half extents of the hole in the top face
HOLE_DEPTH = 3.0


def build_block(mesh):
    h = BLOCK / 2
    # four sides and the bottom
    mesh.box((0, -h, 0), (BLOCK, BLOCK, BLOCK), "side",
             faces={"-y": "dirt"}, skip="+y")

    # top face: a ring of four grass quads around the hole
    def top(x0, x1, z0, z1):
        pts = [(x0, 0, z1), (x1, 0, z1), (x1, 0, z0), (x0, 0, z0)]
        uvs = [((p[0] + h) / BLOCK, (p[2] + h) / BLOCK) for p in pts]
        mesh.quad(pts, (0, 1, 0), "grass", uvs)

    top(-h, h, HOLE_Z, h)            # strip nearest the camera
    top(-h, h, -h, -HOLE_Z)          # strip behind the hole
    top(-h, -HOLE_X, -HOLE_Z, HOLE_Z)
    top(HOLE_X, h, -HOLE_Z, HOLE_Z)

    # the hole: four inward-facing walls and a floor
    d = -HOLE_DEPTH
    for sx in (-1, 1):
        x = sx * HOLE_X
        mesh.quad([(x, d, -HOLE_Z), (x, d, HOLE_Z), (x, 0, HOLE_Z), (x, 0, -HOLE_Z)],
                  (-sx, 0, 0), "holewall")
    for sz in (-1, 1):
        z = sz * HOLE_Z
        mesh.quad([(-HOLE_X, d, z), (HOLE_X, d, z), (HOLE_X, 0, z), (-HOLE_X, 0, z)],
                  (0, 0, -sz), "holewall")
    mesh.quad([(-HOLE_X, d, HOLE_Z), (HOLE_X, d, HOLE_Z),
               (HOLE_X, d, -HOLE_Z), (-HOLE_X, d, -HOLE_Z)], (0, 1, 0), "holefloor")


def build_controller(mesh):
    # Local frame: x right, y up, z out of the controller's face.
    # Rolled a little and leaned back so the face looks up at the camera.
    rot = m_mul(rot_x(-14), rot_z(-7))
    origin = (0.0, 3.45, -0.25)      # body centre, above the hole
    body_w, body_h, body_d = 8.2, 4.2, 1.5
    front = body_d / 2

    def part(centre, size, cell, **kw):
        mesh.box(centre, size, cell, rot=rot, origin=origin, **kw)

    part((0, 0, 0), (body_w, body_h, body_d), "body")
    # hand grips, hanging down into the hole
    for sx in (-1, 1):
        part((sx * 2.95, -3.2, 0), (2.3, 2.2, body_d), "body", skip="+y")
    # shoulder buttons along the top edge
    for sx in (-1, 1):
        part((sx * 2.8, body_h / 2 + 0.17, 0), (2.2, 0.34, 1.1), "dark", skip="-y")

    raised = 0.36
    z = front + raised / 2
    # D-pad (left)
    part((-2.5, 0.2, z), (2.5, 0.84, raised), "dpad", skip="-z")
    part((-2.5, 0.2, z), (0.84, 2.5, raised), "dpad", skip="-z")
    # four face buttons in a diamond (right)
    for (dx, dy), colour in (((0, 0.95), "yellow"), ((0.95, 0), "red"),
                             ((0, -0.95), "green"), ((-0.95, 0), "blue")):
        part((2.5 + dx, 0.2 + dy, z), (0.85, 0.85, raised), colour, skip="-z", glow=0.8)
    # start / select
    for sx in (-1, 1):
        part((sx * 0.6, -0.5, front + 0.08), (0.8, 0.3, 0.16), "dark", skip="-z")


def build_wifi(mesh):
    # Flat symbol in the XY plane, facing +Z: white on a dark blue backing
    # plate that is slightly larger, so it reads on light and dark backdrops.
    centre = (0.0, 7.6, 0.0)
    rim = 0.24
    z_back, z_plate, z_white = -0.4, 0.2, 0.4

    def point(radius, deg, z):
        a = math.radians(deg)
        return v_add(centre, (radius * math.cos(a), radius * math.sin(a), z))

    def arc(r_in, r_out, a_from, a_to, steps, cell, z0, z1, back, glow=0.0):
        step = (a_to - a_from) / steps
        for i in range(steps):
            a0, a1 = a_from + i * step, a_from + (i + 1) * step
            mid = math.radians((a0 + a1) / 2)
            radial = (math.cos(mid), math.sin(mid), 0)
            mesh.quad([point(r_out, a0, z1), point(r_out, a1, z1),
                       point(r_in, a1, z1), point(r_in, a0, z1)], (0, 0, 1), cell,
                      glow=glow)
            if back:
                mesh.quad([point(r_out, a0, z0), point(r_out, a1, z0),
                           point(r_in, a1, z0), point(r_in, a0, z0)], (0, 0, -1), cell)
            mesh.quad([point(r_out, a0, z0), point(r_out, a1, z0),
                       point(r_out, a1, z1), point(r_out, a0, z1)], radial, cell,
                      glow=glow * 0.8)
            mesh.quad([point(r_in, a0, z0), point(r_in, a1, z0),
                       point(r_in, a1, z1), point(r_in, a0, z1)], v_mul(radial, -1), cell,
                      glow=glow * 0.8)
        for angle, sign in ((a_from, -1), (a_to, 1)):   # end caps
            a = math.radians(angle)
            tangent = (-math.sin(a) * sign, math.cos(a) * sign, 0)
            mesh.quad([point(r_in, angle, z0), point(r_out, angle, z0),
                       point(r_out, angle, z1), point(r_in, angle, z1)], tangent, cell,
                      glow=glow * 0.8)

    for r_in, r_out, steps in ((1.25, 1.95, 4), (2.55, 3.25, 5), (3.85, 4.55, 6)):
        pad = math.degrees(rim / r_out)
        arc(r_in - rim, r_out + rim, 45 - pad, 135 + pad, steps, "outline",
            z_back, z_plate, back=True)
        arc(r_in, r_out, 45, 135, steps, "white", z_plate, z_white, back=False, glow=1.0)

    dot = 1.0
    mid = (z_back + z_plate) / 2
    mesh.box(v_add(centre, (0, 0, mid)), (dot + 2 * rim, dot + 2 * rim, z_plate - z_back),
             "outline")
    mesh.box(v_add(centre, (0, 0, (z_plate + z_white) / 2)), (dot, dot, z_white - z_plate),
             "white", skip="-z", glow=1.0)


# --------------------------------------------------------------------------
# Pose for the camera, shading normals
# --------------------------------------------------------------------------
def pose_for_camera(mesh):
    view = m_mul(rot_x(VIEW_PITCH_DEG), rot_y(VIEW_YAW_DEG))
    pos = [m_apply(view, p) for p in mesh.pos]
    nrm = [m_apply(view, n) for n in mesh.nrm]

    lo = [min(p[i] for p in pos) for i in range(3)]
    hi = [max(p[i] for p in pos) for i in range(3)]
    scale = FIT_HEIGHT / (hi[1] - lo[1])
    mid = [(lo[i] + hi[i]) / 2 for i in range(3)]
    mesh.pos = [tuple((p[i] - mid[i]) * scale + FIT_CENTER[i] for i in range(3))
                for p in pos]

    sun = v_norm(SUN_DIR)
    shaded = []
    for n, glow in zip(nrm, mesh.glow):
        brightness = min(1.0, AMBIENT + (1 - AMBIENT) * max(0.0, v_dot(n, sun)))
        brightness = max(brightness, glow)
        lean = math.hypot(n[0], n[1])
        dx, dy = (n[0] / lean, n[1] / lean) if lean > 1e-6 else (0.0, 1.0)
        side = math.sqrt(max(0.0, 1 - brightness * brightness))
        shaded.append((dx * side, dy * side, brightness))
    mesh.nrm = shaded


# --------------------------------------------------------------------------
# glTF (.glb) writer
# --------------------------------------------------------------------------
def write_glb(path, mesh, atlas_png, animate):
    blob = bytearray()
    views = []

    def add_view(data, target=None):
        while len(blob) % 4:
            blob.append(0)
        view = {"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)}
        if target:
            view["target"] = target
        blob.extend(data)
        views.append(view)
        return len(views) - 1

    def floats(rows):
        return b"".join(struct.pack("<%df" % len(r), *r) for r in rows)

    def f32(v):
        # the value as it is actually stored: glTF bounds must match the data
        return struct.unpack("<f", struct.pack("<f", v))[0]

    count = len(mesh.pos)
    assert count < 32768, "pycgfx stores 16-bit attributes/indices as signed"
    v_pos = add_view(floats(mesh.pos), 34962)
    v_nrm = add_view(floats(mesh.nrm), 34962)
    v_uv = add_view(floats(mesh.uv), 34962)
    v_idx = add_view(struct.pack("<%dH" % len(mesh.idx), *mesh.idx), 34963)
    v_img = add_view(atlas_png)

    accessors = [
        {"bufferView": v_pos, "componentType": 5126, "count": count, "type": "VEC3",
         "min": [min(f32(p[i]) for p in mesh.pos) for i in range(3)],
         "max": [max(f32(p[i]) for p in mesh.pos) for i in range(3)]},
        {"bufferView": v_nrm, "componentType": 5126, "count": count, "type": "VEC3"},
        {"bufferView": v_uv, "componentType": 5126, "count": count, "type": "VEC2"},
        {"bufferView": v_idx, "componentType": 5123, "count": len(mesh.idx),
         "type": "SCALAR"},
    ]

    doc = {
        "asset": {"version": "2.0", "generator": "make_banner_model.py"},
        "scene": 0,
        "scenes": [{"name": "Scene", "nodes": [0]}],
        "nodes": [{"name": "Banner", "mesh": 0}],
        "meshes": [{
            "name": "BannerMesh",
            "primitives": [{
                "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2},
                "indices": 3, "material": 0, "mode": 4,
            }],
        }],
        "materials": [{
            "name": "BannerMat",
            "pbrMetallicRoughness": {
                "baseColorTexture": {"index": 0},
                "baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 1.0,
            },
            "alphaMode": "OPAQUE",
            "doubleSided": False,
        }],
        "textures": [{"sampler": 0, "source": 0}],
        # nearest filtering, clamp to edge
        "samplers": [{"magFilter": 9728, "minFilter": 9728,
                      "wrapS": 33071, "wrapT": 33071}],
        "images": [{"name": "atlas", "mimeType": "image/png", "bufferView": v_img}],
        "accessors": accessors,
        "bufferViews": views,
    }

    if animate:
        # EXPERIMENTAL: rigid sway of the single node about the Y axis.
        # No skin, no joints, no weights; just one rotation channel.
        #
        # NOT for the CIA (tools/make_cia.sh only ever packs banner.bnr).
        # The model is built for the one static pose: the shading normals
        # carry a baked brightness (pose_for_camera) and faces hidden in that
        # pose are left out (box(skip=...)). Turned 14 degrees, brightness
        # changes non-physically and the missing faces show as holes.
        times = [0.0, 1.5, 3.0, 4.5, 6.0]
        angles = [0.0, 14.0, 0.0, -14.0, 0.0]
        quats = [(0.0, math.sin(math.radians(a) / 2), 0.0, math.cos(math.radians(a) / 2))
                 for a in angles]
        v_t = add_view(struct.pack("<%df" % len(times), *times))
        v_q = add_view(floats(quats))
        accessors.append({"bufferView": v_t, "componentType": 5126, "count": len(times),
                          "type": "SCALAR", "min": [times[0]], "max": [times[-1]]})
        accessors.append({"bufferView": v_q, "componentType": 5126, "count": len(quats),
                          "type": "VEC4"})
        doc["animations"] = [{
            "name": "Sway",
            "samplers": [{"input": len(accessors) - 2, "output": len(accessors) - 1,
                          "interpolation": "LINEAR"}],
            "channels": [{"sampler": 0, "target": {"node": 0, "path": "rotation"}}],
        }]

    while len(blob) % 4:
        blob.append(0)
    doc["buffers"] = [{"byteLength": len(blob)}]

    text = json.dumps(doc, separators=(",", ":")).encode("utf-8")
    text += b" " * (-len(text) % 4)
    total = 12 + 8 + len(text) + 8 + len(blob)
    with open(path, "wb") as f:
        f.write(struct.pack("<4sII", b"glTF", 2, total))
        f.write(struct.pack("<I4s", len(text), b"JSON"))
        f.write(text)
        f.write(struct.pack("<I4s", len(blob), b"BIN\0"))
        f.write(blob)
    return total


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("out", nargs="?", default="banner.glb")
    ap.add_argument("--atlas", help="also save the texture atlas as a PNG here")
    ap.add_argument("--animate", action="store_true",
                    help="EXPERIMENTAL: add a rigid sway animation (untested on hardware; "
                         "shading and hidden faces are only right for the static "
                         "pose, do not ship it in the CIA)")
    args = ap.parse_args()

    mesh = Mesh()
    build_block(mesh)
    build_controller(mesh)
    build_wifi(mesh)
    pose_for_camera(mesh)

    atlas = make_atlas()
    png = io.BytesIO()
    atlas.save(png, format="PNG", optimize=True)
    if args.atlas:
        atlas.save(args.atlas)

    size = write_glb(args.out, mesh, png.getvalue(), args.animate)
    print("%s: %d vertices, %d triangles, %dx%d atlas, %d bytes%s" % (
        args.out, len(mesh.pos), len(mesh.idx) // 3, ATLAS_SIZE, ATLAS_SIZE, size,
        ", animated (experimental)" if args.animate else ", static"))


if __name__ == "__main__":
    main()
