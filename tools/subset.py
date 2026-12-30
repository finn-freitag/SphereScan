#!/usr/bin/env python3
"""Aborted capture: keeps only some photos of a synthetic set.

Usage: subset.py SRC DST CONDITION [--no-sensor]
CONDITION: Python expression with yaw, pitch (degrees) and k (index), e.g. "abs(yaw)<70 and pitch>-30"
"""
import json, math, os, sys
src, dst, cond = sys.argv[1:4]
m, t = (json.load(open(os.path.join(src, f))) for f in ("manifest.json", "truth.json"))
keep = []
for k, im in enumerate(t["images"]):
    x, y, z = (im["R"][r][2] for r in range(3))
    if eval(cond, {"abs": abs}, {"yaw": math.degrees(math.atan2(x, y)), "pitch": math.degrees(math.asin(max(-1, min(1, z)))), "k": k}):
        keep.append(k)
os.makedirs(dst, exist_ok=True)
m["images"] = [m["images"][k] for k in keep]
if "--no-sensor" in sys.argv:
    for im in m["images"]:
        im.pop("q", None)
t["images"] = [t["images"][k] for k in keep]
t["pano"] = os.path.abspath(os.path.join(src, t["pano"]))
json.dump(m, open(os.path.join(dst, "manifest.json"), "w"))
json.dump(t, open(os.path.join(dst, "truth.json"), "w"))
print(len(keep), "photos")
