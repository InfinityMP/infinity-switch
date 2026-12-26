#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""The app against the program that Infinity's V2 runs for accounts, all on this PC.

    v2_test.py --site-exe <Identity's rust/target/debug/examples/site.exe> [--keep]

Real: the app's own code (as in app_preview.py), and Infinity's Identity with its apps, keys, list, approvals and seals. Made up: Discord, the
site's pages (this program does what they ask), the console, the games, the patches and the directory of servers. Identity's program is only copied
and run. To make it: cargo build -p identity --example site, in Identity's repository.

This program stands between the two: it fetches the patches for the app, for a patch's link has to start with https://, and says yes to a sign-in.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import http.client
import http.server
import io
import itertools
import json
import os
import shutil
import socket
import subprocess
import sys
import threading
import time
import zipfile
from pathlib import Path

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey, Ed25519PublicKey
from PIL import Image

import app_preview
import build_app
import make_patch

OUT = build_app.OUT / "v2"
KART, DUNGEON, QUEST = "0100ABCD00010000", "0100ABCD00020000", "0100ABCD00060000"
DEV, ANN, BOSS = "175928847299117063", "175928847299117064", "175928847299117065"   # as in Identity's example
SITE_TOKEN = "made-up-token-of-the-site-0123456789"
FILES = "https://files.example.net/"
STAR, TURBO, TESTED = "https://ms20.star.example:7000", "https://ms20.turbo.example", "https://ms20.tested.example"
check, FAILED = app_preview.check, app_preview.FAILED


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Identity:
    def __init__(self, exe: Path, seal: Ed25519PrivateKey, approval: bool = True) -> None:
        self.port, self.log = free_port(), []
        picture = io.BytesIO()
        Image.new("RGB", (256, 256), "#8a6bff").save(picture, "PNG")
        (OUT / "picture.png").write_bytes(picture.getvalue())
        app = lambda id, name, more: f'[[app]]\nid = "{id}"\nname = "{name}"\ndescription = "Made up."\ncontact = "dev@example.net"\ngame_source = "https://git.example.net/{id}"\n' \
                                     f'server_source = "https://git.example.net/{id}"\nimage = "picture.png"\nsteamgriddb = 1\n{more}\n'
        server = lambda address: f'servers = "listed"\napproved = true\n[[app.server]]\nname = "Europe"\naddress = "{address}"\npublic_key = "{make_patch.public(Ed25519PrivateKey.generate())}"'
        (OUT / "apps.toml").write_text('owner = "Dev"\n\n' + app("starkartmp", "StarKartMP", server(STAR))
                                       + app("turbokartmp", "TurboKartMP", server(TURBO)) + app("testedmp", "TestedMP", server(TESTED).replace("approved = true", "approved = false")))
        self.process = subprocess.Popen([str(exe), f"127.0.0.1:{self.port}", "http://127.0.0.1:9", str(OUT / "apps.toml")], env={**os.environ, "SEAL_KEY": make_patch.public(seal), "APPROVAL": "on" if approval else "off"},
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace")
        threading.Thread(target=lambda: self.log.extend(self.process.stdout), daemon=True).start()
        end = time.monotonic() + 15
        while time.monotonic() < end and self.process.poll() is None:
            try:
                status = self.call("GET", "status")
                if status[0] == 200:
                    self.privacy = status[1]["privacy"]["version"]
                    return
            except OSError:
                time.sleep(0.1)
        sys.exit("the Identity Provider didn't start:\n" + "".join(self.log))

    def stop(self) -> None:
        self.process.terminate()
        self.process.wait(10)

    def call(self, method: str, path: str, bearer: str = "", body: dict | None = None) -> tuple[int, dict]:
        # An address of its own each time: the limits on signing in are for the app alone.
        k = next(_calls)
        status, data, _ = raw(self.port, method, f"/identity/v1/{path}", json.dumps(body).encode() if body is not None else b"", bearer, f"203.0.{k // 250 + 1}.{k % 250 + 1}")
        try:
            return status, json.loads(data)
        except ValueError:
            return status, {}

    def site(self, who: str, path: str, proof: bool = True, **body) -> dict:
        """What the site asks for somebody who signed in there with Discord a moment ago."""
        status, v = self.call("POST", f"site/{path}", SITE_TOKEN, {**body, "discordId": who, **({"accessToken": f"access-{who}"} if proof else {})})
        if not 200 <= status < 300:
            check(f"the site's call {path}: {status} {v}", False)
        return v

    def program_key(self) -> str:
        """The key of the network's own program, which this app is on Infinity too."""
        return next(line.strip().rsplit(" ", 1)[1] for line in list(self.log) if line.startswith("its launcher's key: "))

    def key_of(self, name: str, key: str, aud: str = "", game: str = "") -> tuple[int, dict, int, dict]:
        """What a patch does with the key it finds: signs in, and asks for a pass for a server."""
        status, v = self.call("POST", "presence", "", {"name": name, "pin": key})
        if status != 200 or not aud:
            return status, v, 0, {}
        s, p = self.call("POST", "tokens", v["token"], {"aud": aud, **({"game": game} if game else {})})
        self.call("DELETE", "presence", v["token"])
        claims = {}
        if s == 200:
            head, payload, signature = p["token"].split(".")
            pad = lambda t: base64.urlsafe_b64decode(t + "=" * (-len(t) % 4))
            Ed25519PublicKey.from_public_bytes(pad(self.call("GET", "keys")[1]["keys"][0]["publicKey"])).verify(pad(signature), f"{head}.{payload}".encode())
            claims = json.loads(pad(payload))
        return status, v, s, claims or p


_calls = itertools.count()


def raw(port: int, method: str, path: str, body: bytes, bearer: str = "", ip: str = "") -> tuple[int, bytes, str]:
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=20)
    try:
        c.request(method, path, body or None, {"Content-Type": "application/json", **({"Authorization": f"Bearer {bearer}"} if bearer else {}), **({"CF-Connecting-IP": ip} if ip else {})})
        r = c.getresponse()
        return r.status, r.read(), r.getheader("Content-Type") or ""
    finally:
        c.close()


