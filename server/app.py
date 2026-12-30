"""SphereScan processing server.

Runs the same C++ pipeline as the app (spherescan-cli) on a more powerful
machine. The app uploads the photos, starts the job, polls the status and
downloads the result.

API (all JSON unless noted; optional bearer token via SPHERESCAN_TOKEN):
  GET    /api/info                          server name, version, limits
  POST   /api/jobs                          body: manifest -> {id, missing}
  PUT    /api/jobs/{id}/images/{name}       raw image bytes (idempotent, retryable)
  POST   /api/jobs/{id}/start               queue analysis + render
  GET    /api/jobs/{id}                     status, progress, results
  POST   /api/jobs/{id}/render              body: render options -> re-render only
  GET    /api/jobs/{id}/result              image file (jpg/png)
  GET    /api/jobs/{id}/preview             small preview jpg
  GET    /api/jobs/{id}/tiles               tile pyramid pack (.spht) for the app's deep zoom viewer
  DELETE /api/jobs/{id}

Manifest:
  {"images": [{"name": "001.jpg", "focal35": 26, "q": [w, x, y, z]}, ...],
   "options": {...analyze options, see core/include/spherescan/json.hpp...},
   "render": {"format": "jpg"|"png", "quality": 94, "width": 0, "maxMegapixels": 0,
              "crop": "auto"|"full"|"covered"|"clean", "fill": "auto"|"none"|"all",
              "yaw": 0, "pitch": 0, "roll": 0, "adaptiveExposure": 0.9, "heading": 0}}
  q: rotation camera -> world of the photo (world: x east, y north, z up; camera: x right, y down, z forward)
  width: width of the full sphere in pixels, 0 = resolution of the photos
"""
import hmac
import json
import math
import os
import queue
import re
import shutil
import subprocess
import threading
import time
import uuid
from pathlib import Path

from fastapi import Depends, FastAPI, HTTPException, Request
from fastapi.responses import FileResponse, JSONResponse

DATA = Path(os.environ.get("SPHERESCAN_DATA", "/data"))
CLI = os.environ.get("SPHERESCAN_CLI", "spherescan-cli")
TOKEN = os.environ.get("SPHERESCAN_TOKEN", "")
TTL_H = float(os.environ.get("SPHERESCAN_JOB_TTL_HOURS", "48"))
MAX_IMAGES = int(os.environ.get("SPHERESCAN_MAX_IMAGES", "400"))
MAX_IMAGE_MB = int(os.environ.get("SPHERESCAN_MAX_IMAGE_MB", "60"))
MAX_MP = float(os.environ.get("SPHERESCAN_MAX_MEGAPIXELS", "0"))  # 0 = no limit
CACHE_MB = int(os.environ.get("SPHERESCAN_CACHE_MB", "1024"))
THREADS = int(os.environ.get("SPHERESCAN_THREADS", "0"))
NAME_RE = re.compile(r"^[A-Za-z0-9_.-]{1,80}$")
ID_RE = re.compile(r"^[a-f0-9]{32}$")

app = FastAPI(title="SphereScan server")
jobs_lock = threading.Lock()
running: "dict[str, subprocess.Popen]" = {}
work: "queue.Queue[tuple[str, str]]" = queue.Queue()


def version() -> str:
    try:
        return subprocess.run([CLI, "version"], capture_output=True, text=True, timeout=10).stdout.strip()
    except Exception:
        return "unknown"


VERSION = version()


def auth(request: Request):
    if not TOKEN:
        return
    h = request.headers.get("authorization", "")
    if not hmac.compare_digest(h.encode(), f"Bearer {TOKEN}".encode()):
        raise HTTPException(401, "invalid or missing token")


def job_dir(jid: str) -> Path:
    if not ID_RE.match(jid):
        raise HTTPException(404, "no such job")
    d = DATA / "jobs" / jid
    if not d.is_dir():
        raise HTTPException(404, "no such job")
    return d


def load(d: Path) -> dict:
    return json.loads((d / "job.json").read_text())


