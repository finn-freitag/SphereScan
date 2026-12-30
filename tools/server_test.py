#!/usr/bin/env python3
"""End-to-end test of a processing server with a synthetic capture (tools/synth.py).

Usage: server_test.py http://host:port CAPTURE_DIR [--token T]
"""
import argparse
import json
import os
import struct
import sys
import time
import urllib.error
import urllib.request

ap = argparse.ArgumentParser()
ap.add_argument("url")
ap.add_argument("dir")
ap.add_argument("--token", default="")
a = ap.parse_args()


def call(method, path, data=None, token=a.token, raw=False):
    body = data if isinstance(data, (bytes, type(None))) else json.dumps(data).encode()
    r = urllib.request.Request(a.url + path, data=body, method=method)
    if token:
        r.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(r, timeout=60) as f:
            b = f.read()
            return f.status, b if raw else json.loads(b)
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def check(ok, what):
    print(("ok   " if ok else "FAIL ") + what, flush=True)
    if not ok:
        sys.exit(1)


def wait(jid):
    stages, t0 = [], time.time()
    while True:
        st, j = call("GET", f"/api/jobs/{jid}")
        if j.get("stage") and j["stage"] not in stages:
            stages.append(j["stage"])
        if j.get("state") in ("done", "error"):
            print(f"     {j['state']} after {time.time() - t0:.1f} s; {', '.join(stages)}")
            return j
        time.sleep(.3)


m = json.load(open(os.path.join(a.dir, "manifest.json")))
files = {os.path.basename(i["path"]): os.path.join(a.dir, i["path"]) for i in m["images"]}
images = [{**{k: v for k, v in i.items() if k != "path"}, "name": os.path.basename(i["path"])} for i in m["images"]]

st, info = call("GET", "/api/info")
check(st == 200 and info["name"] == "SphereScan server" and info["version"] != "unknown", f"info {info}")
if a.token:
    check(call("GET", "/api/info", token="wrong")[0] == 401, "wrong token is refused")
check(call("POST", "/api/jobs", {"images": [{"name": "../x.jpg"}]})[0] == 400, "bad file name is refused")
check(call("GET", "/api/jobs/" + "0" * 32)[0] == 404, "unknown job")

manifest = {"images": images, "options": m.get("options", {}),
            "render": {"format": "jpg", "width": 3000, "out": "/tmp/evil.jpg", "crop": "nonsense"}}
st, job = call("POST", "/api/jobs", manifest)
jid = job["id"]
check(st == 200 and len(job["missing"]) == len(images), f"job created, {len(images)} photos expected")
names = list(files)
for n in names[:-1]:
    call("PUT", f"/api/jobs/{jid}/images/{n}", open(files[n], "rb").read())
st, r = call("POST", f"/api/jobs/{jid}/start")
check(st == 409 and r["missing"] == names[-1:], "start refused while a photo is missing")
call("PUT", f"/api/jobs/{jid}/images/{names[-1]}", open(files[names[-1]], "rb").read())
check(call("POST", f"/api/jobs/{jid}/start")[0] == 200, "started")
j = wait(jid)
check(j["state"] == "done" and j["analyze"]["imagesUsed"] == len(images), f"finished: {j['render']} {j['error']}")
check(j["render"]["fullWidth"] == 3000 or j["render"]["fullWidth"] <= j["analyze"]["nativeWidth"], "requested width")
st, img = call("GET", f"/api/jobs/{jid}/result", raw=True)
check(img[:2] == b"\xff\xd8" and b"GPano" in img[:20000], f"JPEG with photo sphere metadata, {len(img) >> 10} KB")
st, t = call("GET", f"/api/jobs/{jid}/tiles", raw=True)
check(t[:4] == b"SPHT" and struct.unpack("<2i", t[8:16]) == (j["render"]["width"], j["render"]["height"]), f"tiles, {len(t) >> 10} KB")
check(call("GET", f"/api/jobs/{jid}/preview", raw=True)[1][:2] == b"\xff\xd8", "preview")

check(call("POST", f"/api/jobs/{jid}/render", {"format": "png", "width": 1500, "crop": "full"})[0] == 200, "render again")
j = wait(jid)
st, img = call("GET", f"/api/jobs/{jid}/result", raw=True)
check(j["state"] == "done" and img[:4] == b"\x89PNG" and 0 <= 1500 - j["render"]["width"] < 32, f"PNG {j['render']}")
check(call("DELETE", f"/api/jobs/{jid}")[0] == 200 and call("GET", f"/api/jobs/{jid}")[0] == 404, "deleted")

# deleting a running job must free the worker
jobs = []
for _ in range(2):
    jid = call("POST", "/api/jobs", manifest)[1]["id"]
    for n in names:
        call("PUT", f"/api/jobs/{jid}/images/{n}", open(files[n], "rb").read())
    call("POST", f"/api/jobs/{jid}/start")
    jobs.append(jid)
time.sleep(2)
check(call("GET", f"/api/jobs/{jobs[1]}")[1]["state"] == "queued", "second job waits")
call("DELETE", f"/api/jobs/{jobs[0]}")
time.sleep(1.5)
check(call("GET", f"/api/jobs/{jobs[1]}")[1]["state"] == "running", "cancelled job makes room for the next one")
call("DELETE", f"/api/jobs/{jobs[1]}")
check(call("GET", "/api/info")[0] == 200, "server still alive")
