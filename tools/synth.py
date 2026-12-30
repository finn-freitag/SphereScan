#!/usr/bin/env python3
"""Synthetic photo sphere captures with known ground truth.

Takes a finished 360 degree panorama as the scene and photographs it with a
simulated phone: capture plan of the app, imperfect aim, orientation sensor with
drift and noise, wrong focal length, lens distortion, vignetting, automatic
exposure and white balance per photo, noise, motion blur, JPEG.

With --room the panorama is projected onto a room with furniture and the phone
moves around the photographer's body while turning (--arm, --jitter), which
produces real parallax. Seen from the origin the room looks exactly like the
panorama, so it stays the ground truth.

Writes DIR/manifest.json, DIR/photos/*.jpg, DIR/truth.json
"""
import argparse
import json
import math
import os

import cv2
import numpy as np

ap = argparse.ArgumentParser()
ap.add_argument("--pano", help="equirectangular panorama (default: generated scene)")
ap.add_argument("--out", required=True)
ap.add_argument("--seed", type=int, default=1)
ap.add_argument("--width", type=int, default=1500, help="photo width (portrait)")
ap.add_argument("--focal35", type=float, default=26)
ap.add_argument("--focal-error", type=float, default=0.02, help="relative error of the focal length in the metadata")
ap.add_argument("--k1", type=float, default=0.0)
ap.add_argument("--k2", type=float, default=0.0)
ap.add_argument("--overlap", type=float, default=0.38)
ap.add_argument("--aim", type=float, default=2.0, help="aiming error in degrees")
ap.add_argument("--sensor-noise", type=float, default=0.6)
ap.add_argument("--drift", type=float, default=6.0, help="yaw drift of the sensor over the capture, degrees")
ap.add_argument("--no-sensor", action="store_true")
ap.add_argument("--exposure", type=float, default=0.6, help="strength of the automatic exposure per photo, 0..1")
ap.add_argument("--wb", type=float, default=0.02)
ap.add_argument("--vignette", type=float, default=0.15)
ap.add_argument("--noise", type=float, default=1.5)
ap.add_argument("--room", action="store_true")
ap.add_argument("--arm", type=float, default=0.0, help="distance phone - axis of rotation in metres")
ap.add_argument("--jitter", type=float, default=0.0, help="random movement of the phone in metres")
ap.add_argument("--yaw-range", type=float, default=360, help="partial capture: width in degrees")
ap.add_argument("--rings", default="all", help="'all' or comma separated ring numbers (0 = horizon)")
ap.add_argument("--people", type=int, default=0, help="persons that stand somewhere else in every photo")
a = ap.parse_args()
rng = np.random.default_rng(a.seed)
os.makedirs(os.path.join(a.out, "photos"), exist_ok=True)


