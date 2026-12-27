#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Build the Infinity app for the console into build/app/Infinity.nro.

    build_app.py --identity <address> --app-key <key>
    build_app.py --identity <address> --test [--app-key <key>] [--link-start <address>]

--app-key names this app to the network: it is a program in the settings of the network's Identity. Without it nobody can sign in.

--test makes a build for the home network: only that one takes http:// addresses, and only at private ones. Every other build
refuses anything but https://. The app knows no patches: players add them by their links (docs/patches.md). --link-start is what
a --test build's keyboard starts with, so that less has to be typed.

Needs devkitPro in C:\\devkitPro (or DEVKITPRO_WIN) with switch-dev, switch-curl, switch-sdl2, switch-sdl2_ttf and
switch-sdl2_image, and Python 3.12 with `cryptography`. The shared code comes from NobodyPlaysLonelyNow's mod-core, the submodule npln (--npln).
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import web_roots

ROOT = Path(__file__).resolve().parent.parent
SOURCE = ROOT / "app" / "source"
OUT = ROOT / "build" / "app"
NPLN = ROOT / "npln"
# The tests on a PC are built with Zig 0.15: ZIG, or the one in PATH.
ZIG = Path(os.environ.get("ZIG") or shutil.which("zig") or Path.home() / "tools" / "zig-x86_64-windows-0.15.2" / "zig.exe")
DKP = Path(os.environ.get("DEVKITPRO_WIN", r"C:\devkitPro"))
VERSION = "0.1.0"
# The public halves of the keys that seal what Infinity approves (app/source/seal.h). A new key comes in beside the old one, which leaves once
# everything is sealed anew. The private half is with the owner alone, on no server.
SEAL_KEYS = ["qPZF8q1NfBZGpqx4O4G2LgqG2gxF2IuK7NbbHZ9TlOM"]
# Whether the app takes sealed patches only. Off since 2026-12-25: Infinity approves nothing for now, so its list comes without seals, and the
# app warns about community mods instead. A seal that is there has to be good in any case.
SEAL_NEEDED = False
CORE_LOGIC = ["online/nx_json.c", "updater/upd_crypto.c", "updater/upd_semver.c", "updater/upd_zip.c"]
CORE_UI = ["infinity/inf_qr.c", "third_party/qrcodegen.c"]
ARCH = ["-march=armv8-a+crc+crypto", "-mtune=cortex-a57", "-mtp=soft", "-fPIE"]


def fail(text: str) -> None:
    sys.exit(f"app: {text}")


def run(cmd: list, **more) -> str:
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, **more)
    if r.returncode:
        fail(f"failed: {' '.join(str(c) for c in cmd[:3])} ...\n{r.stdout}{r.stderr}")
    return r.stdout + r.stderr


def static_libs(names: list[str]) -> list[str]:
    """What `pkg-config --static --libs` says. It is read from the .pc files here, so nothing more has to be installed."""
    folder, seen, out = DKP / "portlibs/switch/lib/pkgconfig", set(), []

    def visit(name: str) -> None:
        if name in seen:
            return
        seen.add(name)
        path = folder / f"{name}.pc"
        if not path.is_file():
            fail(f"{path} is missing: install the package that has it")
        values, fields = {}, {}
        for line in path.read_text(encoding="utf-8").splitlines():
            if m := re.match(r"(\w+)=(.*)", line):
                values[m[1]] = m[2].strip()
            elif m := re.match(r"([\w.]+):\s*(.*)", line):
                fields[m[1]] = m[2]

        def filled(text: str) -> str:
            while m := re.search(r"\$\{(\w+)\}", text):
                text = text.replace(m[0], values.get(m[1], ""))
            return text.replace("/opt/devkitpro", DKP.as_posix())

        out.extend(filled(fields.get("Libs", "") + " " + fields.get("Libs.private", "")).split())
        for need in re.split(r"[,\s]+(?![<>=\d])", filled(fields.get("Requires", "") + " " + fields.get("Requires.private", "")).strip()):
            if need := re.split(r"[<>=\s]", need)[0]:
                visit(need)

    for name in names:
        visit(name)
    # A lib is needed after everything that uses it: only its last place counts.
    return [flag for i, flag in enumerate(out) if flag not in out[i + 1:]]

def seal_keys(keys: list[str], needed: str = str(int(SEAL_NEEDED))) -> str:
    """The lines for the C code. needed: a C expression."""
    for key in keys:
        if not re.fullmatch(r"[A-Za-z0-9_-]{43}", key):
            fail(f"{key!r} is no seal key: 32 bytes as base64url, without padding")
    return f"#define INF_SEAL_KEYS {', '.join(json.dumps(k) for k in keys)}\n#define INF_SEAL_NEEDED {needed}\n"