def save(d: Path, job: dict):
    tmp = d / "job.json.tmp"
    tmp.write_text(json.dumps(job))
    tmp.replace(d / "job.json")


def update(d: Path, **kw):
    with jobs_lock:
        job = load(d)
        job.update(kw)
        job["updated"] = time.time()
        save(d, job)
        return job


def missing(d: Path, job: dict) -> list:
    return [im["name"] for im in job["manifest"]["images"] if not (d / "images" / im["name"]).is_file()]


def public(job: dict, d: Path) -> dict:
    out = {k: job.get(k) for k in ("id", "state", "progress", "stage", "error", "analyze", "render",
                                   "created", "updated")}
    out["missing"] = missing(d, job) if job["state"] == "uploading" else []
    out["queuePosition"] = job.get("queuePosition")
    return out


@app.get("/healthz")
def healthz():
    return {"ok": True}


@app.get("/api/info")
def info(_=Depends(auth)):
    return {"name": "SphereScan server", "version": VERSION, "api": 1, "maxImages": MAX_IMAGES,
            "maxImageMB": MAX_IMAGE_MB, "features": ["tiles"]}


@app.post("/api/jobs")
async def create(request: Request, _=Depends(auth)):
    try:
        manifest = await request.json()
        images = manifest["images"]
        assert isinstance(images, list) and 1 <= len(images) <= MAX_IMAGES
        assert all(isinstance(manifest.get(k) or {}, dict) for k in ("options", "render"))
        names = set()
        for im in images:
            assert NAME_RE.match(im["name"]) and im["name"] not in names
            names.add(im["name"])
    except Exception:
        raise HTTPException(400, f"invalid manifest (1..{MAX_IMAGES} images with unique simple names)")
    jid = uuid.uuid4().hex
    d = DATA / "jobs" / jid
    (d / "images").mkdir(parents=True)
    now = time.time()
    job = {"id": jid, "state": "uploading", "progress": 0, "stage": "", "error": "", "analyze": None,
           "render": None, "created": now, "updated": now, "manifest": manifest}
    save(d, job)
    return {"id": jid, "missing": [im["name"] for im in images]}


@app.put("/api/jobs/{jid}/images/{name}")
async def upload(jid: str, name: str, request: Request, _=Depends(auth)):
    d = job_dir(jid)
    job = load(d)
    if job["state"] != "uploading":
        raise HTTPException(409, "job already started")
    if name not in {im["name"] for im in job["manifest"]["images"]}:
        raise HTTPException(404, "image not in manifest")
    tmp = d / "images" / (name + ".part")
    size = 0
    with open(tmp, "wb") as fh:
        async for chunk in request.stream():
            size += len(chunk)
            if size > MAX_IMAGE_MB << 20:
                fh.close()
                tmp.unlink(missing_ok=True)
                raise HTTPException(413, "image too large")
            fh.write(chunk)
    if size == 0:
        tmp.unlink(missing_ok=True)
        raise HTTPException(400, "empty body")
    tmp.replace(d / "images" / name)
    return {"ok": True, "missing": missing(d, job)}


@app.post("/api/jobs/{jid}/start")
def start(jid: str, _=Depends(auth)):
    d = job_dir(jid)
    with jobs_lock:
        job = load(d)
        if job["state"] != "uploading":
            raise HTTPException(409, "job already started")
        m = missing(d, job)
        if m:
            raise HTTPException(409, {"error": "images missing", "missing": m})
        job.update(state="queued", stage="Waiting", progress=0, updated=time.time())
        save(d, job)
    work.put((jid, "full"))
    return public(job, d)


@app.post("/api/jobs/{jid}/render")
async def rerender(jid: str, request: Request, _=Depends(auth)):
    d = job_dir(jid)
    try:
        opts = await request.json()
        assert isinstance(opts, dict)
    except Exception:
        raise HTTPException(400, "invalid render options")
    with jobs_lock:
        job = load(d)
        if job["state"] not in ("done", "error") or not (d / "align.json").is_file():
            raise HTTPException(409, "job has no finished analysis")
        job["manifest"]["render"] = opts
        job.update(state="queued", stage="Waiting", progress=0, error="", updated=time.time())
        save(d, job)
    work.put((jid, "render"))
    return public(job, d)