def procedural(cache, w=4096):
    """Scene for tests without a downloaded panorama: textured background, windows, spots."""
    if os.path.exists(cache):
        return cv2.imread(cache)
    h = w // 2
    r = np.random.default_rng(99)

    def grid(k):
        lo = ((np.arange(w // k) + .5) / (w // k) * 2 * np.pi - np.pi).astype(np.float32)
        la = (np.pi / 2 - (np.arange(h // k) + .5) / (h // k) * np.pi).astype(np.float32)
        return np.dstack([np.cos(la)[:, None] * np.sin(lo), np.cos(la)[:, None] * np.cos(lo), np.repeat(np.sin(la)[:, None], w // k, 1)])

    img = np.zeros((h, w, 3), np.float32)
    # waves in 3D space have no seam at the back and no artefacts at the poles
    for o in range(8):
        k = max(1, 2 ** (5 - o))
        d = grid(k)
        layer = np.zeros(d.shape, np.float32)
        n = 6
        v = r.normal(size=(n, 3)); v /= np.linalg.norm(v, axis=1, keepdims=True)
        ph, col = r.uniform(0, 6.28, n), r.uniform(-1, 1, (n, 3))
        for q in range(n):
            layer += np.sin(d @ (v[q] * 2.0 ** o * 3).astype(np.float32) + np.float32(ph[q]))[..., None] * col[q].astype(np.float32)
        img += cv2.resize(layer, (w, h), interpolation=cv2.INTER_LINEAR) * 0.9 ** o
    img = 0.45 + img * 0.045
    d = grid(1)
    for _ in range(420):   # rectangles on the walls (vertical edges for levelling)
        lo, la = r.uniform(-np.pi, np.pi), r.uniform(-1.0, 0.75)
        dl, ta = r.uniform(.01, .09), r.uniform(.02, .16)
        c = r.uniform(0.05, 0.95, 3) * 0.65
        x = np.arange(int((lo - dl + np.pi) / (2 * np.pi) * w), int((lo + dl + np.pi) / (2 * np.pi) * w)) % w
        y0, y1 = (int((np.pi / 2 - np.arctan(np.tan(la) + q)) / np.pi * h) for q in (ta, -ta))
        img[y0:y1, x] = img[y0:y1, x] * 0.35 + c
    for _ in range(500):   # spots on floor and ceiling
        v = r.normal(size=3); v[2] = np.sign(v[2]) * (abs(v[2]) + 1.2); v /= np.linalg.norm(v)
        rad, c = r.uniform(.004, .04), r.uniform(0.05, 0.95, 3)
        yc = (np.pi / 2 - math.asin(v[2])) / np.pi * h
        y0, y1 = max(0, int(yc - rad / np.pi * h - 2)), min(h, int(yc + rad / np.pi * h + 2))
        part = img[y0:y1]
        part[d[y0:y1] @ v.astype(np.float32) > np.cos(rad)] = c
    out = (np.clip(img, 0, 1) * 255).astype(np.uint8)
    tmp = cache + f".{os.getpid()}.png"
    cv2.imwrite(tmp, out)
    os.replace(tmp, cache)
    return out


scene = os.path.abspath(a.pano) if a.pano else os.path.join(os.path.dirname(os.path.abspath(a.out)), "scene-v2.png")
pano = cv2.imread(scene) if a.pano else procedural(scene)
PH, PW = pano.shape[:2]
wrap = 64
panoX = cv2.copyMakeBorder(pano, 0, 0, wrap, wrap, cv2.BORDER_WRAP)


def look(d):
    lon = np.arctan2(d[..., 0], d[..., 1])
    lat = np.arctan2(d[..., 2], np.hypot(d[..., 0], d[..., 1]))
    mx = ((lon + np.pi) / (2 * np.pi) * PW - .5 + wrap).astype(np.float32)
    my = ((np.pi / 2 - lat) / np.pi * PH - .5).astype(np.float32)
    return cv2.remap(panoX, mx, my, cv2.INTER_CUBIC, borderMode=cv2.BORDER_REPLICATE)


def rx(t): c, s = math.cos(t), math.sin(t); return np.array([[1, 0, 0], [0, c, -s], [0, s, c]])
def ry(t): c, s = math.cos(t), math.sin(t); return np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]])
def rz(t): c, s = math.cos(t), math.sin(t); return np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]])


def rvec(v):
    return cv2.Rodrigues(np.asarray(v, float).reshape(3, 1))[0]


def camera(yaw, pitch, roll):
    """camera (x right, y down, z forward) -> world (east, north, up); yaw clockwise"""
    base = np.array([[1, 0, 0], [0, 0, 1], [0, -1, 0]], float)
    return rz(-yaw) @ rx(pitch) @ base @ rz(roll)


def quat(R):
    v = cv2.Rodrigues(R)[0].ravel()
    t = np.linalg.norm(v)
    ax = v / t if t > 1e-12 else v
    return [math.cos(t / 2)] + list(math.sin(t / 2) * ax)


W, H = a.width, a.width * 4 // 3
f = a.focal35 / 43.2666 * math.hypot(W, H)
hf, vf = 2 * math.atan(W / 2 / f), 2 * math.atan(H / 2 / f)

# capture plan (same idea as the app): rings around the horizon, zenith and nadir
plan = []
stepV = vf * (1 - a.overlap)
nr = max(1, math.ceil((math.pi / 2 - vf * 0.30) / stepV - 0.35))
for r in [0] + [s * k for k in range(1, nr + 1) for s in (1, -1)]:
    if a.rings != "all" and str(r) not in a.rings.split(","):
        continue
    lat = r * stepV
    if abs(lat) + vf * 0.22 > math.pi / 2:
        plan += [(0.0, math.copysign(math.pi / 2, lat))]
        continue
    n = max(3, math.ceil(2 * math.pi * math.cos(max(0, abs(lat) - vf * 0.25)) / (hf * (1 - a.overlap))))
    rang = math.radians(a.yaw_range)
    for k in range(n):
        y = 2 * math.pi * k / n
        yy = (y + math.pi) % (2 * math.pi) - math.pi
        if abs(yy) <= rang / 2 + 1e-6:
            plan.append((y, lat))
if a.rings == "all" and a.yaw_range >= 360 and not any(abs(p[1]) > 1.55 for p in plan):
    plan += [(0.0, math.pi / 2), (0.0, -math.pi / 2)]

# room: walls, floor, ceiling and some boxes, x east, y north, z up, the eye at the origin
boxes = []
if a.room:
    room = (np.array([-2.6, -3.2, -1.5]), np.array([3.0, 2.8, 1.25]))
    boxes = [(np.array(p, float), np.array(q, float)) for p, q in (
        ([-1.9, 1.3, -1.5], [-0.9, 1.9, -0.45]), ([1.2, 0.9, -1.5], [1.6, 1.3, 1.25]),
        ([0.2, -2.4, -1.5], [1.7, -1.7, -0.7]), ([-2.6, -1.6, -1.5], [-2.1, -0.2, 0.5]))]


def shoot(R, c):
    x, y = np.meshgrid((np.arange(W) - (W - 1) / 2) / f, (np.arange(H) - (H - 1) / 2) / f)
    r = np.hypot(x, y)
    u = r.copy()
    for _ in range(12):
        u -= (u * (1 + a.k1 * u ** 2 + a.k2 * u ** 4) - r) / (1 + 3 * a.k1 * u ** 2 + 5 * a.k2 * u ** 4)
    s = np.where(r > 1e-9, u / np.maximum(r, 1e-9), 1)
    d = np.dstack([x * s, y * s, np.ones_like(x)]) @ R.T
    if a.room:
        with np.errstate(divide="ignore", invalid="ignore"):
            inv = 1 / np.where(np.abs(d) < 1e-9, 1e-9, d)
            t = np.maximum((room[0] - c) * inv, (room[1] - c) * inv).min(axis=2)
            for lo, hi in boxes:
                t1, t2 = (lo - c) * inv, (hi - c) * inv
                n_, f_ = np.minimum(t1, t2).max(axis=2), np.maximum(t1, t2).min(axis=2)
                t = np.where((n_ < f_) & (n_ > 0.02), np.minimum(t, n_), t)
        d = c + d * t[..., None]
    return look(d)


def lin(v): return np.where(v <= .04045, v / 12.92, ((v + .055) / 1.055) ** 2.4)
def enc(v): return np.where(v <= .0031308, v * 12.92, 1.055 * np.maximum(v, 1e-9) ** (1 / 2.4) - .055)


yy, xx = np.mgrid[0:H, 0:W]
r2 = ((xx - W / 2) ** 2 + (yy - H / 2) ** 2) / (W * W / 4 + H * H / 4)
images, truth = [], []
misalign = rvec(np.radians(rng.normal(0, .5, 3)))          # camera against motion sensor
tilt = rvec(np.radians(np.r_[rng.normal(0, .4, 2), 0]))    # error of the accelerometer
yaw0 = 0.7
meanL = None
for k, (yaw, pitch) in enumerate(plan):
    e = np.radians(rng.normal(0, a.aim, 3))
    R = camera(yaw + e[0], pitch + e[1], e[2])
    fw = R[:, 2]
    c = a.arm * np.r_[math.sin(yaw), math.cos(yaw), 0] * math.cos(pitch) + rng.normal(0, a.jitter, 3) if a.room else np.zeros(3)
    img = lin(shoot(R, c).astype(np.float32) / 255)
    m = float(np.exp(np.log(img.mean(axis=2) + .01).mean()))
    meanL = m if meanL is None else meanL
    g = (0.18 / m) ** a.exposure * (0.18 / meanL) ** 0 * np.exp(rng.normal(0, .03))
    wb = np.exp(rng.normal(0, a.wb, 3))
    img = img * g * wb * np.exp(-a.vignette * r2)[..., None]
    out = enc(np.clip(img, 0, 1)) * 255 + rng.normal(0, a.noise, img.shape)
    if a.people:
        for q in range(a.people):
            if rng.random() < .5:
                px, top, s = rng.integers(0, W), rng.integers(H // 3, H // 2), W // 12
                colr = [int(v) for v in rng.integers(20, 235, 3)]
                cv2.ellipse(out, (int(px), int(top + 4 * s)), (s, 3 * s), 0, 0, 360, colr, -1)
                cv2.circle(out, (int(px), int(top)), int(s * .7), (150, 170, 215), -1)
    name = f"photos/{k:03d}.jpg"
    cv2.imwrite(os.path.join(a.out, name), np.clip(out, 0, 255).astype(np.uint8), [cv2.IMWRITE_JPEG_QUALITY, 95])
    drift = math.radians(a.drift) * k / max(1, len(plan) - 1)
    P = tilt @ rz(-yaw0 - drift) @ rvec(np.radians(rng.normal(0, a.sensor_noise, 3))) @ R @ misalign
    im = {"path": os.path.abspath(os.path.join(a.out, name)), "focal35": a.focal35 * (1 + a.focal_error)}
    if not a.no_sensor:
        im["q"] = [float(v) for v in quat(P)]
    images.append(im)
    truth.append({"R": R.tolist(), "c": c.tolist()})
json.dump({"images": images, "options": {}}, open(os.path.join(a.out, "manifest.json"), "w"))
json.dump({"f": f, "k1": a.k1, "k2": a.k2, "images": truth, "pano": scene},
          open(os.path.join(a.out, "truth.json"), "w"))
print(f"{len(images)} photos {W}x{H}, field of view {math.degrees(hf):.0f} x {math.degrees(vf):.0f} degrees, f = {f:.0f} px")
