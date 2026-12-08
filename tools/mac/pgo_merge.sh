#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
IMAGE="${DEVKITA64_IMAGE:-gtav-ultimate-build}"
STREAMS="${1:?usage: tools/mac/pgo_merge.sh STREAMS_FOLDER [PROFILE_FOLDER]}"
OUT="${2:-$ROOT/pgo-inplace}"
STREAMS="$(cd "$STREAMS" && pwd)"

shopt -s nullglob
files=("$STREAMS"/banjo_pgo_*.stream)
[ ${#files[@]} -gt 0 ] || { echo "no banjo_pgo_*.stream in $STREAMS" >&2; exit 1; }
mkdir -p "$OUT"
gcda=("$OUT"/*.gcda)
[ ${#gcda[@]} -eq 0 ] || { echo "$OUT already has .gcda files: move them aside first (merge-stream adds to them)" >&2; exit 1; }

docker info > /dev/null 2>&1 || { echo "the Docker daemon is not running" >&2; exit 1; }
for stream in "${files[@]}"; do
  echo "merging $(basename "$stream")"
  docker run --rm -v "$ROOT:$ROOT" -v "$STREAMS:$STREAMS" -w "$ROOT" "$IMAGE" \
    /opt/devkitpro/devkitA64/bin/aarch64-none-elf-gcov-tool merge-stream "$stream"
done
gcda=("$OUT"/*.gcda)
[ ${#gcda[@]} -gt 0 ] || { echo "no .gcda file in $OUT after merging: the streams name another folder" >&2; exit 1; }
"${PYTHON:-python3}" "$ROOT/tools/pgo_summary.py" "$OUT" "${#files[@]}"
echo "${#files[@]} session(s) merged into ${#gcda[@]} file(s) in $OUT"