@app.get("/api/jobs/{jid}")
def status(jid: str, _=Depends(auth)):
    d = job_dir(jid)
    job = load(d)
    if job["state"] == "queued":
        job["queuePosition"] = sum(1 for j, _k in list(work.queue) if j != jid) + 1
    return public(job, d)


@app.get("/api/jobs/{jid}/result")
def result(jid: str, _=Depends(auth)):
    d = job_dir(jid)
    job = load(d)
    r = job.get("render") or {}
    f = d / r.get("file", "-")
    if job["state"] != "done" or not f.is_file():
        raise HTTPException(404, "no result yet")
    return FileResponse(f, filename=f"spherescan.{f.suffix[1:]}")


@app.get("/api/jobs/{jid}/tiles")
def tiles(jid: str, _=Depends(auth)):
    d = job_dir(jid)
    job = load(d)
    f = d / "result.spht"
    if job["state"] != "done" or not f.is_file():
        raise HTTPException(404, "no tiles")
    return FileResponse(f, media_type="application/octet-stream", filename="result.spht")


@app.get("/api/jobs/{jid}/preview")
def preview(jid: str, _=Depends(auth)):
    d = job_dir(jid)
    for name in ("result_preview.jpg", "analyze_preview.jpg"):
        if (d / name).is_file():
            return FileResponse(d / name, media_type="image/jpeg")
    raise HTTPException(404, "no preview yet")


@app.delete("/api/jobs/{jid}")
def delete(jid: str, _=Depends(auth)):
    d = job_dir(jid)
    p = running.get(jid)
    if p:
        p.kill()
    shutil.rmtree(d, ignore_errors=True)
    return {"ok": True}


@app.exception_handler(HTTPException)
async def http_error(_request, exc: HTTPException):
    body = exc.detail if isinstance(exc.detail, dict) else {"error": exc.detail}
    return JSONResponse(body, status_code=exc.status_code)


# ---------------------------------------------------------------- worker

def run_cli(d: Path, args: list, lo: float, hi: float) -> dict:
    """Runs the CLI, maps its progress to [lo, hi] and returns the RESULT json."""
    result = None
    last = 0.0
    with open(d / "cli.log", "w+") as log:
        p = subprocess.Popen([CLI] + args, cwd=d, stdout=subprocess.PIPE, stderr=log, text=True)
        running[d.name] = p
        try:
            for line in p.stdout:
                if line.startswith("PROGRESS "):
                    parts = line.rstrip("\n").split(" ", 2)
                    try:
                        f = float(parts[1])
                    except ValueError:
                        continue
                    now = time.time()
                    if now - last > 0.5:
                        update(d, progress=lo + (hi - lo) * f, stage=parts[2] if len(parts) > 2 else "")
                        last = now
                elif line.startswith("RESULT "):
                    try:
                        result = json.loads(line[7:])
                    except ValueError:
                        pass
        finally:
            running.pop(d.name, None)
            if p.poll() is None and result is None:
                p.kill()
            p.wait()
        log.seek(0)
        err = log.read()
    if result is None:
        tail = err.strip().splitlines()[-3:]
        if p.returncode < 0 or p.returncode == 137:
            msg = "Processing was stopped (out of memory?). Try a smaller output size."
        else:
            msg = "Processing failed: " + (" ".join(tail) or f"exit code {p.returncode}")
        result = {"ok": False, "error": msg}
    return result


def number(v):
    return v if isinstance(v, (int, float)) and math.isfinite(v) else None


def pick(src: dict, keys: tuple) -> dict:
    """Only known options with sane types reach the command line tool."""
    return {k: number(src[k]) for k in keys if number(src.get(k)) is not None}


