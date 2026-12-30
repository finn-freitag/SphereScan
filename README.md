# SphereScan

Take 360° photos with your Android phone that cover the **whole sphere**: all around,
straight up and straight down. You follow points in space, SphereScan takes the photos
and joins them into one seamless image that you can look around in.

- **Guided capture**: points show where to look next, the photos are taken automatically
  as soon as the phone is on the point and still. The preview fills with what you have.
- **Freehand capture**: photograph what you like, in any order.
- **Stop whenever you want**: the image is made from the part you have covered. You can
  also continue a sphere later.
- **Clean results**: positions, focal length and lens distortion are calculated from the
  photos. Shifts of near objects are corrected, brightness is evened out, and the seams
  run where they are not visible, around people and moving things.
- **360° viewer**: drag, zoom, look around by moving the phone, little planet, automatic
  rotation, full screen.
- **Export**: JPEG or PNG that other apps recognise as a 360° photo, **six cube images**
  for 3D scenes, little planet, or the current view as a normal photo.
- **Also works with other photos**: open existing 360° images or stitch photos from the gallery.
- **Runs on the phone**. No account, no cloud. Optionally your own server does the work,
  with more photos and higher resolution.

## Install

Download the APK from the [latest release](../../releases/latest) and install it
(Android 10 or newer). The phone needs a gyroscope for guided capture.

## Taking good photos

1. **Turn around the phone, not the phone around you.** Keep it in the same place in the
   air and walk around it. This matters most when things are close (rooms, floor).
2. Start with a direction that has something interesting: it becomes the front.
3. Take neighbouring photos quickly when people or cars are moving.
4. The wide-angle lens needs far fewer photos, the main camera gives more detail.
5. Plain ceilings and walls are placed with the help of the motion sensors. Hold the
   phone still there.

If you are not happy with a result, *Stitch again* repeats the processing with the same
photos. *Straighten the horizon* and *Use this direction as the front* are in the viewer.

## The cube images

*Export → Cube* writes `front`, `right`, `back`, `left`, `top` and `bottom`. Placed as the
walls of a cube they show the whole sphere, without visible edges, to a camera in the
centre. As a ZIP file you also get `cube.obj` + `cube.mtl`, a ready-made cube for Blender,
Unity, Godot and others, and a `README.txt` with the placement:

| Image | Position of the wall (y up, front = −z) | Upper edge of the image points to |
|---|---|---|
| front | z = −1 | up |
| right | x = +1 | up |
| back | z = +1 | up |
| left | x = −1 | up |
| top | y = +1 | back |
| bottom | y = −1 | front |

All images are seen from the inside. Use a material without lighting ("unlit",
"emission") and set the texture wrap mode to *clamp*, otherwise thin lines can appear
along the edges.

## Processing on your own server (optional)

The server runs the same C++ pipeline as the app, only faster and without the memory
limits of a phone. The app uploads the photos, the server stitches them, the app
downloads the result.

```yaml
services:
  spherescan:
    image: ghcr.io/finn-freitag/spherescan-server:latest
    restart: unless-stopped
    ports:
      - "8080:8080"
    environment:
      SPHERESCAN_TOKEN: change-me # choose a long random token
    volumes:
      - spherescan-data:/data

volumes:
  spherescan-data:
```

```sh
docker compose up -d                          # start
docker compose pull && docker compose up -d   # update
```

Put it behind an HTTPS reverse proxy, then enter the URL and token in the app under
*Settings*.

| Variable | Default | Meaning |
|---|---|---|
| `SPHERESCAN_TOKEN` | *(empty)* | Bearer token required by the API (empty = no auth) |
| `SPHERESCAN_DATA` | `/data` | Job storage |
| `SPHERESCAN_JOB_TTL_HOURS` | `48` | Jobs are deleted after this time |
| `SPHERESCAN_MAX_IMAGES` | `400` | Photos per job |
| `SPHERESCAN_MAX_IMAGE_MB` | `60` | Size per photo |
| `SPHERESCAN_MAX_MEGAPIXELS` | `0` | Limit for the result (0 = resolution of the photos) |
| `SPHERESCAN_CACHE_MB` | `1024` | Source image cache while rendering |
| `SPHERESCAN_THREADS` | `0` | Worker threads (0 = all cores) |

The HTTP API is documented at the top of [`server/app.py`](server/app.py).

## How it works

1. **Matching**: SIFT features, searched where the motion sensors expect them, checked
   with a robust rotation fit.
2. **Alignment**: bundle adjustment of all directions, focal length and lens distortion,
   a second matching pass, then levelling with gravity and vertical lines.
3. **Parallax correction**: every overlap is compared with dense optical flow; a smooth
   warp per photo brings near things together.
4. **Photometry**: brightness and colour per photo, vignetting.
5. **Seams**: graph cuts find seams through places where the photos agree.
6. **Rendering**: multiband blending in tiles with bounded memory, filling of small gaps,
   360° metadata and a tile pyramid for the viewer.

## Building

**Core and command line tool** (C++17, OpenCV 4):

```sh
cmake -S core -B core/build -DCMAKE_BUILD_TYPE=Release
cmake --build core/build -j
core/build/spherescan-cli analyze manifest.json align.json
core/build/spherescan-cli render align.json '{"out": "sphere.jpg"}'
core/build/spherescan-cli cube '{"in": "sphere.jpg", "outDir": "cube"}'
```

The manifest lists the photos: `{"images": [{"path": "001.jpg", "focal35": 26}, ...]}`.
All options are described in [`json.hpp`](core/include/spherescan/json.hpp).

**Android app**: `gradle assembleRelease` in `android/` (Kotlin, Jetpack Compose, CameraX;
the core is built with the NDK and OpenCV from Maven).

**Server image**: `docker build -f server/Dockerfile -t spherescan-server .`

## Tests

`tools/ci_check.py` renders synthetic captures (perfect sphere, distorted lens without
sensors, room with parallax, aborted capture), stitches them and compares the results
with the original. `tools/server_test.py` tests a running server.

```sh
python3 tools/ci_check.py            # all cases
python3 tools/ci_check.py parallax   # one case
```

## Repository layout

| Path | Contents |
|---|---|
| `core/` | Stitching pipeline (library + `spherescan-cli`) |
| `android/` | Android app |
| `server/` | FastAPI processing server, Dockerfile |
| `tools/` | Synthetic test data, evaluation, checks |
