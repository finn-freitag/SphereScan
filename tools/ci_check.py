#!/usr/bin/env python3
"""Regression check: generates synthetic captures, stitches them and compares with limits.

Usage: ci_check.py [--work DIR] [case ...]
"""
import json
import math
import os
import shutil
import subprocess
import sys

import cv2
import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CLI = os.path.join(ROOT, "core", "build", "spherescan-cli")
TOOLS = os.path.join(ROOT, "tools")
args = sys.argv[1:]
work = "/tmp/spherescan-ci"
if "--work" in args:
    k = args.index("--work")
    work = args[k + 1]
    del args[k:k + 2]

# name: synth options, subset condition, limits
CASES = {
    "sphere": (["--width", "900", "--seed", "5"], None, dict(tilt=0.3, p95=0.05, ncc=0.97, coverage=0.999)),
    "lens": (["--width", "900", "--seed", "6", "--k1", "0.05", "--k2", "-0.03", "--focal-error", "-0.05", "--no-sensor"], None,
             dict(tilt=0.5, p95=0.08, ncc=0.97, coverage=0.999)),
    "parallax": (["--width", "900", "--seed", "7", "--room", "--arm", "0.12", "--jitter", "0.02"], None,
                 dict(tilt=1.5, p95=1.6, ncc=0.6, coverage=0.999)),
    "aborted": (["--width", "900", "--seed", "5"], "abs(yaw - 40) < 100 and abs(pitch) < 60",
                dict(tilt=0.5, p95=0.06, ncc=0.96, coverage=0.3)),
}


def cli(*a):
    out = subprocess.run([CLI, *a], capture_output=True, text=True).stdout
    for line in out.splitlines():
        if line.startswith("RESULT "):
            return json.loads(line[7:])
    return {"ok": False, "error": "crashed"}


def cube_error(d, r):
    """The exported model cube.obj, looked at from the origin, against the panorama."""
    cd = os.path.join(d, "cube")
    os.makedirs(cd, exist_ok=True)
    c = cli("cube", json.dumps({"in": d + "/result.png", "outDir": cd, "format": "png"}))
    if not c["ok"] or any(not os.path.exists(f"{cd}/{f}") for f in c["files"]) or len(c["files"]) != 9:
        return 255.0
    tex = {}
    for block in open(cd + "/cube.mtl").read().split("newmtl ")[1:]:
        tex[block.split()[0]] = block.split("map_Kd ")[1].split()[0]
    vs, ts, faces, mat = [], [], [], None
    for line in open(cd + "/cube.obj"):
        w = line.split()
        if w and w[0] == "v": vs.append([float(q) for q in w[1:]])
        if w and w[0] == "vt": ts.append([float(q) for q in w[1:]])
        if w and w[0] == "usemtl": mat = w[1]
        if w and w[0] == "f": faces.append((mat, [tuple(int(q) - 1 for q in t.split("/")) for t in w[1:]]))
    dirs = np.random.default_rng(1).normal(size=(30000, 3))   # remap handles at most 32767 rows
    dirs /= np.linalg.norm(dirs, axis=1, keepdims=True)
    col, hits = np.zeros((len(dirs), 3), np.float32), np.zeros(len(dirs), int)
    for mat, q in faces:
        a, b, e = (np.array(vs[q[k][0]]) for k in (0, 1, 3))           # corner and the two edges of the square
        ta, tb, te = (np.array(ts[q[k][1]]) for k in (0, 1, 3))
        assert np.dot(np.cross(b - a, e - a), a) < 0, "face must be visible from inside"
        # a + s (b - a) + t (e - a) = k * dir
        s = np.linalg.solve(np.array([b - a, e - a, a]).T, dirs.T)      # dir = s0 (b-a) + s1 (e-a) + s2 a
        u, v = s[0] / s[2], s[1] / s[2]
        hit = (s[2] > 0) & (u >= 0) & (u <= 1) & (v >= 0) & (v <= 1)
        hits += hit
        uv = ta + u[hit, None] * (tb - ta) + v[hit, None] * (te - ta)
        img = cv2.imread(f"{cd}/{tex[mat]}").astype(np.float32)
        n = img.shape[0]
        col[hit] = cv2.remap(img, (uv[:, 0] * n - .5).astype(np.float32), ((1 - uv[:, 1]) * n - .5).astype(np.float32),
                             cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)[:, 0]
    if (hits != 1).any():
        return 255.0
    x, y, z = dirs[:, 0], -dirs[:, 2], dirs[:, 1]                      # y up, -z forward -> z up, y forward
    p = cv2.copyMakeBorder(cv2.imread(d + "/result.png"), 0, 0, 2, 2, cv2.BORDER_WRAP).astype(np.float32)
    lon, lat = np.arctan2(x, y), np.arctan2(z, np.hypot(x, y))
    ref = cv2.remap(p, ((lon + math.pi) / (2 * math.pi) * r["fullWidth"] + 1.5).astype(np.float32),
                    ((math.pi / 2 - lat) / math.pi * r["fullHeight"] - .5).astype(np.float32), cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)[:, 0]
    return float(np.abs(col - ref).mean())