def render_options(opts: dict) -> tuple:
    out = "result.png" if opts.get("format") == "png" else "result.jpg"
    o = pick(opts, ("quality", "width", "maxMegapixels", "yaw", "pitch", "roll", "adaptiveExposure", "heading"))
    if opts.get("crop") in ("auto", "full", "covered", "clean"):
        o["crop"] = opts["crop"]
    if opts.get("fill") in ("auto", "none", "all"):
        o["fill"] = opts["fill"]
    if MAX_MP:
        o["maxMegapixels"] = min(o.get("maxMegapixels") or MAX_MP, MAX_MP)
    o.update(out=out, preview="result_preview.jpg", tiles="result.spht", cacheMB=CACHE_MB, threads=THREADS)
    return o, out


def process(jid: str, kind: str):
    d = DATA / "jobs" / jid
    if not d.is_dir():
        return
    job = update(d, state="running", stage="Starting", progress=0)
    m = job["manifest"]
    try:
        if kind == "full":
            imgs = []
            for im in m["images"]:
                e = {"path": str((d / "images" / im["name"]).resolve())}
                e.update(pick(im, ("focal35", "focalPx")))
                q = im.get("q")
                if isinstance(q, list) and len(q) == 4 and all(number(v) is not None for v in q):
                    e["q"] = q
                imgs.append(e)
            opts = pick(m.get("options") or {}, ("registrationMaxDim", "maxFeatures", "seamWidth", "estimateFocal",
                                                 "estimateDistortion", "localAlign", "level", "exposure"))
            opts["threads"] = THREADS
            (d / "cli_manifest.json").write_text(json.dumps({"images": imgs, "options": opts}))
            for f in ("result.jpg", "result.png", "result_preview.jpg", "result.spht"):
                (d / f).unlink(missing_ok=True)
            a = run_cli(d, ["analyze", "cli_manifest.json", "align.json", "analyze_preview.jpg"], 0.0, 0.6)
            update(d, analyze=a)
            if not a.get("ok"):
                update(d, state="error", error=a.get("error") or "analysis failed", stage="")
                return
            lo = 0.6
        else:
            lo = 0.0
        opts, out = render_options(m.get("render") or {})
        (d / "cli_render.json").write_text(json.dumps(opts))
        for f in ("result.jpg", "result.png"):
            if f != out:
                (d / f).unlink(missing_ok=True)
        (d / "result.spht").unlink(missing_ok=True)
        r = run_cli(d, ["render", "align.json", "cli_render.json"], lo, 1.0)
        r["file"] = out
        if r.get("ok"):
            update(d, render=r, state="done", progress=1.0, stage="Done", error="")
        else:
            update(d, render=r, state="error", error=r.get("error") or "render failed", stage="")
    except Exception as ex:  # keep the worker alive
        if not (d / "job.json").is_file():
            return  # deleted while running
        update(d, state="error", error=f"internal error: {ex}", stage="")


def worker():
    while True:
        jid, kind = work.get()
        try:
            process(jid, kind)
        finally:
            work.task_done()


def janitor():
    while True:
        cutoff = time.time() - TTL_H * 3600
        for d in (DATA / "jobs").glob("*"):
            try:
                if load(d)["updated"] < cutoff:
                    shutil.rmtree(d, ignore_errors=True)
            except Exception:
                if d.stat().st_mtime < cutoff:
                    shutil.rmtree(d, ignore_errors=True)
        time.sleep(1800)


@app.on_event("startup")
def startup():
    (DATA / "jobs").mkdir(parents=True, exist_ok=True)
    # jobs interrupted by a restart: requeue
    for d in sorted((DATA / "jobs").glob("*")):
        try:
            job = load(d)
        except Exception:
            continue
        if job["state"] in ("queued", "running"):
            kind = "render" if (job.get("analyze") or {}).get("ok") and (d / "align.json").is_file() else "full"
            work.put((job["id"], kind))
    threading.Thread(target=worker, daemon=True).start()
    threading.Thread(target=janitor, daemon=True).start()
