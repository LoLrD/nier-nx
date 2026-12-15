#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
IMAGE="${DEVKITA64_IMAGE:-gtav-ultimate-build}"
NRO_PATH="${NRO_PATH:-sdmc:/switch/nier-nx/nier-nx.nro}"
NRO_ARGV="${NRO_ARGV:-$NRO_PATH}"
DEV_NRO_PATH="${DEV_NRO_PATH:-}"
PACKER="${PACKER:-$ROOT/tools/switch/build_forwarder.py}"
HBLOADER_URL="https://github.com/switchbrew/nx-hbloader.git"
HBLOADER_COMMIT="82b95122c5ae8dc059bf23893ba7623c72c86773"
SRC="$ROOT/out/forwarder/nx-hbloader"

docker info > /dev/null 2>&1 || { echo "the Docker daemon is not running" >&2; exit 1; }
docker image inspect "$IMAGE" > /dev/null 2>&1 || { echo "no Docker image $IMAGE: run tools/mac/build_switch.sh first" >&2; exit 1; }

if [[ ! -d "$SRC/.git" ]]; then
  mkdir -p "$(dirname "$SRC")"
  git clone -q "$HBLOADER_URL" "$SRC"
fi
git -C "$SRC" checkout -q --force "$HBLOADER_COMMIT"

python3 -I - "$SRC/source/main.c" "$NRO_PATH" "$NRO_ARGV" "$DEV_NRO_PATH" <<'PY'
import sys

path, nro, argv, dev = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
text = open(path).read()
edits = [
    ('#define DEFAULT_NRO "sdmc:/hbmenu.nro"', f'#define DEFAULT_NRO "{nro}"\n#define DEFAULT_ARGV "{argv}"'),
    ('        memcpy(g_nextArgv,    DEFAULT_NRO, sizeof(DEFAULT_NRO));',
     '        memcpy(g_nextArgv,    DEFAULT_ARGV, sizeof(DEFAULT_ARGV));'),
    ('    int fd = open(g_nextNroPath, O_RDONLY);',
     '    const bool from_romfs = strncmp(g_nextNroPath, "romfs:/", 7) == 0;\n'
     '    if (from_romfs && R_FAILED(romfsInit()))\n'
     '        diagAbortWithResult(MAKERESULT(Module_HomebrewLoader, 405));\n\n'
     '    int fd = open(g_nextNroPath, O_RDONLY);'),
    ('    close(fd);\n    fsdevUnmountAll();',
     '    close(fd);\n    fsdevUnmountAll();\n    if (from_romfs)\n        romfsExit();'),
    ('static char g_nextNroPath[512];', 'static char g_nextNroPath[512];\nstatic bool g_forwarded;'),
    ("    if (g_nextNroPath[0] == '\\0')\n    {",
     "    if (g_forwarded && g_nextNroPath[0] == '\\0')\n        svcExitProcess();\n\n"
     "    if (g_nextNroPath[0] == '\\0')\n    {"),
    ('    nroEntrypointTrampoline(&entries[0], -1, g_nroAddr);',
     '    g_forwarded = true;\n    nroEntrypointTrampoline(&entries[0], -1, g_nroAddr);'),
]
if dev:
    edits += [
        (f'#define DEFAULT_ARGV "{argv}"', f'#define DEFAULT_ARGV "{argv}"\n#define DEV_NRO "{dev}"'),
        ('    const bool from_romfs = strncmp(g_nextNroPath, "romfs:/", 7) == 0;\n',
         '    if (strcmp(g_nextNroPath, DEFAULT_NRO) == 0 && access(DEV_NRO, F_OK) == 0)\n'
         '        strcpy(g_nextNroPath, DEV_NRO);\n'
         '    const bool from_romfs = strncmp(g_nextNroPath, "romfs:/", 7) == 0;\n'),
    ]
for old, new in edits:
    if text.count(old) != 1:
        sys.exit(f"error: nx-hbloader {path} changed: {old!r} not found once")
    text = text.replace(old, new)
open(path, "w").write(text)
PY

docker run --rm -v "$ROOT:$ROOT" -w "$SRC" "$IMAGE" make -j4 > /dev/null
"${PYTHON:-python3}" "$PACKER" --loader "$SRC/hbl.nso" "$@"