def json_check(work):
    """JSON as other libraries write it: escaped slashes, unicode escapes, capital exponents."""
    d = os.path.join(work, f"json \u00e4\u20ac {os.getpid()}")   # several checks may run side by side
    os.makedirs(d, exist_ok=True)
    img = np.zeros((64, 128, 3), np.uint8)
    img[:] = (10, 200, 30)
    cv2.imencode(".png", img)[1].tofile(d + "/p.png")
    o = json.dumps({"in": d + "/p.png", "out": d + "/v.png", "width": 64, "height": 64, "yaw": 0.0}).replace("/", "\\/").replace("0.0", "-1E-5")
    ok = "\\u00e4" in o and cli("view", o)["ok"] and abs(int(cv2.imdecode(np.fromfile(d + "/v.png", np.uint8), 1)[30, 30, 1]) - 200) < 2
    bad = cli("view", json.dumps({"in": d, "out": d + "/v.png"}))
    shutil.rmtree(d)
    return ok and not bad["ok"] and "read" in bad["error"]


failed = not json_check(work)
print("FAIL json" if failed else "PASS json", flush=True)
for name in [a for a in args if a != "json"] if args else CASES:
    opts, cond, lim = CASES[name]
    d = os.path.join(work, name)
    src = d + "-all" if cond else d
    subprocess.run([sys.executable, TOOLS + "/synth.py", "--out", src, *opts], check=True, stdout=subprocess.DEVNULL)
    if cond:
        subprocess.run([sys.executable, TOOLS + "/subset.py", src, d, cond], check=True, stdout=subprocess.DEVNULL)
    a = cli("analyze", d + "/manifest.json", d + "/align.json")
    r = cli("render", d + "/align.json", json.dumps({"out": d + "/result.png", "tiles": d + "/result.spht", "width": 4096}))
    if not (a["ok"] and r["ok"]):
        print(f"FAIL {name}: {a.get('error')} {r.get('error')}")
        failed = True
        continue
    json.dump(r, open(d + "/render.json", "w"))
    ev = json.loads(subprocess.run([sys.executable, TOOLS + "/evaluate.py", d + "/result.png", d + "/render.json", d],
                                   check=True, capture_output=True, text=True).stdout)
    info = cli("info", d + "/result.png")
    checks = {"tilt": ev["tilt_deg"] <= lim["tilt"], "p95": ev["shift_p95_deg"] <= lim["p95"], "ncc": ev["ncc_median"] >= lim["ncc"],
              "coverage": r["coverage"] >= lim["coverage"], "all photos": a["imagesUsed"] == a["imagesTotal"],
              "metadata": info["photoSphere"] and all(info[k] == r[k] for k in ("fullWidth", "fullHeight", "left", "top"))}
    extra = ""
    if not cond:
        e = cube_error(d, r)
        checks["cube"] = e < 4
        extra = f", cube {e:.2f}/255"
    bad = [k for k, v in checks.items() if not v]
    print(f"{'FAIL (' + ', '.join(bad) + ')' if bad else 'PASS'} {name}: {a['imagesUsed']}/{a['imagesTotal']} photos, tilt {ev['tilt_deg']:.2f} deg, "
          f"shift p95 {ev['shift_p95_deg']:.3f} deg, ncc {ev['ncc_median']:.3f}, psnr {ev['psnr']}, coverage {r['coverage']:.3f}{extra}", flush=True)
    failed |= bool(bad)
sys.exit(failed)
