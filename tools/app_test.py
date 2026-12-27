#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Test the app's logic on this PC (tests/app_test.c): installing, power cuts, reading patches and Infinity's list, and the sign-in.

    app_test.py [--npln <NobodyPlaysLonelyNow folder>] [--kit <switch folder of the Infinity SDK>]
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from PIL import Image

import build_app
import make_patch
import rule_cases

OUT = build_app.OUT / "test"
MODULE = "exefs/subsdk4"
SAMPLE = build_app.ROOT / "tests" / "crossplay"   # written by Infinity's Identity: its list, the zip of the good entry, that one's picture, and entries whose seal is no good
SAMPLE_KEY = "ToZRB4exjjEQv6InFciHK6BXNs_kEqNI2jwVNW_rX-A"   # sealed them. It must never be in an app


def sealed(entry: dict, key: Ed25519PrivateKey, platform: str = "switch") -> dict:
    """The entry as the owner of `key` approves it."""
    e = entry.get
    text = f"infinity seal 1\n{platform}\n{e('app')}\n{e('version')}\n{e('sha256')}  {e('size')}  {e('gameId')}\n"
    return {**entry, "seal": make_patch.b64(key.sign(text.encode()))}


def make_zip(name: str, files: list[tuple[str, bytes]]) -> Path:
    path = OUT / "files" / name
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for file, data in files:
            z.writestr(file, data)
    return path


