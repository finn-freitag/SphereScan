#!/usr/bin/env python3
"""Regression check: generates synthetic captures, stitches them and compares with limits.

Usage: ci_check.py [--work DIR] [case ...]
"""
import json
import math
import os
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
    """The six cube images, looked at from the centre of the cube, against the panorama."""
    cd = os.path.join(d, "cube")
    os.makedirs(cd, exist_ok=True)
    c = cli("cube", json.dumps({"in": d + "/result.png", "outDir": cd, "format": "png"}))
    if not c["ok"]:
        return 255.0
    f = {n: cv2.imread(f"{cd}/{n}.png").astype(np.float32) for n in ("front", "back", "left", "right", "top", "bottom")}
    n = c["size"]
    v = np.random.default_rng(1).normal(size=(30000, 3))   # remap handles at most 32767 rows
    v /= np.abs(v).max(axis=1, keepdims=True)
    x, y, z = v.T
    col = np.zeros((len(v), 3), np.float32)
    # x right, y forward, z up: which wall is hit, and where (right, down) on it
    for name, hit, u, w in (("front", y >= 1, x, -z), ("back", y <= -1, -x, -z), ("right", x >= 1, -y, -z),
                            ("left", x <= -1, y, -z), ("top", z >= 1, x, y), ("bottom", z <= -1, x, -y)):
        px = cv2.remap(f[name], ((u[hit] + 1) * n / 2 - .5).astype(np.float32), ((w[hit] + 1) * n / 2 - .5).astype(np.float32),
                       cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)
        col[hit] = px[:, 0]
    p = cv2.copyMakeBorder(cv2.imread(d + "/result.png"), 0, 0, 2, 2, cv2.BORDER_WRAP).astype(np.float32)
    lon, lat = np.arctan2(x, y), np.arctan2(z, np.hypot(x, y))
    ref = cv2.remap(p, ((lon + math.pi) / (2 * math.pi) * r["fullWidth"] + 1.5).astype(np.float32),
                    ((math.pi / 2 - lat) / math.pi * r["fullHeight"] - .5).astype(np.float32), cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)[:, 0]
    return float(np.abs(col - ref).mean())


failed = False
for name in args or CASES:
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
