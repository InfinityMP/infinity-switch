#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Patches that test the rules for a patch's zip: what the console's app takes, and what Infinity's site does.

    rule_cases.py <folder> [--kit <switch folder of the Infinity SDK>]

Writes the zips, and cases.json: for each file whether the site and the app should take it, and why it is there. They are packed and signed by the
kit's own tools/patch.py. tools/app_test.py runs them all through the app's code. "site" is what the site's code says when it is read
(and rust/identity/src/crossplay.rs in Identity's repository), for an app with the short name "examplemp".
"""
from __future__ import annotations

import argparse
import json
import re
import struct
import sys
import warnings
import zipfile
import zlib
from pathlib import Path

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

KIT = Path(__file__).resolve().parent.parent / "infinity-sdk" / "switch"
MODULE = "exefs/subsdk4"
GOOD = {"infinity_patch": 1, "name": "Example MP", "version": "1.2.0", "game_id": "0100ABCD00010000", "game_versions": ["4.0.1"], "login": True, "servers": "examplemp"}
CODE = b"module one " * 40


class Cases:
    def __init__(self, out: Path, kit: Path) -> None:
        sys.dont_write_bytecode = True
        sys.path.insert(0, str(kit / "tools"))
        import patch
        self.patch, self.out, self.key, self.all = patch, out, Ed25519PrivateKey.from_private_bytes(bytes(range(32))), []

    def add(self, name: str, site: bool, app: bool, why: str, manifest: dict | bytes | None = None, files: dict[str, bytes] | None = None, change=None, signed: bool = True) -> None:
        """`manifest`: what differs from GOOD (None takes a field away), or the whole text. `change`: what is done to the finished zip."""
        path = self.out / f"{name}.zip"
        text = manifest if isinstance(manifest, bytes) else json.dumps({k: v for k, v in {**GOOD, **(manifest or {})}.items() if v is not None}, indent=1, ensure_ascii=False).encode() + b"\n"
        data = self.patch.pack(path, {"patch.json": text, **({MODULE: CODE} if files is None else files)}, self.key if signed else None)
        if change:
            path.write_bytes(change(data))
        self.note(name, site, app, why)

    def note(self, name: str, site: bool, app: bool, why: str) -> None:
        self.all.append({"file": f"{name}.zip", "site": site, "app": app, "why": why})

    def packed(self, name: str, site: bool, app: bool, why: str, write) -> None:
        """The same good patch, but its zip is written by `write(ZipFile, name, data)`."""
        files = {"patch.json": json.dumps(GOOD).encode(), MODULE: CODE, "romfs/empty.bin": b""}
        files["patch.sig"] = self.patch.signature(files, self.key)
        with warnings.catch_warnings(), zipfile.ZipFile(self.out / f"{name}.zip", "w", zipfile.ZIP_DEFLATED) as z:
            warnings.simplefilter("ignore")   # a name that is there twice is meant
            for file, data in files.items():
                write(z, file, data)
        self.note(name, site, app, why)


def places(data: bytes) -> tuple[list[int], list[int], int]:
    """Where the zip has the headers of its files, the entries of its list, and its end."""
    end = len(data) - 22
    count, _size, at = struct.unpack_from("<HII", data, end + 10)
    entries, heads = [], []
    for _ in range(count):
        entries.append(at)
        heads.append(struct.unpack_from("<I", data, at + 42)[0])
        at += 46 + sum(struct.unpack_from("<HHH", data, at + 28))
    return heads, entries, end


def patched(where, value: bytes):
    """Writes `value` at `where(heads, entries, end)`."""
    def change(data: bytes) -> bytes:
        at = where(*places(data))
        return data[:at] + value + data[at + len(value):]
    return change


def in_front(data: bytes) -> bytes:
    """Something before the first file, with every place in the zip moved to match: a program that unpacks itself looks like that."""
    more, out = b"#!/bin/sh\n", bytearray(data)
    _heads, entries, end = places(data)
    for at in entries:
        struct.pack_into("<I", out, at + 42, struct.unpack_from("<I", data, at + 42)[0] + len(more))
    struct.pack_into("<I", out, end + 16, struct.unpack_from("<I", data, end + 16)[0] + len(more))
    return more + bytes(out)


def squeeze(level: int, plan: int):
    """Packs a file with zlib's own plans: other packers write such data too."""
    def write(z: zipfile.ZipFile, name: str, data: bytes) -> None:
        packer = zlib.compressobj(level, zlib.DEFLATED, -15, 9, plan)
        body = packer.compress(data) + packer.flush()
        info = zipfile.ZipInfo(name, (2020, 1, 1, 0, 0, 0))
        info.compress_type, info.CRC, info.compress_size, info.file_size, info.header_offset = zipfile.ZIP_DEFLATED, zlib.crc32(data), len(body), len(data), z.fp.tell()
        z.fp.write(info.FileHeader() + body)
        z.start_dir = z.fp.tell()
        z.filelist.append(info)
        z.NameToInfo[name] = info
        z._didModify = True
    return write


def make(out: Path, kit: Path = KIT) -> list[dict]:
    out.mkdir(parents=True, exist_ok=True)
    c = Cases(out, kit)
    yes, no = True, False
    raw = lambda **more: json.dumps({**GOOD, **more}).encode()

    # ---- Both take these: as much as is allowed, and what other packers write.
    c.add("plain", yes, yes, "as the kit makes it")
    c.add("papers", yes, yes, "README.txt and LICENSE.txt aren't installed", files={MODULE: CODE, "README.txt": b"hello", "LICENSE.txt": b"x" * 50_000})
    c.add("name-longest", yes, yes, "63 bytes, with an accent", {"name": "\u00c9" + "a" * 61})
    c.add("version-longest", yes, yes, "47 characters", {"version": "1.2.0-" + "a" * 41})
    c.add("version-large", yes, yes, "nine digits, and a pre-release number longer than that", {"version": "999999999.0.1-rc.12345678901234567890"})
    c.add("versions-most", yes, yes, "8 game versions of 16 characters", {"game_versions": [f"{i}." + "1" * 14 for i in range(8)]})
    c.add("id-small-letters", yes, yes, "game_id in small letters", {"game_id": "0100abcd00010000"})
    c.add("no-login", yes, yes, "neither login nor servers", {"login": None, "servers": None})
    c.add("login-false", yes, yes, "login: false", {"login": False, "servers": None})
    c.add("files-most", yes, yes, "48 files", files={MODULE: CODE, **{f"romfs/{i}": b"x" for i in range(47)}})
    c.add("folders-most", yes, yes, "16 folders: exefs, romfs, romfs/infinity and 13 more", files={MODULE: CODE, **{f"romfs/{i}/x": b"x" for i in range(13)}})
    c.add("path-longest", yes, yes, "a name of 122 characters", files={MODULE: CODE, "romfs/" + "a" * 116: b"x"})
    c.add("name-inside", yes, yes, "one file's name begins with another's, and isn't in it", files={MODULE: CODE, "romfs/a": b"x", "romfs/a.txt": b"x", "romfs/ab/c": b"x"})
    c.add("infinity-own", yes, yes, "another file in the folder of the login", files={MODULE: CODE, "romfs/infinity/list.txt": b"x"})
    c.packed("stored", yes, yes, "not compressed", lambda z, n, d: z.writestr(zipfile.ZipInfo(n), d))
    c.packed("folders-listed", yes, yes, "the zip lists its folders too", lambda z, n, d: ([z.writestr(f"{n.rsplit('/', 1)[0]}/", b"") for _ in "x" if "/" in n], z.writestr(n, d)))
    for level, plan, what in ((1, zlib.Z_DEFAULT_STRATEGY, "fast"), (9, zlib.Z_FIXED, "fixed"), (9, zlib.Z_HUFFMAN_ONLY, "letters"), (9, zlib.Z_RLE, "runs"), (0, zlib.Z_DEFAULT_STRATEGY, "plain-blocks")):
        c.packed(f"packed-{what}", yes, yes, f"another way to pack: {what}", squeeze(level, plan))

    def told_afterwards(z: zipfile.ZipFile, name: str, data: bytes) -> None:   # as a packer that writes to a pipe
        z.fp.seekable, z._seekable = (lambda: False), False
        z.writestr(name, data, zipfile.ZIP_DEFLATED)
    c.packed("sizes-afterwards", yes, yes, "sizes and checksums told after the data, as macOS does it", told_afterwards)

    # ---- One side only.
    c.add("servers-empty", yes, yes, '"servers": "" is the same as none', {"servers": ""})
    c.add("key-escaped", yes, no, "a field's name written with an escape: the app doesn't find it", raw().replace(b'"version"', b'"versio\\u006e"'))
    c.add("field-unknown", no, yes, "a field that nobody knows", {"homepage": "https://example.net"})
    c.add("field-twice", no, yes, "a field that is there twice: the app takes the first", raw().replace(b'"version"', b'"version": "1.2.0", "version"'))
    c.add("text-after", no, yes, "something behind the last brace", raw() + b"x")
    c.add("format-decimal", no, yes, '"infinity_patch": 1.0', raw().replace(b'"infinity_patch": 1', b'"infinity_patch": 1.0'))
    c.add("id-zeros", no, yes, "a game_id of zeros: the example's, not filled in", {"game_id": "0" * 16})
    c.add("name-sign", no, yes, "a name with a letter that the site doesn't know", {"name": "Example \u2605"})
    c.add("name-space", no, yes, "a name that ends in a space", {"name": "Example MP "})
    c.add("name-ours", no, yes, "a name that sounds like Infinity's own", {"name": "Infinity Example"})
    c.add("versions-twice", no, yes, "the same game version twice", {"game_versions": ["4.0.1", "4.0.1"]})
    c.add("versions-space", no, yes, "a game version that ends in a space", {"game_versions": ["4.0.1 "]})
    c.add("servers-other", no, yes, "the servers of another app", {"servers": "othermp"})
    c.add("servers-hyphen", no, yes, "the servers of another app, whose short name has a hyphen", {"servers": "other-mp"})
    c.add("folders-more", no, yes, "17 folders", files={MODULE: CODE, **{f"romfs/{i}/x": b"x" for i in range(14)}})
    c.add("unsigned", no, yes, "not signed: only by its link", signed=False)
    c.add("comment", no, yes, "the zip has a comment", change=lambda d: d[:-2] + b"\x02\0hi")
    c.add("in-front", no, yes, "something before the first file", change=in_front)
    c.add("other-name", no, yes, "a file's own header has another name than the list", change=patched(lambda h, e, end: h[0] + 30, b"z"))

    # ---- Neither may take these.
    c.packed("two-manifests", no, no, "patch.json is there twice, and signed once", lambda z, n, d: [z.writestr(zipfile.ZipInfo(n), d) for _ in range(2 if n == "patch.json" else 1)])
    c.add("name-too-long", no, no, "64 characters", {"name": "a" * 64})
    c.add("name-bytes", no, no, "40 characters that are 80 bytes", {"name": "\u00e9" * 40})
    c.add("name-lines", no, no, "a line break in the name", {"name": "a\nb"})
    c.add("version-too-long", no, no, "48 characters", {"version": "1.2.0-" + "a" * 42})
    c.add("version-zero", no, no, "a zero in front", {"version": "1.02.0"})
    c.add("version-zero-rc", no, no, "a zero in front, after the hyphen", {"version": "1.2.0-rc.01"})
    c.add("version-gap", no, no, "nothing between two dots", {"version": "1.2.0-a..b"})
    c.add("version-plus", no, no, "a plus sign", {"version": "1.2.0+1"})
    c.add("versions-none", no, no, "no game version", {"game_versions": []})
    c.add("versions-more", no, no, "9 game versions", {"game_versions": [f"1.0.{i}" for i in range(9)]})
    c.add("versions-long", no, no, "a game version of 17 characters", {"game_versions": ["1" * 17]})
    c.add("login-null", no, no, '"login": null', raw(login=None))
    c.add("servers-null", no, no, '"servers": null', raw(servers=None))
    c.add("servers-hyphens", no, no, "two hyphens beside each other", {"servers": "other--mp"})
    c.add("format-2", no, no, "a format that is still to come", {"infinity_patch": 2})
    c.add("manifest-large", no, no, "a patch.json of more than 16 KB", raw() + b" " * 16_384)
    c.add("files-more", no, no, "49 files", files={MODULE: CODE, **{f"romfs/{i}": b"x" for i in range(48)}})
    c.add("files-none", no, no, "nothing to install", files={"README.txt": b"hello"})
    c.add("path-too-long", no, no, "a name of 123 characters", files={MODULE: CODE, "romfs/" + "a" * 117: b"x"})
    for name, file in {"npdm": "exefs/main.npdm", "code-ten": "exefs/subsdk10", "code-elsewhere": "romfs/a.NRO", "login-file": "romfs/infinity/login.txt", "server-file": "romfs/Infinity/SERVER.txt",
                       "dot-at-end": "romfs/a./b", "space-in-front": "romfs/ a", "accent": "romfs/\u00e9", "top": "notes.txt", "readme-small": "readme.txt", "climbs": "romfs/../a"}.items():
        c.add(f"place-{name}", no, no, f"it has {file}", files={MODULE: CODE, file: b"x"})
    c.add("capitals", no, no, "two names that differ by capitals", files={MODULE: CODE, "romfs/a": b"x", "romfs/A": b"y"})
    c.add("encrypted", no, no, "marked as encrypted", change=patched(lambda h, e, end: e[1] + 8, b"\x01"))
    c.add("checksum", no, no, "another checksum in the list", change=patched(lambda h, e, end: e[1] + 16, b"\x01\x02\x03\x04"))
    c.add("cut-short", no, no, "the end is missing", change=lambda d: d[:-30])
    c.add("changed", no, no, "changed after it was signed", change=lambda d: resigned(d, c))
    # A file where another one, or the app's own, needs a folder. The card can't have both.
    c.add("file-is-folder", no, no, "romfs/a is a file and a folder", files={MODULE: CODE, "romfs/a": b"x", "romfs/a/b": b"x"})
    c.add("file-is-folder-capitals", no, no, "the same, with capitals", files={MODULE: CODE, "romfs/A": b"x", "romfs/a/b": b"x"})
    c.add("folder-of-login", no, no, "a file where the folder of login.txt goes", files={MODULE: CODE, "romfs/infinity": b"x"})
    c.add("login-is-folder", no, no, "a folder called login.txt", files={MODULE: CODE, "romfs/infinity/login.txt/x": b"x"})
    c.add("server-is-folder", no, no, "a folder called server.txt", files={MODULE: CODE, "romfs/infinity/Server.txt/x": b"x"})

    (out / "cases.json").write_text(json.dumps({"app": "examplemp", "cases": c.all}, indent=1) + "\n", encoding="utf-8")
    return c.all


def resigned(data: bytes, c: Cases) -> bytes:
    """The same patch with one file changed, and the signature it had."""
    path = c.out / "changed.zip"
    with zipfile.ZipFile(path) as z:
        files = {n: z.read(n) for n in z.namelist()}
    files[MODULE] = files[MODULE].replace(b"one", b"two", 1)
    return c.patch.pack(path, files, None)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder")
    ap.add_argument("--kit", default=str(KIT))
    a = ap.parse_args()
    if not re.search(r"\w", a.folder) or (Path(a.folder).exists() and any(Path(a.folder).iterdir())):
        sys.exit("rule_cases: name a new or empty folder")
    cases = make(Path(a.folder), Path(a.kit))
    print(f"rule_cases: {len(cases)} patches and cases.json are in {a.folder}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