def between(idp: Identity) -> http.server.ThreadingHTTPServer:
    class Handler(http.server.BaseHTTPRequestHandler):
        seen: list[str] = []
        who = ANN   # whoever scans the code
        signs_in = True
        starts = 0   # of the app. Each is as if from another console: a person doesn't start it twenty times a minute, and the server has limits

        def log_message(self, *args) -> None:
            pass

        def handle_any(self) -> None:
            body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
            path, kind = self.path.split("?")[0], "application/json"
            if path.startswith("/files/"):
                file = OUT / "files" / path[7:]
                status, data = (200, file.read_bytes()) if file.is_file() else (404, b"")
            elif path.startswith("/v2/"):
                game = path.split("/")[2]
                address = {"starkartmp": STAR, "turbokartmp": TURBO, "testedmp": TESTED}.get(game)
                item = {"id": "a", "endpoint": address, "name": "Europe", "region": "eu", "version": "1", "players": 0, "capacity": 9, "meta": {}, "identity": f"http://{self.headers['Host']}", "official": True}
                status, data = 200, json.dumps({"game": game, "kind": "server", "items": [item] if address else []}).encode()
            else:
                status, data, kind = raw(idp.port, self.command, self.path, body, (self.headers.get("Authorization") or "").removeprefix("Bearer "), f"198.51.100.{Handler.starts % 250 + 1}")
                Handler.seen.append(f"{self.command} {path.removeprefix('/identity/v1/')} {status}")
                if path.endswith("/crossplay/switch"):
                    data = data.replace(FILES.encode(), f"http://{self.headers['Host']}/files/".encode())
                if path.endswith("/oauth/begin") and status == 200 and Handler.signs_in:
                    code = json.loads(data)["code"]
                    threading.Timer(1, lambda: idp.site(Handler.who, "authorize", code=code, allow=True, agree=True, privacy=idp.privacy)).start()
            self.send_response(status)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        do_GET = do_POST = do_DELETE = handle_any

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--site-exe", type=Path, required=True)
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    if not a.site_exe.is_file():
        sys.exit(f"{a.site_exe} isn't there. In Identity's repository: cargo build -p identity --example site")
    shutil.rmtree(OUT, ignore_errors=True)
    (OUT / "files").mkdir(parents=True)
    exe = OUT / "site.exe"   # a copy, so that Identity can still be built
    shutil.copy(a.site_exe, exe)
    signer, stranger, seal = (make_patch.new_key(OUT / f"{n}.key") for n in ("signer", "stranger", "seal"))
    app_preview.OUT = OUT
    idp = Identity(exe, seal)
    web = between(idp)
    H = web.RequestHandlerClass
    base = f"http://127.0.0.1:{web.server_port}"
    os.environ["APP_KEY"] = idp.program_key()
    os.environ["SEAL_NEEDED"] = "1"   # this part is a network that approves patches. What Infinity does for now comes last

    def patch(file: str, app: str, mod: str, version: str, title: str, versions: list[str], module: bytes, key=signer) -> dict:
        """Makes the zip, and what the site reads in it."""
        manifest = {"infinity_patch": 1, "name": mod, "version": version, "game_id": title, "game_versions": versions, "login": True, "servers": app}
        files = {"exefs/subsdk4": module}
        make_patch.write(OUT / "files" / file, manifest, files, key)
        data = (OUT / "files" / file).read_bytes()
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            inside = [{"name": i.filename, "size": i.file_size} for i in z.infolist()]
        return {"url": FILES + file, "size": len(data), "sha256": hashlib.sha256(data).hexdigest(), "signer": make_patch.public(key), "format": 1, "name": mod, "version": version,
                "gameId": title, "gameVersions": versions, "login": True, "servers": app, "files": inside}

    def approve(app: str, facts: dict) -> int:
        n = idp.site(DEV, f"apps/{app}/patches", platform="switch", patch=facts)["patch"]["id"]
        idp.site(BOSS, f"apps/{app}/patches/act", **{"as": "operator", "patch": n, "what": "approve", "reason": ""})
        return n

    def put_seal() -> int:
        """What the owner does by hand: signs what waits."""
        waiting = idp.call("GET", "seals")[1]["waiting"]
        for w in waiting:
            lines = "".join(sorted(f"{f['sha256']}  {f['size']}  {f['target']}\n" for f in w["files"]))
            text = f"infinity seal 1\n{w['platform']}\n{w['app']}\n{w['version']}\n{lines}"
            status, v = idp.call("POST", "seals", "", {"platform": "switch", "app": w["app"], "version": w["version"], "seal": make_patch.b64(seal.sign(text.encode()))})
            check(f"the seal of {w['app']} {w['version']} is taken", 200 <= status < 300)
        return len(waiting)

    class Console:
        def __init__(self, name: str = "card") -> None:
            self.root = OUT / name
            self.root.mkdir()

        def play(self, script: str) -> str:
            H.starts += 1
            return app_preview.play(app, self.root, script, base)

        def login(self, title: str) -> dict:
            path = self.root / f"atmosphere/contents/{title}/romfs/infinity/login.txt"
            return dict(line.split("=", 1) for line in path.read_text(encoding="utf-8").splitlines() if "=" in line) if path.is_file() else {}

        def module(self, title: str) -> bytes:
            path = self.root / f"atmosphere/contents/{title}/exefs/subsdk4"
            return path.read_bytes() if path.is_file() else b""

        def server(self, title: str) -> str:
            path = self.root / f"atmosphere/contents/{title}/romfs/infinity/server.txt"
            return path.read_text(encoding="utf-8") if path.is_file() else ""

    try:
        app = app_preview.build(base, make_patch.public(seal))
        first, second, third = (bytes(range(k, k + 200)) * 80 for k in (0, 20, 40))
        c = Console()

        # From the developer's link to the console.
        approve("starkartmp", patch("star-1.zip", "starkartmp", "StarKartMP", "1.0.0", KART, ["4.0.1"], first))
        text = c.play("w A , w =v2-signed-in + w")
        accounts = (c.root / "config/infinity/accounts.dat").read_text(encoding="utf-8")
        own = next((line.split("=", 1)[1] for line in accounts.splitlines() if line.startswith(("d.", "")) and "=d." in line), "")
        check("the app signs in as a program of the network's own, and keeps a key that only plays", "Ann" in accounts and own.startswith("d.") and idp.key_of("Ann", own)[1].get("onlyPlays") is True)
        check("a patch that is approved and not sealed isn't there", " 0 entries" in text)
        check("one waits for the seal", put_seal() == 1)
        text = c.play("w =v2-offer A w =v2-list A A w A w =v2-on + w")
        login = c.login(KART)
        check("once it is sealed, the app shows it and turns it on", " 1 entries" in text and c.module(KART) == first)
        check("it plays with a key of its own", login.get("name") == "Ann" and login.get("key", "").startswith("d.") and login["key"] != own and len(login.get("uid", "")) == 32)
        check("it gets the app's own server", f"address={STAR}\n" in c.server(KART))
        s, v, t, claims = idp.key_of("Ann", login.get("key", ""), STAR)
        check("that key signs in and gets a pass that names the game, the server and the player",
              (s, v.get("onlyGame"), t, claims.get("game"), claims.get("aud"), claims.get("uid")) == (200, "starkartmp", 200, "starkartmp", STAR, login.get("uid")))
        check("but none for another app's server or game", idp.key_of("Ann", login["key"], TURBO)[2] == 403 and idp.key_of("Ann", login["key"], TURBO, "turbokartmp")[2] == 403)

        # An update, and a renewed key.
        approve("starkartmp", patch("star-2.zip", "starkartmp", "StarKartMP", "1.1.0", KART, ["4.0.1"], second))
        text = c.play("w + w")
        check("a new version isn't offered before its seal", c.module(KART) == first and " 1 entries" in text)
        put_seal()
        c.play("w =v2-update A A w + w")
        new = c.login(KART)
        check("then it is, and brings a new key, which ends the one before", c.module(KART) == second and idp.key_of("Ann", new["key"], STAR)[2] == 200 and
              (new["key"] == login["key"] or idp.key_of("Ann", login["key"])[0] == 401))

        # By link: only for whoever tests the app.
        patch("spoof.zip", "turbokartmp", "FreeKartMP", "0.1.0", DUNGEON, ["2.7.7"], third, stranger)
        c.play(f"w k:{base}/files/spoof.zip Y w A w =v2-not-a-tester + w")
        check("a patch by link gets no key for an app that the player doesn't test", c.module(DUNGEON) == third and not c.login(DUNGEON))
        patch("tested.zip", "testedmp", "TestedMP", "0.1.0", DUNGEON, ["2.7.7"], first)
        c.play(f"w k:{base}/files/tested.zip Y w A w + w")
        check("nor for one that is still in test", c.module(DUNGEON) == first and not c.login(DUNGEON))
        code = idp.site(DEV, "apps/testedmp/test-link")["testCode"]
        idp.site(ANN, f"test/{code}", proof=False)
        c.play("w =v2-tester + w")
        tester = c.login(DUNGEON)
        check("once the player opened the app's test link, it does", idp.key_of("Ann", tester.get("key", ""), TESTED)[2] == 200)
        check("and the other game's key stays", idp.key_of("Ann", new["key"], STAR)[2] == 200)

        # The player ends the console's sign-in on the site.
        sign_ins = idp.call("GET", f"site/connected?discordId={ANN}", SITE_TOKEN)[1]["apps"]
        idp.site(ANN, "connected/end", proof=False, key=next(k["key"] for k in sign_ins if k["app"] == "hub"))
        text = c.play("w =v2-ended A , - A w A , w =v2-in-again + w")
        accounts = (c.root / "config/infinity/accounts.dat").read_text(encoding="utf-8")
        own = next((line.split("=", 1)[1] for line in accounts.splitlines() if "=d." in line), "")
        new = c.login(KART)
        check("a sign-in that was ended on the site is noticed, and signing in again brings everything back", "account: refused" in text and idp.key_of("Ann", own)[0] == 200 and
              idp.key_of("Ann", new.get("key", ""), STAR)[2] == 200 and idp.key_of("Ann", c.login(DUNGEON).get("key", ""), TESTED)[2] == 200)

        # What goes wrong at Infinity.
        idp.site(BOSS, "apps/starkartmp/act", **{"as": "operator", "what": "pause", "reason": "A test."})
        c.play("w =v2-paused A w + w")
        check("an app that is paused is turned off", not c.module(KART))
        idp.site(BOSS, "apps/starkartmp/act", **{"as": "operator", "what": "resume", "reason": ""})
        c.play("w =v2-back + w")
        text = c.play("w D A w A A w A w + w")
        check("and comes back", c.module(KART) == second and idp.key_of("Ann", c.login(KART).get("key", ""), STAR)[2] == 200)
        n = next(p["id"] for p in idp.call("GET", f"site/apps/starkartmp?discordId={DEV}", SITE_TOKEN)[1]["patches"] if p["version"] == "1.1.0")
        idp.site(DEV, "apps/starkartmp/patches/act", **{"as": "developer", "patch": n, "what": "withdraw", "reason": "It breaks saved games."})
        c.play("w =v2-withdrawn A w + w")
        check("a version that its developer withdraws is turned off", not c.module(KART))

        # Two apps with the same file.
        shared = patch("shared.zip", "", "SharedMP", "1.0.0", QUEST, ["1.0.1"], third)
        numbers = {app_id: approve(app_id, shared) for app_id in ("starkartmp", "turbokartmp")}
        put_seal()
        c.play("w D A w =v2-shared A A w A w + w")
        record = (c.root / f"config/infinity/installed/{QUEST}.txt").read_text(encoding="utf-8") if c.module(QUEST) else ""
        mine = next((a for a in numbers if f"app={a}\n" in record), "")
        check(f"one file that two apps have can be turned on, for one of them ({mine})", bool(mine))
        other = next(a for a in numbers if a != mine)
        withdraw = lambda app_id: idp.site(DEV, f"apps/{app_id}/patches/act", **{"as": "developer", "patch": numbers[app_id], "what": "withdraw", "reason": "It breaks saved games."})
        withdraw(other)
        taken = [e["app"] for e in idp.call("GET", "crossplay/switch")[1]["patches"] if e["state"] == "withdrawn" and shared["sha256"] in e["sha256"]]
        check(f"the list says so of that app alone: {taken}", taken == [other])
        c.play("w =v2-shared-stays + w")
        check("it stays on when the other app withdraws it", c.module(QUEST) == third and idp.key_of("Ann", c.login(QUEST).get("key", ""), {"starkartmp": STAR, "turbokartmp": TURBO}[mine])[2] == 200)
        withdraw(mine)
        c.play("w =v2-shared-gone A w + w")
        check("and goes off when its own does", not c.module(QUEST))

        # Out again.
        tester = c.login(DUNGEON)["key"]
        c.play("w - A w =v2-signed-out + w")
        check("signing out ends the app's key and those of the patches", idp.key_of("Ann", own)[0] == 401 and idp.key_of("Ann", tester)[0] == 401 and not c.login(DUNGEON))
        H.signs_in = False
        for key, picture in (("app_hub_" + "f" * 24, "=v2-unknown-key"), ("nonsense", ".")):
            os.environ["APP_KEY"] = key
            text = c.play(f"w A , w {picture} + w")
            check(f"with the key {key[:8]}, which Infinity doesn't know, nobody signs in, and the app says what to do",
                  "POST discord/oauth/begin 403" in H.seen and "sign-in: Infinity doesn't know this version of the app. Get the newest one" in text)
        unexpected = sorted({s for s in H.seen if s.rsplit(" ", 1)[1] in ("400", "404", "405", "422", "500")})
        check(f"nothing was asked that the server doesn't know: {unexpected}", not unexpected)

        # A network without approvals, as Infinity is for now.
        web.shutdown()
        idp.stop()
        idp = Identity(exe, seal, approval=False)
        web = between(idp)
        H, base = web.RequestHandlerClass, f"http://127.0.0.1:{web.server_port}"
        os.environ["APP_KEY"] = idp.program_key()
        del os.environ["SEAL_NEEDED"]
        c = Console("card-unasked")
        add = lambda app, facts: idp.site(DEV, f"apps/{app}/patches", platform="switch", patch=facts)
        entry = lambda app: next(e for e in idp.call("GET", "crossplay/switch")[1]["patches"] if e["app"] == app)
        add("starkartmp", patch("free-1.zip", "starkartmp", "StarKartMP", "1.0.0", KART, ["4.0.1"], first))
        check("without approvals a patch is on the list at once, with an empty seal and no trust", (entry("starkartmp")["state"], entry("starkartmp")["seal"], entry("starkartmp")["verified"]) == ("ok", "", False))
        text = c.play("w A , w A A A w =v2-community-ask B w + w")
        check("the app has it, and asks before it fetches it", " 1 entries" in text and "log: community: starkartmp by Dev, asked" in text and "free-1.zip" not in text and not c.module(KART))
        c.play("w A A A w A w =v2-community-on + w")
        check("at the player's own risk it is on, with a key that works", c.module(KART) == first and idp.key_of("Ann", c.login(KART).get("key", ""), STAR)[2] == 200)
        add("starkartmp", patch("free-2.zip", "starkartmp", "StarKartMP", "1.1.0", KART, ["4.0.1"], second))
        text = c.play("w A A w + w")
        check("a new version comes without the question", c.module(KART) == second and "log: community: " not in text)
        idp.site(BOSS, "developers", name="Dev", verified=True)
        add("turbokartmp", patch("free-turbo.zip", "turbokartmp", "TurboKartMP", "1.0.0", QUEST, ["1.0.1"], third))
        text = c.play("w D A A A w =v2-trusted-ask A w + w")
        check("a developer whom Infinity trusts is taken without it", entry("turbokartmp")["verified"] is True and "log: community: " not in text and c.module(QUEST) == third)
        n = next(p["id"] for p in idp.call("GET", f"site/apps/starkartmp?discordId={DEV}", SITE_TOKEN)[1]["patches"] if p["version"] == "1.1.0")
        idp.site(BOSS, "apps/starkartmp/patches/act", **{"as": "operator", "patch": n, "what": "withdraw", "reason": "It breaks saved games."})
        c.play("w A w + w")
        check("and Infinity can still take a version back", not c.module(KART) and c.module(QUEST) == third)
        unexpected = sorted({s for s in H.seen if s.rsplit(" ", 1)[1] in ("400", "404", "405", "422", "500")})
        check(f"nothing was asked here either that the server doesn't know: {unexpected}", not unexpected)
    finally:
        web.shutdown()
        idp.stop()
    for path in OUT.glob("*.bmp"):
        Image.open(path).convert("RGB").resize((1280, 720), Image.LANCZOS).save(path.with_suffix(".png"))
        path.unlink()
    for key in OUT.glob("*.key"):
        key.unlink()
    print(f"{len(FAILED)} failed; pictures in {OUT}")
    if not a.keep:
        for name in ("files", "card", "card-unasked"):
            shutil.rmtree(OUT / name, ignore_errors=True)
        for name in ("site.exe", "app.exe"):
            (OUT / name).unlink(missing_ok=True)
    return bool(FAILED)


if __name__ == "__main__":
    sys.exit(main())