def check_sources() -> None:
    """Certificate checks can't be turned off, not even by accident."""
    for path in SOURCE.glob("*.c"):
        if re.search(r"SSL_VERIFY(PEER|HOST)\s*,\s*0", path.read_text(encoding="utf-8")):
            fail(f"{path.name} turns certificate checks off")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--identity", required=True)
    ap.add_argument("--link-start", default="https://")
    ap.add_argument("--directory", default="https://beholder.infinitymp.dev", help="where the games' servers are listed")
    ap.add_argument("--app-key", default="")
    ap.add_argument("--site", default="infinitymp.dev", help="where players look after their account, as the app tells them")
    ap.add_argument("--seal-key", action="append", help="the seals to take are by this key (--test only)")
    ap.add_argument("--test", action="store_true")
    ap.add_argument("--npln", default=str(NPLN))
    a = ap.parse_args()
    if not a.test and not a.identity.startswith("https://"):
        fail("only a --test build takes http:// addresses")
    if not a.test and not a.directory.startswith("https://"):
        fail("only a --test build takes http:// addresses")
    if not a.test and a.link_start != "https://":
        fail("the public app knows nobody's patches: --link-start is for a --test build")
    if not a.test and not re.fullmatch(r"app_[a-z0-9]{3,24}_[0-9a-f]{24}", a.app_key):
        fail("--app-key is missing or isn't one (app_<id>_<24 hex digits>): players couldn't sign in with this build")
    if a.seal_key and not a.test:
        fail("the public app takes no seal but the owner's: --seal-key is for a --test build")
    gcc, core = DKP / "devkitA64/bin/aarch64-none-elf-gcc.exe", Path(a.npln) / "mod-core/src"
    if not core.is_dir():
        fail(f"{core} is missing: git submodule update --init")
    if not gcc.is_file():
        fail(f"devkitPro is not in {DKP}")
    check_sources()
    (OUT / "obj").mkdir(parents=True, exist_ok=True)

    defines = {"INF_VERSION": VERSION, "INF_IDENTITY": a.identity.rstrip("/"), "INF_DIRECTORY": a.directory.rstrip("/"), "INF_LINK_START": a.link_start,
               "INF_APP_KEY": a.app_key, "INF_SITE": a.site, "NPLN_PRODUCT_ID": "infinity-switch", "NPLN_PRODUCT_NAME": "Infinity"}
    (OUT / "inf_build.h").write_text("".join(f"#define {k} {json.dumps(v)}\n" for k, v in defines.items())
                                     + seal_keys(a.seal_key or SEAL_KEYS) + ("#define INF_TEST_BUILD 1\n" if a.test else ""), encoding="ascii")
    port = DKP / "portlibs/switch"
    flags = [*ARCH, "-g", "-O2", "-std=gnu11", "-Wall", "-Wextra", "-Wno-format-truncation", "-ffunction-sections", "-fdata-sections", "-D__SWITCH__",
             f"-ffile-prefix-map={ROOT}=.", f"-ffile-prefix-map={Path(a.npln)}=npln",
             "-include", OUT / "inf_build.h", "-I", SOURCE, "-I", core, "-I", DKP / "libnx/include", "-I", port / "include",
             "-I", port / "include/SDL2"]
    jobs = [(f, [*flags, "-Werror"]) for f in sorted(SOURCE.glob("*.c"))] + [(core / f, flags) for f in CORE_LOGIC + CORE_UI]

    def compile_one(job: tuple[Path, list]) -> Path:
        obj = OUT / "obj" / (job[0].stem + ".o")
        text = run([gcc, *job[1], "-c", job[0], "-o", obj])
        if text.strip():
            print(text)
        return obj

    with ThreadPoolExecutor(8) as pool:
        objects = list(pool.map(compile_one, jobs))
    elf, nacp, nro = OUT / "Infinity.elf", OUT / "Infinity.nacp", OUT / "Infinity.nro"
    libs = static_libs(["SDL2_ttf", "SDL2_image", "sdl2", "libcurl"])
    run([DKP / "devkitA64/bin/aarch64-none-elf-g++.exe", f"-specs={(DKP / 'libnx/switch.specs').as_posix()}", *ARCH, "-g", "-Wl,--gc-sections",
         *objects, "-L", port / "lib", "-L", DKP / "libnx/lib", "-Wl,--start-group", *libs, "-lnx", "-lm", "-Wl,--end-group", "-o", elf],
        env={**os.environ, "DEVKITPRO": DKP.as_posix()})
    romfs = OUT / "romfs"
    shutil.rmtree(romfs, ignore_errors=True)
    shutil.copytree(ROOT / "app/romfs", romfs)
    roots = web_roots.certificates(web_roots.ROOTS.read_bytes())
    (romfs / "authorities.pem").write_bytes(b"".join(c.public_bytes(web_roots.serialization.Encoding.PEM) for c in roots))
    tools = DKP / "tools/bin"
    run([tools / "nacptool.exe", "--create", "Infinity", "InfinityMP", VERSION + (" test" if a.test else ""), nacp])
    run([tools / "elf2nro.exe", elf, nro, f"--icon={ROOT / 'app/icon.jpg'}", f"--nacp={nacp}", f"--romfsdir={romfs}"])
    if mine := [w for w in (str(Path.home()), Path.home().as_posix()) if w.lower().encode() in nro.read_bytes().lower()]:
        nro.unlink()
        fail(f"the app had a path of this computer in it: {mine[0]}")
    libnx = run([DKP / "msys2/usr/bin/pacman.exe", "-Q", "libnx"]).split()[-1]
    print(f"app: {nro} ({nro.stat().st_size} bytes), {'TEST BUILD, home network only' if a.test else 'release'}, libnx {libnx}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
