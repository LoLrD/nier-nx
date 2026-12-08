#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CONSOLE_ENV="${CONSOLE_ENV:-$ROOT/tools/mac/console.env}"
[ -f "$CONSOLE_ENV" ] && source "$CONSOLE_ENV"
: "${SWITCH_IP:?SWITCH_IP is not set: write it to tools/mac/console.env}"
FTP_BASE="ftp://$SWITCH_IP:${FTP_PORT:-5000}"
SD_DIR="${SD_DIR:-/switch/nier-nx-ultimate}"
NRO="${NRO:-$ROOT/app/out/switch/renut.nro}"

ftp() { curl -sS --retry 3 --retry-delay 3 --retry-all-errors --user "${FTP_USER:-anonymous}:${FTP_PASS:-}" "$@"; }
put() { ftp --ftp-create-dirs -T "$1" "$FTP_BASE$SD_DIR/$2"; }
names() { ftp "$FTP_BASE${2:-$SD_DIR}/${1:+$1/}" -l | tr -d '\r' | sed 's#.*/##'; }
player_config() {
  local tmp="$ROOT/out/console_toml"
  mkdir -p "$tmp"
  rm -f "$tmp/player.toml"
  names 2> /dev/null | grep -qx nier.toml && ftp "$FTP_BASE$SD_DIR/nier.toml" -o "$tmp/player.toml"
  if [ -n "${PLAYER:-}" ]; then
    python3 "$ROOT/tools/mac/toml_overlay.py" "$tmp/player.toml" "$PLAYER" "$tmp/player_set.toml"
    mv "$tmp/player_set.toml" "$tmp/player.toml"
  fi
  python3 "$ROOT/tools/mac/toml_overlay.py" "$tmp/player.toml" "$ROOT/tools/mac/console/nier.toml" "$tmp/nier.toml"
  put "$tmp/nier.toml" nier.toml
}
check() {
  ftp --max-time 30 "$FTP_BASE/" -l > /dev/null \
    || { echo "no connection to $SWITCH_IP (console off, other IP, or sys-ftpd not running)" >&2; exit 1; }
}

case "${1:-}" in
  list)
    check
    echo "== $SD_DIR"; names "" "$SD_DIR" 2> /dev/null || true
    echo "== /switch/nier-nx"; names "" /switch/nier-nx 2> /dev/null || true
    ;;
  deploy)
    check
    put "$NRO" nier-ultimate.nro
    player_config
    echo "uploaded to $SD_DIR: nier-ultimate.nro, nier.toml with the test keys"
    ;;
  config)
    check
    player_config
    echo "uploaded to $SD_DIR: nier.toml with the test keys"
    ;;
  lang)
    LANG_OUT="$ROOT/out/lang/${2:-ru}"
    [ -f "$LANG_OUT/files.txt" ] || { echo "no $LANG_OUT/files.txt: run tools/lang/build.py ${2:-ru} first" >&2; exit 1; }
    check
    (cd "$LANG_OUT" && find . -type f | sed 's#^\./##') | while IFS= read -r file; do
      put "$LANG_OUT/$file" "lang/${2:-ru}/$file"
    done
    echo "uploaded to $SD_DIR/lang/${2:-ru}: the language pack"
    ;;
  collect)
    NAME="${2:?usage: console.sh collect NAME}"
    RUN="$ROOT/out/console_runs/$NAME"
    check
    mkdir -p "$RUN"
    logs=$(names logs | grep '^nier.*\.log$' | sort || true)
    [ -n "$logs" ] || { echo "no nier*.log in $SD_DIR/logs" >&2; exit 1; }
    for log in $logs; do
      ftp --max-time 300 "$FTP_BASE$SD_DIR/logs/$log" -o "$RUN/$log"
      ftp "$FTP_BASE/" -Q "DELE $SD_DIR/logs/$log" -o /dev/null
    done
    for dir in /atmosphere/crash_reports /atmosphere/fatal_reports; do
      ftp "$FTP_BASE$dir/" -l 2> /dev/null | tr -d '\r' | sed 's#.*/##' | grep -v '^\.*$' | sort > "$RUN/${dir##*/}.txt" || true
    done
    for log in $logs; do
      echo "== $log"
      python3 "$ROOT/tools/mac/gpu_report.py" "$RUN/$log"
      echo "shaders missing from the package: $(grep -c 'is in no GLSL package\|is not in the shader cache' "$RUN/$log" || true)"
    done
    captured=$(names shader_capture 2> /dev/null | grep -E '^(ps|vs)_[0-9a-f]{16}\.bin$' || true)
    if [ -n "$captured" ]; then
      mkdir -p "$RUN/shader_capture"
      for shader in $captured; do
        ftp "$FTP_BASE$SD_DIR/shader_capture/$shader" -o "$RUN/shader_capture/$shader"
      done
      echo "== shader_capture: $(echo "$captured" | wc -l | tr -d ' ') shaders to add to out/renut_shader_dump ($RUN/shader_capture)"
    fi
    ;;
  *)
    echo "usage: console.sh list | deploy | config | lang [LANGUAGE] | collect NAME" >&2
    exit 1
    ;;
esac
