#!/usr/bin/env python3
import argparse
import hashlib
import io
import os
import struct
import sys
from pathlib import Path

from cryptography.hazmat.primitives.asymmetric import rsa
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_forwarder import (CNMT_CONTROL, CNMT_PROGRAM, CONTENT_CONTROL, CONTENT_META, CONTENT_PROGRAM,  # noqa: E402
                             EXEFS_HASH_BLOCK, META_HASH_BLOCK, ROOT, TITLE_ID, NcaBuilder, Nro, PackError, Romfs,
                             RomfsSource, build_cnmt, build_npdm, human, icon_bytes, load_keys, npdm_config, patch_nacp,
                             pfs0_bytes, pfs0_section, progress, romfs_section, write_nsp)

MARKER_NAME = "nier-nx-package.txt"
NRO_NAME = "nier-nx.nro"
SHADER_FILES = ("deko3d_glsl.bin", "deko3d_shaders.bin", "pipeline_list.bin")
ICON_CROP = (72, 0, 412, 320)


def skip_name(name):
    return name.startswith("._") or name in (".DS_Store", "Thumbs.db", "desktop.ini")


def collect_tree(base, prefix, romfs):
    for dirpath, dirnames, filenames in os.walk(base):
        dirnames[:] = sorted(d for d in dirnames if not skip_name(d))
        rel = os.path.relpath(dirpath, base)
        for name in sorted(filenames):
            if skip_name(name):
                continue
            host = os.path.join(dirpath, name)
            path = prefix + ("" if rel == "." else rel.replace(os.sep, "/") + "/") + name
            romfs.add(path, RomfsSource(os.path.getsize(host), path=host))