def make_files() -> Ed25519PrivateKey:
    """Everything that the test reads. Returns the key that sealed its list."""
    one = make_zip("one.zip", [("README.txt", b"hello"), ("patch.json", b"{}"), (MODULE, b"module one"), ("romfs/infinity/list.txt", b"list")])
    make_zip("two.zip", [(MODULE, b"module two")])
    make_zip("login.zip", [(MODULE, b"x"), ("romfs/infinity/LOGIN.txt", b"x")])
    make_zip("climbs.zip", [(MODULE, b"x"), ("exefs/../../../../../evil", b"x")])
    make_zip("elsewhere.zip", [(MODULE, b"x"), ("bootloader/hekate_ipl.ini", b"x")])
    make_zip("othergame.zip", [("atmosphere/contents/0100ABCD00020000/exefs/subsdk4", b"x")])
    make_zip("cheats.zip", [("cheats/x.txt", b"x")])
    make_zip("empty.zip", [("README.txt", b"hello"), ("patch.json", b"{}")])
    make_zip("file.zip", [(MODULE, b"x"), ("romfs/a", b"x")])
    make_zip("folder.zip", [(MODULE, b"x"), ("romfs/a/b", b"x")])
    make_zip("twice.zip", [("romfs/a.txt", b"x"), ("romfs/A.txt", b"y")])
    # What the app must never put beside a game: its program, its permissions, code of another kind, and names that the card takes for others.
    for name, file in {"npdm": "exefs/main.npdm", "main": "exefs/main", "rtld": "exefs/rtld", "sdk": "exefs/sdk", "ten": "exefs/subsdk10", "capitals": "exefs/SUBSDK4",
                       "under": "exefs/subsdk4/x", "nro": "romfs/a.nro", "nrr": "romfs/.nrr/a.NRR", "nso": "romfs/x.nso", "login-dot": "romfs/infinity/login.txt.", "server": "romfs/infinity/Server.txt",
                       "login-space": "romfs/infinity/login.txt ", "folder-dot": "romfs/infinity./login.txt", "folder-space": "romfs/ infinity/x", "stream": "romfs/a?b",
                       "accent": "romfs/\u00e9.txt", "long": "romfs/" + "a" * 117}.items():
        make_zip(f"{name}.zip", [(MODULE, b"x"), (file, b"x")])
        if make_patch.allowed(file):
            sys.exit(f"app_test: make_patch.py would take {file!r}")
    data = one.read_bytes()
    (OUT / "files" / "cut.zip").write_bytes(data[:len(data) // 2])
    stored = OUT / "files" / "crc.zip"
    with zipfile.ZipFile(stored, "w", zipfile.ZIP_STORED) as z:
        z.writestr(MODULE, b"module one")
    stored.write_bytes(stored.read_bytes().replace(b"module one", b"module 0ne"))

    key, other = Ed25519PrivateKey.generate(), Ed25519PrivateKey.generate()
    good = {"infinity_patch": 1, "name": "Example\u00e9MP", "version": "1.2.0", "game_id": "0100abcd00010000", "game_versions": ["4.0.1", "4.0.2"], "login": True}
    files = {MODULE: b"module one", "romfs/a.txt": b"a", "README.txt": b"hello"}

    def patch(name: str, manifest: dict = good, signer: Ed25519PrivateKey | None = None) -> dict[str, bytes]:
        make_patch.write(OUT / "files" / name, manifest, files, signer)
        with zipfile.ZipFile(OUT / "files" / name) as z:
            return {n: z.read(n) for n in z.namelist()}

    signed = patch("signed.zip", signer=key)
    patch("servers.zip", {**good, "servers": "examplemp"}, key)
    foreign = patch("otherkey.zip", signer=other)
    make_zip("unsigned.zip", [("patch.json", json.dumps({k: v for k, v in good.items() if k != "login"}).encode()), ("exefs/", b""), (MODULE, b"module one")])
    touched = {
        "changed": {**signed, MODULE: b"module 0ne"},
        "added": {**signed, "exefs/main.npdm": b"x"},
        "missing": {k: v for k, v in signed.items() if k != "romfs/a.txt"},
        "renamed": {("romfs/b.txt" if k == "romfs/a.txt" else k): v for k, v in signed.items()},
        "manifest": {**signed, "patch.json": signed["patch.json"].replace(b"1.2.0", b"1.3.0")},
        "key": {**signed, "patch.sig": foreign["patch.sig"].split(b"\n")[0] + b"\n" + signed["patch.sig"].split(b"\n")[1] + b"\n"},
        "garbage": {**signed, "patch.sig": b"hello"},
    }
    for name, content in touched.items():
        make_zip(f"s-{name}.zip", list(content.items()))
    wrong = {
        "format": {**good, "infinity_patch": 2, "name": ["something", "else"]}, "name": {**good, "name": ""}, "lines": {**good, "name": "x\nfile=" + "0" * 64 + " config/x"},
        "version": {**good, "version": "1.2"}, "plus": {**good, "version": "1.2.0+1"}, "game": {**good, "game_id": "0100ABCD0001"}, "climbs": {**good, "game_id": "../../../../../x"},
        "versions": {k: v for k, v in good.items() if k != "game_versions"}, "many": {**good, "game_versions": [f"1.0.{i}" for i in range(9)]},
        "lines2": {**good, "game_versions": ["1.0\nstate=x"]}, "login": {**good, "login": "yes"}, "servers": {**good, "servers": "../x"}, "servers2": {**good, "servers": ["examplemp"]}, "servers3": {**good, "servers": "a" * 25},
    }
    for name, manifest in wrong.items():
        patch(f"f-{name}.zip", manifest)
    make_zip("f-none.zip", [(MODULE, b"x")])
    make_zip("f-text.zip", [("patch.json", b"hello"), (MODULE, b"x")])
    (OUT / "files" / "page.html").write_text("<html>the page that shows the zip</html>")
    seal = Ed25519PrivateKey.generate()
    make_list(signed["patch.sig"].split()[0].decode(), (OUT / "files" / "signed.zip").read_bytes(), seal)
    make_pictures()
    return seal


def make_list(signer: str, data: bytes, seal: Ed25519PrivateKey) -> None:
    """Infinity's list, as the documentation of Infinity's Identity describes it, with entries beside the good ones that must be left out."""
    good = {"state": "ok", "app": "examplemp", "name": "Example\u00e9MP", "about": "One line.\nAnd another", "developer": "Some Body", "verified": True, "picture": "a" * 64,
            "gameId": "0100abcd00010000", "gameVersions": ["4.0.2", "4.0.1"], "version": "1.2.0", "patchFormat": 1, "url": "https://files.example/examplemp-1.2.0.zip",
            "size": len(data), "sha256": hashlib.sha256(data).hexdigest(), "signer": signer, "login": True, "approved": 1798070400}
    second = {**good, "gameId": "0100ABCD00020000", "servers": "", "verified": False, "picture": "", "login": False, "about": "", "somethingNew": {"a": [1, 2]}}
    # (their seals are good: it is the other rule that leaves them out)
    bad = [sealed({**good, "app": f"bad{i}", **change}, seal) for i, change in enumerate((
        {"patchFormat": 2}, {"state": "resting"}, {"url": "http://files.example/x.zip"}, {"url": "https://good.example@bad.example/x.zip"}, {"sha256": "A" * 64}, {"sha256": "a" * 63},
        {"sha256": None}, {"signer": ""}, {"signer": "abc"}, {"size": 0}, {"size": 65 << 20}, {"size": "12"}, {"gameId": "0100"}, {"gameVersions": []}, {"gameVersions": ["1\nstate=x"]},
        {"gameVersions": [str(i) for i in range(9)]}, {"version": "1"}, {"version": "1.0.0+2"}, {"name": ""}, {"name": "a\nfile=x"}, {"login": "yes"}, {"app": "../devices"}, {"app": ""}, {"gameId": None}, {"gameId": 7}, {"servers": "Example"}, {"servers": 1}, {"app": "third_mp-1"}, {"app": "-third"}, {"app": "third-"}, {"app": "third--mp"}, {"app": "ab"}, {"app": "a" * 25}, {"app": "Capitals"}))]
    fine = sealed({**good, "app": "unsealed"}, seal)
    unsealed = [{k: v for k, v in fine.items() if k != "seal"}, *({**fine, **change} for change in (
        {"seal": None}, {"seal": 7}, {"seal": fine["seal"] + "A"}, {"seal": fine["seal"][:-1]}, {"seal": fine["seal"] + "="}, {"seal": " " + fine["seal"][1:]},
        {"version": "1.2.1"}, {"size": len(data) + 1}, {"sha256": "0" * 64}, {"gameId": "0100ABCD00010000"}, {"app": "unsealed2"})),
                sealed({**good, "app": "unsealed"}, Ed25519PrivateKey.generate()), sealed({**good, "app": "unsealed"}, seal, "pc"),
                # Without a seal: the first is taken while none is needed, the others never.
                {**fine, "seal": "", "app": "noseal"}, *({**fine, "seal": "", "app": "noseal2", **change} for change in (
                    {"app": "Capitals"}, {"app": "ab"}, {"app": "a" * 25}, {"app": "no_seal"}, {"version": "1.0.0+2"}, {"sha256": "A" * 64}, {"signer": ""}, {"url": "http://files.example/x.zip"}, {"size": 0}))]
    homebrew = {k: v for k, v in good.items() if k != "gameId"} | {"app": "homebrewmp", "kind": "homebrew"}   # one that this app doesn't know yet
    gone = [{"state": "withdrawn", "scope": "version", "app": "backmp", "name": "BackMP", "gameId": "0100ABCD00010000", "sha256": ["b" * 64, "c" * 64, "x"], "reason": "It breaks saved games."},
            {"state": "paused", "scope": "app", "app": "pausedmp", "name": "PausedMP", "reason": "Later."}, {"state": "withdrawn", "scope": "app", "app": "gonemp", "name": "GoneMP", "reason": "Asked to."},
            {"state": "withdrawn", "app": "noscope", "name": "X", "reason": "x"}, {"state": "withdrawn", "scope": "planet", "app": "scope", "name": "X", "reason": "x"}]
    twice = {**good, "version": "9.0.0"}
    fresh = {**good, "app": "third-mp1", "name": "Third"}
    good, second, twice, fresh, homebrew = (sealed(e, seal) for e in (good, second, twice, fresh, homebrew))
    whole = {"format": 1, "platform": "switch", "patches": [good, homebrew, second, *bad, *unsealed, *gone, twice, 7, "x", None, [], fresh], "later": True}
    (OUT / "files" / "list.json").write_text(json.dumps(whole), encoding="utf-8")
    # An app under the name it had and the one it has now.
    both = [sealed({**good, "servers": "examplemp"}, seal), sealed({**good, "app": "example-mp", "version": "1.3.0", "servers": "example-mp"}, seal),
            {"state": "paused", "scope": "app", "app": "examplemp", "name": "ExampleMP", "reason": "Moved."},
            {"state": "withdrawn", "scope": "version", "app": "examplemp", "name": "ExampleMP", "gameId": "0100ABCD00010000", "sha256": ["b" * 64], "reason": "It breaks saved games."}]
    for name, entries in (("both-old-first", both), ("both-new-first", both[::-1])):
        (OUT / "files" / f"{name}.json").write_text(json.dumps({"format": 1, "platform": "switch", "patches": entries}), encoding="utf-8")
    for path in SAMPLE.iterdir():
        shutil.copy(path, OUT / "files" / f"sample-{path.name}")
    long_ = {"format": 1, "platform": "switch", "patches": [sealed({**good, "app": f"app{i}", "about": "x" * 300, "gameId": "0100ABCD00010000" if i % 10 == 9 else "0100ABCD00090000"}, seal) for i in range(3000)]}
    (OUT / "files" / "long.json").write_text(json.dumps(long_), encoding="utf-8")


def make_pictures() -> None:
    def save(name: str, size: tuple[int, int], mode: str = "RGBA", kind: str = "PNG") -> bytes:
        out = io.BytesIO()
        Image.new(mode, size).save(out, kind)
        (OUT / "files" / name).write_bytes(out.getvalue())
        return out.getvalue()
    good = save("p-good.png", (256, 256))
    save("p-large.png", (512, 512))
    save("p-wide.png", (256, 255))
    save("p-deep.png", (256, 256), "I;16")
    save("p-jpeg.png", (256, 256), "RGB", "JPEG")
    (OUT / "files" / "p-short.png").write_bytes(good[:30])


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--npln", default=str(build_app.NPLN))
    ap.add_argument("--kit", default=str(rule_cases.KIT))
    a = ap.parse_args()
    if OUT.exists():
        shutil.rmtree(OUT)
    (OUT / "files").mkdir(parents=True)
    seal = make_files()
    rules = rule_cases.make(OUT / "files" / "rules", Path(a.kit))
    (OUT / "files" / "rules.txt").write_text("".join(f"{r['file']} {int(r['app'])}\n" for r in rules), encoding="ascii", newline="\n")
    if build_app.SEAL_KEYS != list(dict.fromkeys(build_app.SEAL_KEYS)) or not build_app.SEAL_KEYS or SAMPLE_KEY in build_app.SEAL_KEYS:
        sys.exit("app_test: build_app.py's SEAL_KEYS are wrong")
    # Two keys, as while one is being changed for another: Identity's samples are by the second.
    (OUT / "inf_build.h").write_text(build_app.seal_keys([make_patch.public(seal), SAMPLE_KEY], "seal_needed") + f'extern int seal_needed;\n#define SAMPLE_KEY "{SAMPLE_KEY}"\n#define RELEASE_KEY "{build_app.SEAL_KEYS[0]}"\n')
    exe = OUT / "app_test.exe"
    core = Path(a.npln) / "mod-core" / "src"
    source = build_app.ROOT / "app" / "source"
    subprocess.run([str(build_app.ZIG), "cc", "-O1", "-g", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
                    "-DINF_TEST_BUILD", "-include", str(OUT / "inf_build.h"), "-I", str(core), "-I", str(source), str(build_app.ROOT / "tests" / "app_test.c"),
                    *(str(source / f) for f in ("fsx.c", "install.c", "patch.c", "list.c", "names.c", "account.c", "server.c", "seal.c")),
                    *(str(core / f) for f in build_app.CORE_LOGIC), "-o", str(exe)], check=True)
    env = {**os.environ, "APP_TEST_DIR": (OUT / "cards").as_posix(), "APP_TEST_FILES": (OUT / "files").as_posix()}
    code = subprocess.run([str(exe)], env=env).returncode
    if not code:
        shutil.rmtree(OUT)
    return code


if __name__ == "__main__":
    sys.exit(main())
