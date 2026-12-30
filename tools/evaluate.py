#!/usr/bin/env python3
"""Compares a stitched panorama with the ground truth of tools/synth.py.

Usage: evaluate.py result.jpg result.json DIR [diff.jpg]
(result.json: output of `spherescan-cli render`)

Reports, after removing one common rotation: tilt of the horizon, remaining
local shifts (optical flow, degrees), and image similarity.
"""
import json
import math
import os
import sys

import cv2
import numpy as np

res, meta, d = sys.argv[1:4]
m = json.load(open(meta))
t = json.load(open(os.path.join(d, "truth.json")))
img = cv2.imread(res, cv2.IMREAD_COLOR)
truth = cv2.imread(os.path.join(d, t["pano"]))
FW = 4096
k = FW / m["fullWidth"]
full = np.zeros((FW // 2, FW, 3), np.uint8)
cov = np.zeros((FW // 2, FW), np.uint8)
s = cv2.resize(img, (max(1, round(img.shape[1] * k)), max(1, round(img.shape[0] * k))), interpolation=cv2.INTER_AREA)
x, y = min(round(m["left"] * k), FW - s.shape[1]), min(round(m["top"] * k), FW // 2 - s.shape[0])
full[y:y + s.shape[0], x:x + s.shape[1]] = s
cov[y:y + s.shape[0], x:x + s.shape[1]] = (s.max(axis=2) > 0) * 255
truth = cv2.resize(truth, (FW, FW // 2), interpolation=cv2.INTER_AREA)

N = 640
F = N / 2 / math.tan(math.radians(50))
u, v = np.meshgrid((np.arange(N) + .5 - N / 2) / F, (np.arange(N) + .5 - N / 2) / F)
faces = {}
for name, (fw, r, up) in {"front": ((0, 1, 0), (1, 0, 0), (0, 0, 1)), "right": ((1, 0, 0), (0, -1, 0), (0, 0, 1)),
                          "back": ((0, -1, 0), (-1, 0, 0), (0, 0, 1)), "left": ((-1, 0, 0), (0, 1, 0), (0, 0, 1)),
                          "top": ((0, 0, 1), (1, 0, 0), (0, -1, 0)), "bottom": ((0, 0, -1), (1, 0, 0), (0, 1, 0))}.items():
    faces[name] = np.array(fw) + u[..., None] * np.array(r) - v[..., None] * np.array(up)


def look(p, dr, inter=cv2.INTER_LINEAR):
    h, w = p.shape[:2]
    p = cv2.copyMakeBorder(p, 0, 0, 8, 8, cv2.BORDER_WRAP)
    lon, lat = np.arctan2(dr[..., 0], dr[..., 1]), np.arctan2(dr[..., 2], np.hypot(dr[..., 0], dr[..., 1]))
    return cv2.remap(p, ((lon + np.pi) / (2 * np.pi) * w + 7.5).astype(np.float32),
                     ((np.pi / 2 - lat) / np.pi * h - .5).astype(np.float32), inter, borderMode=cv2.BORDER_REPLICATE)


def gray(i):
    return cv2.cvtColor(i, cv2.COLOR_BGR2GRAY)


# common rotation: result direction -> truth direction, from feature matches on the faces
sift = cv2.SIFT_create(1500)
A, B = [], []
yaws = [0]
def feats(p, c=None):
    out = []
    for n, dr in faces.items():
        g = look(p, dr)
        mk = None if c is None else cv2.erode(look(c, dr), np.ones((9, 9), np.uint8))
        kp, de = sift.detectAndCompute(gray(g), mk)
        if de is None:
            continue
        for q, e in zip(kp, de):
            xx, yy = q.pt
            out.append((dr[min(N - 1, round(yy)), min(N - 1, round(xx))] / np.linalg.norm(dr[min(N - 1, round(yy)), min(N - 1, round(xx))]), e))
    return np.array([o[0] for o in out]), np.array([o[1] for o in out], np.float32)
da, ea = feats(full, cov)
db, eb = feats(truth)
mt = cv2.BFMatcher().knnMatch(ea, eb, k=2)
mt = [q[0] for q in mt if len(q) > 1 and q[0].distance < .75 * q[1].distance]
A, B = da[[q.queryIdx for q in mt]], db[[q.trainIdx for q in mt]]
rng = np.random.default_rng(0)
best, bi = None, -1
def kabsch(P, Q):
    U, _, Vt = np.linalg.svd(Q.T @ P)
    return U @ np.diag([1, 1, np.linalg.det(U @ Vt)]) @ Vt
for _ in range(500):
    i = rng.choice(len(A), 3, replace=False)
    R = kabsch(A[i], B[i])
    n = (np.linalg.norm(A @ R.T - B, axis=1) < math.radians(1)).sum()
    if n > bi:
        bi, best = n, R
for th in (1, .6, .4, .4):
    ok = np.linalg.norm(A @ best.T - B, axis=1) < math.radians(th)
    best = kabsch(A[ok], B[ok])
tilt = math.degrees(math.acos(min(1, best[2, 2])))

dis = cv2.DISOpticalFlow_create(cv2.DISOPTICAL_FLOW_PRESET_MEDIUM)
shifts, nccs, errs, vis = [], [], [], []
for n, dr in faces.items():
    p, q, c = look(full, dr), look(truth, dr @ best.T), look(cov, dr)
    inside = (c > 250).astype(np.uint8)
    c = cv2.erode(inside, np.ones((15, 15), np.uint8)) > 0
    if c.sum() < 2000:
        continue
    gp, gq = gray(p), gray(q)
    # same local brightness (both images only where the panorama is covered)
    gp, gq = gp * inside, gq * inside
    bl = lambda z: cv2.GaussianBlur(z.astype(np.float32), (0, 0), 20)
    adj = np.clip(gp * (bl(gq) + 2) / (bl(gp) + 2), 0, 255).astype(np.uint8)
    fl = dis.calc(gq, adj, None)
    gx, gy = cv2.Sobel(gq, cv2.CV_32F, 1, 0) / 8, cv2.Sobel(gq, cv2.CV_32F, 0, 1) / 8
    box = lambda z: cv2.boxFilter(z, -1, (15, 15))
    xx, yy, xy = box(gx * gx), box(gy * gy), box(gx * gy)
    tex = (xx + yy) / 2 - np.sqrt((xx - yy) ** 2 / 4 + xy ** 2) > 3
    ang = np.degrees(1 / F) / (1 + u ** 2 + v ** 2)
    shifts.append((np.hypot(fl[..., 0], fl[..., 1]) * ang)[c & tex])
    a_, b_ = gq[c].astype(float), adj[c].astype(float)
    errs.append(((a_ - b_) ** 2))
    for yb in range(0, N - 32, 32):
        for xb in range(0, N - 32, 32):
            if c[yb:yb + 32, xb:xb + 32].all():
                s1, s2 = gq[yb:yb + 32, xb:xb + 32].astype(float), adj[yb:yb + 32, xb:xb + 32].astype(float)
                if s1.std() > 6:
                    nccs.append(((s1 - s1.mean()) * (s2 - s2.mean())).mean() / (s1.std() * s2.std() + 1e-6))
    vis.append(np.hstack([p, q, cv2.applyColorMap(np.clip(np.hypot(fl[..., 0], fl[..., 1]) * 20 * (c & tex), 0, 255).astype(np.uint8), cv2.COLORMAP_INFERNO)]))
if len(sys.argv) > 4:
    cv2.imwrite(sys.argv[4], np.vstack(vis), [cv2.IMWRITE_JPEG_QUALITY, 85])
sh = np.concatenate(shifts)
print(json.dumps({"tilt_deg": round(tilt, 3), "shift_p50_deg": round(float(np.percentile(sh, 50)), 4),
                  "shift_p95_deg": round(float(np.percentile(sh, 95)), 4), "shift_p99_deg": round(float(np.percentile(sh, 99)), 4),
                  "ncc_median": round(float(np.median(nccs)), 4), "ncc_p5": round(float(np.percentile(nccs, 5)), 4),
                  "psnr": round(10 * math.log10(255 ** 2 / float(np.concatenate(errs).mean())), 2), "coverage": m["coverage"]}))