def stfs_file(package, wanted):
    first = (struct.unpack_from(">I", package, 0x340)[0] + 0xFFF) & ~0xFFF
    shift = 0 if (first >> 12) & 0xF == 0xB else 1

    def offset(block):
        backing = ((block + 0xAA) // 0xAA) << shift
        if block >= 0xAA:
            backing += ((block + 0x70E4) // 0x70E4) << shift
        if block >= 0x70E4:
            backing += 1 << shift
        return first + ((backing + block) << 12)

    table = offset(int.from_bytes(package[0x37E:0x381], "little"))
    for entry in range(table, table + 0x1000, 0x40):
        length = package[entry + 0x28] & 0x3F
        if not length:
            break
        if package[entry:entry + length].decode("ascii") != wanted:
            continue
        start = int.from_bytes(package[entry + 0x2F:entry + 0x32], "little")
        size = struct.unpack_from(">I", package, entry + 0x34)[0]
        blocks = (size + 0xFFF) >> 12
        return b"".join(package[offset(start + i):offset(start + i) + 0x1000] for i in range(blocks))[:size]
    raise PackError(f"{wanted} not found in the disc art package")


def disc_icon(game_root):
    art = Image.open(io.BytesIO(stfs_file((game_root / "nxeart").read_bytes(), "nxeslot.jpg"))).convert("RGB")
    return art.crop(ICON_CROP)


def file_sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as fh:
        for block in iter(lambda: fh.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def build_romfs(package, nro_path, nro, title_id):
    game_root = package / "game_root"
    if not (game_root / "default.xex").is_file():
        raise PackError(f"{game_root}/default.xex not found: give the folder the installer's zip unpacks to")
    romfs = Romfs()
    romfs.add(NRO_NAME, RomfsSource(len(nro.data), path=str(nro_path)))
    collect_tree(game_root, "game_root/", romfs)
    if (package / "dlc").is_dir():
        collect_tree(package / "dlc", "dlc/", romfs)
    if (package / "lang" / "ru" / "files.txt").is_file():
        collect_tree(package / "lang", "lang/", romfs)
    marker = [f"title_id={title_id:016x}", f"nro_sha256={hashlib.sha256(nro.data).hexdigest()}"]
    for name in SHADER_FILES:
        path = package / name
        if not path.is_file():
            raise PackError(f"{path} not found: make the package with the installer's shader compile")
        romfs.add(name, RomfsSource(path.stat().st_size, path=str(path)))
        marker.append(f"{name}={file_sha256(path)}")
    text = ("\n".join(marker) + "\n").encode()
    romfs.add(MARKER_NAME, RomfsSource(len(text), data=text))
    return romfs


def build(args, log=print):
    keys = load_keys(args.keys)
    nro = Nro(Path(args.nro).read_bytes())
    loader = Path(args.loader).read_bytes()
    if loader[:4] != b"NSO0":
        raise PackError(f"{args.loader} is not an NSO (build it with tools/mac/build_forwarder.sh)")
    if "nacp" not in nro.assets:
        raise PackError("the NRO has no NACP, build it with tools/mac/build_switch.sh")
    package = Path(args.package)
    icon = icon_bytes(Image.open(args.icon) if args.icon else disc_icon(package / "game_root"))

    sign_key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    modulus = sign_key.public_key().public_numbers().n.to_bytes(0x100, "big")
    npdm = build_npdm(npdm_config(args.title_id, "nier-nx"), modulus)
    exefs = pfs0_section(pfs0_bytes([("main", loader), ("main.npdm", npdm)]), EXEFS_HASH_BLOCK)

    romfs = build_romfs(package, args.nro, nro, args.title_id)
    log(f"RomFS: {romfs.count} files, {human(romfs.data_bytes)}")
    log("Pass 1/2: hashing the game data")
    program = NcaBuilder(keys, args.title_id, CONTENT_PROGRAM, [exefs, romfs_section(romfs, progress("hash", log))],
                         sign_key=sign_key)

    control_romfs = Romfs()
    nacp = patch_nacp(nro.assets["nacp"], args.name, args.version, args.title_id)
    control_romfs.add("control.nacp", RomfsSource(len(nacp), data=nacp))
    control_romfs.add("icon_AmericanEnglish.dat", RomfsSource(len(icon), data=icon))
    control = NcaBuilder(keys, args.title_id, CONTENT_CONTROL, [romfs_section(control_romfs)]).to_bytes()

    def make_meta(program_hash, control_hash):
        cnmt = build_cnmt(args.title_id, 0, [(program_hash, program.size, CNMT_PROGRAM),
                                             (control_hash, len(control), CNMT_CONTROL)])
        section = pfs0_section(pfs0_bytes([(f"Application_{args.title_id:016x}.cnmt", cnmt)]), META_HASH_BLOCK)
        return NcaBuilder(keys, args.title_id, CONTENT_META, [section]).to_bytes()

    log(f"NSP {args.name!r} ({args.title_id:016x}): cores 0-3, hbloader starting romfs:/{NRO_NAME}, the game inside")
    log("Pass 2/2: encrypting and writing")
    return write_nsp(Path(args.output), program, control, make_meta, log)


def main(argv=None):
    parser = argparse.ArgumentParser(description="Packs the port and the installer's package into one installable NSP")
    parser.add_argument("--keys", default=os.environ.get("SWITCH_PROD_KEYS", os.path.expanduser("~/.switch/prod.keys")))
    parser.add_argument("--nro", default=str(ROOT / "app" / "out" / "switch-release" / "renut.nro"))
    parser.add_argument("--loader", default=str(ROOT / "out" / "forwarder" / "nx-hbloader" / "hbl.nso"))
    parser.add_argument("--package", default=str(ROOT / "out" / "nsp_src" / "switch" / "nier-nx"))
    parser.add_argument("--output", default=str(ROOT / "out" / "nsp" / "nier-nx.nsp"))
    parser.add_argument("--icon")
    parser.add_argument("--name", default="NieR")
    parser.add_argument("--version", default="1.0.2")
    parser.add_argument("--title-id", type=lambda text: int(text, 16), default=TITLE_ID)
    args = parser.parse_args(argv)
    try:
        build(args)
    except PackError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
