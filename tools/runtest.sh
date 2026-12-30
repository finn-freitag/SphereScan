#!/bin/bash
# Usage: runtest.sh DIR...   stitches synthetic captures and compares them with the ground truth.
# WIDTH=4096 RENDER='"fill":"none"' can be set.
T=$(cd "$(dirname "$0")" && pwd); CLI=$T/../core/build/spherescan-cli
LIM="env"; command -v run-limited >/dev/null && LIM="run-limited -m ${MEM:-3G} -- env"
for d in "$@"; do
  mkdir -p "$d/debug"
  $LIM SPS_DEBUG="$d/debug" "$CLI" analyze "$d/manifest.json" "$d/align.json" > "$d/analyze.log" 2> "$d/analyze.err"
  cat "$d/analyze.err"; sed -n 's/^RESULT //p' "$d/analyze.log"
  $LIM SPS_DEBUG="$d/debug" "$CLI" render "$d/align.json" "{\"out\":\"$d/result.jpg\",\"preview\":\"$d/preview.jpg\",\"tiles\":\"$d/result.spht\",\"width\":${WIDTH:-4096}${RENDER:+,$RENDER}}" > "$d/render.log" 2> "$d/render.err"
  cat "$d/render.err"; sed -n 's/^RESULT //p' "$d/render.log" | tee "$d/render.json"
  python3 "$T/evaluate.py" "$d/result.jpg" "$d/render.json" "$d" "$d/diff.jpg"
done
