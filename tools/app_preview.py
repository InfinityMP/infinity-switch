#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Run the whole app on this PC against made-up servers on 127.0.0.1, check what it does, and take pictures of its screens.

    app_preview.py [--keep]     pictures: build/app/preview/*.png

The console is made up (tests/sys_pc.c), and so are the games, the patches and the sign-in server. The app's own code, its web
requests, its files and its drawing are real. Nothing leaves this PC.
"""
from __future__ import annotations

import hashlib
import http.server
import io
import json
import os
import shutil
import subprocess
import sys
import threading
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from PIL import Image, ImageDraw

import app_test
import build_app
import make_patch

OUT = build_app.OUT / "preview"
UCRT = build_app.DKP / "msys2" / "ucrt64"
KART, DUNGEON = "0100ABCD00010000", "0100ABCD00020000"
PLAY_KEY = "d.89abcdef." + "0123456789abcdef" * 2
UID = "00112233445566778899aabbccddeeff"
FAILED: list[str] = []


def check(what: str, ok: bool) -> None:
    print(("ok      " if ok else "FAILED  ") + what)
    if not ok:
        FAILED.append(what)


class Server(http.server.BaseHTTPRequestHandler):
    """The patches under /files/, an Identity Provider with play keys, and the directory of servers. Those under /community/<name>/ have a list of
    patches too, one each."""
    polls, seen, state = 0, [], "done"
    lists: dict[str, dict | None] = {}
    pictures: dict[str, bytes] = {}
    servers: dict[str, list | None] = {}   # by the game's id in the directory
    testers = {"homekartmp", "starkartmp"}   # the apps that the player tests
    deaf: set[str] = set()                 # those whose Identity Provider gives no keys just now
    names: dict[str, dict[str, str]] = {}  # the apps that have another short name now
    keyless: dict[str, tuple[int, str, str]] = {}   # those whose Identity Provider signs the player in and gives no key for a game: how, and why
    refuses: dict[str, tuple[int, str, str]] = {}   # those whose Identity Provider doesn't take the player's sign-in: how, and why

    def log_message(self, *args) -> None:
        pass

    def reply(self, status: int, body: dict | bytes = b"") -> None:
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def handle_any(self) -> None:
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        path, call = self.path.split("?")[0], f"{self.command} {self.path}"
        Server.seen.append(call)
        if path.startswith("/files/"):
            file = OUT / "files" / path[7:]
            return self.reply(200, file.read_bytes()) if file.is_file() else self.reply(404)
        community = path.split("/")[2] if path.startswith("/community/") else getattr(self.server, "community", "")
        path = path.removeprefix(f"/community/{community}").removeprefix("/identity/v1/")
        if path.startswith("/v2/"):
            items = Server.servers.get(path.split("/")[2])
            return self.reply(404, {}) if items is None else self.reply(200, {"game": path.split("/")[2], "kind": "server", "items": items})
        if path == "keys":
            return self.reply(200, {"issuer": "https://id.example", "keys": [], "gameAliases": Server.names[community]}) if community in Server.names else self.reply(404)
        if path == "crossplay/switch":
            return self.reply(200, Server.lists[community]) if Server.lists.get(community) else self.reply(404)
        if path.startswith("crossplay/pictures/"):
            data = Server.pictures.get(path[19:-4])
            return self.reply(200, data) if data else self.reply(404)
        if path == "play-keys" and self.command == "POST":
            asked = json.loads(body)
            game, testing = asked.get("game", ""), asked.get("testing") is True
            Server.seen.append(f"{community}: {'testing key' if testing else 'key'} for {game}")
            if community in Server.keyless:
                status, code, message = Server.keyless[community]
                return self.reply(status, {"error": {"code": code, "message": message}})
            if community in Server.deaf:
                return self.reply(503, {})
            if testing and game not in Server.testers:
                return self.reply(403, {"error": {"code": "APP_TEST_ONLY", "message": f"Only the developer of {game} and its testers can sign in with this."}})
            return self.reply(403, {"error": {"code": "APP_UNKNOWN", "message": "Infinity doesn't know this app."}}) if game == "nokeymp" else self.reply(201, {"id": "0", "game": game, "key": app_key(game)})
        if path == "play-keys" and self.command == "GET":
            return self.reply(401, {})
        if path == "discord/oauth/begin":
            Server.polls = 0
            return self.reply(200, {"code": "K7Q2M9XD", "shownCode": "K7Q2-M9XD", "pollToken": "t", "expiresIn": 600, "interval": 1,
                                    "url": "https://id.infinitymp.dev/link?code=K7Q2M9XD"})
        if path == "discord/oauth/poll":
            Server.polls += 1
            if Server.polls < 5:
                return self.reply(200, {"state": "waiting"})
            return self.reply(200, {"state": "done", "name": "PlayerOne", "playKey": PLAY_KEY, "created": False})
        if path == "presence" and self.command == "POST" and community in Server.refuses:
            status, code, message = Server.refuses[community]
            return self.reply(status, {"error": {"code": code, "message": message}})
        if path == "presence" and self.command == "POST":
            return self.reply(200, {"token": "bearer", "name": "PlayerOne", "uid": UID, "onlyPlays": True, "onlyGame": None})
        return self.reply(204)

    do_GET = do_POST = do_DELETE = handle_any


def app_key(app: str) -> str:
    digest = hashlib.sha256(app.encode()).hexdigest()
    return f"d.{digest[:8]}.{digest[8:40]}"


def build(base: str, seal: str) -> Path:
    exe, source, core = OUT / "app.exe", build_app.SOURCE, build_app.NPLN / "mod-core/src"
    defines = {"INF_VERSION": "0", "INF_LINK_START": "https://", "NPLN_PRODUCT_ID": "infinity-switch"}
    text = "".join(f"#define {k} {json.dumps(v)}\n" for k, v in defines.items()) + build_app.seal_keys([seal], '(getenv("SEAL_NEEDED") != NULL)') + "#define INF_TEST_BUILD 1\n#define INF_TEST_LOOPBACK 1\n#include <stdlib.h>\n#define INF_IDENTITY getenv(\"APP_IDENTITY\")\n#define INF_DIRECTORY INF_IDENTITY\n#define INF_APP_KEY (getenv(\"APP_KEY\") ? getenv(\"APP_KEY\") : \"\")\n"
    (OUT / "inf_build.h").write_text(text)
    ours = [f for f in sorted(source.glob("*.c")) if f.name != "sys_nx.c"]
    logic = [core / f for f in build_app.CORE_LOGIC + build_app.CORE_UI + ["plat_http_win.c", "plat_win.c"]]
    libs = [UCRT / "lib" / f"lib{name}.dll.a" for name in ("SDL2", "SDL2_ttf", "SDL2_image")]
    r = subprocess.run([str(c) for c in [build_app.ZIG, "cc", "-O1", "-std=gnu11", "-include", OUT / "inf_build.h", "-I", source, "-I", core, "-I",
                                         UCRT / "include/SDL2", "-DSDL_MAIN_HANDLED", build_app.ROOT / "tests/sys_pc.c", *ours, *logic, *libs,
                                         "-lwinhttp", "-lws2_32", "-lcrypt32", "-lbcrypt", "-lshell32", "-lole32", "-luser32", "-ladvapi32", "-o", exe]],
                       capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"preview: build failed\n{r.stderr[:6000]}")
    return exe


def play(exe: Path, card: Path, script: str, identity: str, more: dict | None = None) -> str:
    env = {**os.environ, **(more or {}), "APP_IDENTITY": identity, "PATH": f"{UCRT / 'bin'}{os.pathsep}{os.environ['PATH']}"}
    r = subprocess.run([str(exe), card.as_posix(), (build_app.ROOT / "app/romfs").as_posix(), r"C:\Windows\Fonts\segoeui.ttf", OUT.as_posix(), script],
                       env=env, capture_output=True, text=True, encoding="utf-8", timeout=100)
    if r.returncode:
        check(f"the app ran ({r.returncode}): {r.stdout[-400:]}{r.stderr[-400:]}", False)
    return r.stdout


def main() -> int:
    if OUT.exists():
        shutil.rmtree(OUT)
    (OUT / "files").mkdir(parents=True)
    signer, stranger, seal = (make_patch.new_key(OUT / f"{name}.key") for name in ("signer", "stranger", "seal"))
    first, second_, third_ = (bytes(range(k, k + 200)) * 80 for k in (0, 20, 40))

    def patch(name: str, module: bytes, version: str, title: str = KART, mod: str = "StarKartMP", versions: tuple = ("4.0.1",), login: bool = True,
              key=signer, servers: str = "") -> None:
        manifest = {"infinity_patch": 1, "name": mod, "version": version, "game_id": title, "game_versions": list(versions)} | ({"servers": servers} if servers else {})
        make_patch.write(OUT / "files" / name, {**manifest, "login": True} if login else manifest, {"exefs/subsdk4": module}, key)

    def kart(module: bytes, version: str, key=signer) -> None:   # a patch by link of an app that the player tests
        patch("kart.zip", module, version, key=key, servers="homekartmp")

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Server)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base = f"http://127.0.0.1:{server.server_port}"
    files = f"{base}/files"
    exe = build(base, make_patch.public(seal))

    class Card:
        """One made-up console's SD card. The app saves pictures under the names after '='."""
        def __init__(self, name: str, like: "Card | None" = None, identity: str = base) -> None:
            self.identity, self.env = identity, {}
            self.root = OUT / "cards" / name
            shutil.copytree(like.root, self.root) if like else self.root.mkdir(parents=True)
            self.contents, self.state = self.root / "atmosphere/contents", self.root / "config/infinity"
            self.kart, self.dungeon = (self.contents / t / "exefs/subsdk4" for t in (KART, DUNGEON))
            self.login = self.contents / KART / "romfs/infinity/login.txt"

        def play(self, script: str) -> str:
            return play(exe, self.root, script, self.identity, self.env)

        def record(self, title: str = KART) -> str:
            path = self.state / f"installed/{title}.txt"
            return path.read_text(encoding="utf-8") if path.is_file() else ""

        def files(self) -> dict[Path, bytes]:
            return {p: p.read_bytes() for p in self.contents.rglob("*") if p.is_file()}

    # The games are listed as: Quiet Garden, Star Kart, Dungeon, Puzzle, Old Racer, Quest. Those with a patch move to the top, then those that there are
    # patches for.
    # In a script, k: is what the next keyboard answers, so it stands before the button that opens it.
    def basics() -> Card:
        kart(first, "0.1.0")
        patch("maker/dungeon.zip", second_, "0.3.0", DUNGEON, "DungeonMP", ("2.7.6", "2.7.7"), False, None)
        Server.servers["homekartmp"] = [listed("https://ms30.home.example", "Home")]
        card = Card("first")
        card.dungeon.parent.mkdir(parents=True)
        card.dungeon.write_text("another mod")
        text = card.play("w =welcome A , =code w =no-patches A =no-patch-page B + w")
        accounts = (card.state / "accounts.dat").read_text()
        check("signed in with a play key", ".name=PlayerOne\n" in accounts and PLAY_KEY in accounts)
        check("nothing is fetched or installed by itself", "download:" not in text and not card.kart.exists() and card.dungeon.read_text() == "another mod")
        check("+ leaves the app", "left the app: yes" in text)

        # Two games, each with a patch from a place of its own.
        text = card.play(f"w k:{files}/kart.zip Y w =add B w + w")
        check("a patch isn't installed when the player says no", "kart.zip -> 200" in text and not card.kart.exists() and not (card.state / "tmp/patch.zip").exists())
        card.play(f"w k:{files}/kart.zip Y w A w =added A =kart-page B D D A k:{files}/maker/dungeon.zip A w =add-unsigned A w =other-mod A w =dungeon-page B =two-patches + w")
        check("a patch is installed when the player says yes", card.kart.read_bytes() == first and f"link={files}/kart.zip\n" in card.record())
        check("the kart got a key for the app that its player tests", card.login.read_bytes() == f"v=1\nname=PlayerOne\nkey={app_key('homekartmp')}\nuid={UID}\n#end\n".encode())
        check("and no patch the player's own", not any(PLAY_KEY.encode() in data for data in card.files().values()))
        check("the second game got a patch from another link", card.dungeon.read_bytes() == second_ and f"link={files}/maker/dungeon.zip\n" in card.record(DUNGEON))
        check("a patch that doesn't ask got no login", not (card.contents / DUNGEON / "romfs").exists())
        return card

    # These start from the card that basics() leaves: each part with a copy of it, and links that no other part changes.
    def updates(c: Card) -> None:   # the only part that changes kart.zip
        text = c.play("w A A w =newest + w")
        check("an update asks the patch's own link", text.count("download:") == 1 and f"download: {files}/kart.zip" in text and c.kart.read_bytes() == first)
        kart(second_, "0.2.0")
        c.play("w A A w =updated + w")
        check("an update installs what is new there", c.kart.read_bytes() == second_ and "version=0.2.0\n" in c.record() and c.login.is_file())
        kart(third_, "0.3.0")
        text = c.play(f"w g:{KART} A A w =game-open + w")
        check("not while the game is open", "download:" not in text and c.kart.read_bytes() == second_)
        kart(first, "0.1.5")
        text = c.play("w A A w =older B w + w")
        check("an older one only when the player agrees", "kart.zip -> 200" in text and c.kart.read_bytes() == second_)
        for key, picture in ((stranger, "=other-signer"), (None, ".")):
            kart(third_, "0.3.0", key=key)
            text = c.play(f"w A A w {picture} A w + w")
            check(f"one {'that somebody else signed' if key else 'without a signature'} is refused", "isn't signed by the one" in text and c.kart.read_bytes() == second_)
        c.kart.write_text("changed by hand")
        kart(third_, "0.3.0")
        c.play("w =changed A A w =changed-ask A w + w")
        check("an update puts changed files right, after asking", c.kart.read_bytes() == third_ and "version=0.3.0\n" in c.record())

    def more_updates(c: Card) -> None:   # the only part that changes maker/dungeon.zip
        patch("maker/dungeon.zip", third_, "0.4.0", DUNGEON, "DungeonMP", ("2.7.7",), True, None)
        text = c.play("w D A A w =wants-login B w + w")
        check("an update that wants the login is asked about", "dungeon.zip -> 200" in text and c.dungeon.read_bytes() == second_)
        patch("maker/dungeon.zip", third_, "0.4.0", mod="DungeonMP", login=False, key=None)
        c.play("w D A A w =another-game A w + w")
        check("a link that now leads to another game's patch is refused", c.dungeon.read_bytes() == second_ and c.kart.read_bytes() == first)

    def unusable(c: Card) -> None:
        patch("old.zip", first, "0.1.0", "0100ABCD00050000", "OldRacerMP", ("3.0.5",))
        patch("elsewhere.zip", first, "0.1.0", "0100ABCD00990000", "NobodyMP")
        (OUT / "files/page.html").write_text("<html>the page that shows the zip</html>")
        kept = c.files()
        said = "".join(c.play(f"w k:{link} Y w ={what} A w + w") for link, what in (
            (f"{files}/page.html", "a-page"), (f"{files}/old.zip", "other-version"), (f"{files}/elsewhere.zip", "not-here"), ("ftp://a.example/x.zip", "bad-link")))
        check("links that lead to nothing usable change nothing", kept == c.files() and "OldRacerMP 0.1.0 is for version 3.0.5" in said
              and "isn't on this console" in said and "Use the link of the file itself" in said and "a.example/x.zip ->" not in said.replace("[https://] -> ftp://a.example/x.zip", ""))
        text = c.play(f"w k:{files}/nothing.zip Y w =gone A w Y w + w")
        check("a link that didn't work is still there the next time", kept == c.files() and f"[{files}/nothing.zip] -> (given up)" in text)

    def another(c: Card) -> None:
        patch("other.zip", second_, "9.0.0", mod="TurboKartMP", key=stranger)
        text = c.play(f"w A k:{files}/other.zip Y w =instead B w + w")
        check("another patch for the game isn't used when the player says no", "other.zip -> 200" in text and c.kart.read_bytes() == first)
        c.play(f"w A k:{files}/other.zip Y w A w =instead-done + w")
        check("and takes the first one's place when they say yes", c.kart.read_bytes() == second_ and "name=TurboKartMP\n" in c.record() and f"link={files}/other.zip\n" in c.record())
        c.play("w A X =remove A w =removed + w")
        check("removing takes the kart's folder away, and only that", not (c.contents / KART).exists() and not c.record() and c.dungeon.read_bytes() == second_)
        text = c.play("w D D A A w + w")
        check("the link of the removed patch is offered again", f"[{files}/other.zip] -> (given up)" in text)
        c.play("w A X A w + w")
        check("removing brings the other mod back", c.dungeon.read_text() == "another mod")

    def before_links(c: Card) -> None:   # what the test builds before links left on the card
        patch("again.zip", third_, "0.3.0")
        path = c.state / f"installed/{KART}.txt"
        path.write_bytes("".join(s for s in path.read_text().splitlines(True) if not s.startswith(("link=", "signer=", "for="))).replace("name=StarKartMP", "game=starkartmp").encode())
        c.play(f"w =without-link A =without-link-page k:{files}/again.zip A w A w + w")
        check("a patch from before links can be given one", c.kart.read_bytes() == third_ and f"link={files}/again.zip\n" in c.record() and "name=StarKartMP\n" in c.record())

    def own_system(_: Card) -> None:   # off the emuMMC nothing is written for a game
        c = Card("own-system")
        text = c.play(f"e:0 w - w =own-system k:{files}/kart.zip Y w =own-system-add A w + w")
        check("nothing is fetched or installed on the console's own system", "download:" not in text and not c.contents.exists())

    def sign_out(c: Card) -> None:
        c.play("w - =sign-out A w =signed-out + w")
        check("signing out takes the login from the game too", not c.login.exists() and c.kart.exists())
        check("signing out ends the key and deletes it", "DELETE /identity/v1/play-keys/89abcdef" in Server.seen and not (c.state / "accounts.dat").exists())

    # ---- the servers of a game. How far one is, is in its name (tests/sys_pc.c): ms24.kart.example is 24 ms away
    def listed(address: str, name: str, players: int = 0, capacity: int = 50, region: str = "", identity: str | None = base, **more) -> dict:
        return {"id": name, "endpoint": address, "name": name, "region": region, "version": "0.4.5", "players": players, "capacity": capacity, "meta": {"queued": 0},
                **({"identity": identity} if identity else {}), **more}

    def chosen(address: str, name: str) -> bytes:
        return f"v=1\naddress={address}\nname={name}\n#end\n".encode()

    def choose_server(_: Card) -> None:
        c = Card("servers")
        file, official = c.contents / KART / "romfs/infinity/server.txt", listed("https://ms24.starkart.example", "Infinity Official", 5, 50, "sa-east", official=True)
        frankfurt = listed("https://ms190.frankfurt.example:8443", "Frankfurt Races", 12, 64, "eu-central")
        everybody = [frankfurt, listed("https://off.club.example", "Sunday Club", 0, 20, "us-west"), official, listed("https://ms12.league.example", "Private League", 8, 16, "sa-east", None),
                     listed("https://ms95.miami.example", "Miami Nights", 3, 32, "us-east")]
        Server.servers["starkartmp"] = everybody
        patch("choice.zip", first, "0.1.0", servers="starkartmp")
        text = c.play(f"w A , w k:{files}/choice.zip Y w A w =server-page B =server-card R w =servers D D D D =servers-end B + w")
        check("a new patch gets the closest official server", file.read_bytes() == chosen("https://ms24.starkart.example", "Infinity Official") and "servers=starkartmp\n" in c.record())
        check("each server is asked once how far it is, and one with accounts of its own isn't used", all(text.count(f"distance: {e['endpoint'][8:].split(':')[0]}:") == 1 for e in everybody))
        c.play("w L w D D A w =server-picked + w")
        check("the player can pick another", file.read_bytes() == chosen("https://ms95.miami.example", "Miami Nights"))
        c.play("w A R w D A w =server-picked-page + w")
        check("also on the game's page", file.read_bytes() == chosen("https://ms190.frankfurt.example:8443", "Frankfurt Races"))
        c.play("w =server-kept + w")
        check("their choice stays when the app starts again, closest or not", file.read_bytes() == chosen("https://ms190.frankfurt.example:8443", "Frankfurt Races"))
        c.play("w R w D D A w =server-own-accounts A + w")
        check("one that doesn't take the player's account can't be picked", file.read_bytes() == chosen("https://ms190.frankfurt.example:8443", "Frankfurt Races"))
        c.play(f"w g:{KART} R w U A w =server-game-open + w")
        check("nor any while the game is open", file.read_bytes() == chosen("https://ms190.frankfurt.example:8443", "Frankfurt Races"))
        Server.servers["starkartmp"] = [e for e in everybody if e is not frankfurt]
        text = c.play("w =server-gone R w =servers-gone + w")
        check("the picked one stays when it is off the list, and is asked how far it is", "distance: ms190.frankfurt.example:8443" in text and file.read_bytes() == chosen("https://ms190.frankfurt.example:8443", "Frankfurt Races"))
        Server.servers["starkartmp"] = None
        text = c.play("w R w =servers-unreachable X w B + w")
        check("and when the directory can't be reached", file.read_bytes() == chosen("https://ms190.frankfurt.example:8443", "Frankfurt Races") and text.count("log: servers: starkartmp, http 404") == 3)   # at the start, with R and with X
        Server.servers["starkartmp"] = everybody
        c.play("w A X w A w + w")
        check("the file goes with the patch", not (c.contents / KART).exists())
        c.play(f"w k:{files}/choice.zip Y w A w + w")
        check("and the choice is still known when the patch comes back", file.read_bytes() == chosen("https://ms190.frankfurt.example:8443", "Frankfurt Races"))
        c.play("w R w U U U U U A w =server-automatic + w")
        check("back to the automatic one", file.read_bytes() == chosen("https://ms24.starkart.example", "Infinity Official"))
        neighbour, second = listed("https://ms9.neighbour.example", "Neighbour", 1, 8), listed("https://ms15.second.example", "Infinity Second", 1, 50, official=True)
        Server.servers["starkartmp"] = [neighbour, *everybody]
        text = c.play("w R w =servers-official-first + w")
        check("a community server that is closer isn't taken by itself", file.read_bytes() == chosen("https://ms24.starkart.example", "Infinity Official") and f"servers: {KART} on https://ms24.starkart.example, 24 ms, automatic" in text)
        Server.servers["starkartmp"] = [neighbour, *everybody, second]
        c.play("w + w")
        check("an official one that is closer is, from the next start on", file.read_bytes() == chosen("https://ms15.second.example", "Infinity Second"))
        Server.servers["starkartmp"] = [neighbour, listed("https://off.starkart.example", "Infinity Official", official=True)]
        c.play("w A =server-automatic-page R w =servers-no-official + w")
        check("when no official one answers, the closest of the others", file.read_bytes() == chosen("https://ms9.neighbour.example", "Neighbour"))
        Server.servers["starkartmp"] = [*(listed(f"https://ms{k}.club{k}.example", f"Club {k}") for k in range(30, 90)), official]
        text = c.play("w + w")
        check("of a long list the official ones are measured in any case", file.read_bytes() == chosen("https://ms24.starkart.example", "Infinity Official") and text.count("distance: ") == 50)
        Server.servers["starkartmp"] = [second, *everybody]
        c.play(f"g:{KART} w + w")
        check("nothing changes under an open game", file.read_bytes() == chosen("https://ms24.starkart.example", "Infinity Official"))
        patch("choice.zip", second_, "0.2.0")
        c.play("w A A w B R =no-choice + w")
        check("a version that names no app loses the file, and its sign-in", c.kart.read_bytes() == second_ and not c.login.exists() and not file.exists())

    def other_accounts(_: Card) -> None:   # a patch that needs no account goes, one that needs it comes
        c = Card("other-accounts")
        file = c.contents / KART / "romfs/infinity/server.txt"
        Server.servers["mixedkartmp"] = [listed("https://ms12.league.example", "Private League", identity=None)]
        patch("free.zip", first, "0.1.0", login=False, servers="mixedkartmp")
        patch("account.zip", second_, "0.2.0", servers="mixedkartmp")
        c.play(f"w A , w k:{files}/free.zip Y w A w R w D A w + w")
        was = file.read_bytes()
        c.play(f"w k:{files}/account.zip Y w A w =server-other-accounts + w")
        check("a server that doesn't take the account of the next patch isn't kept", was == chosen("https://ms12.league.example", "Private League") and c.kart.read_bytes() == second_ and not file.exists())

    def no_directory(_: Card) -> None:   # from the start: the patch plays where its maker says, until the app knows better
        c = Card("no-directory")
        patch("early.zip", first, "0.1.0", servers="latekartmp")
        c.play(f"w A , w k:{files}/early.zip Y w A w B =server-unknown + w")
        file = c.contents / KART / "romfs/infinity/server.txt"
        was_there = file.exists()
        Server.servers["latekartmp"] = [listed("https://ms40.late.example", "Late")]
        c.play("w + w")
        check("without the directory a patch gets no server, and one as soon as it is there", c.kart.is_file() and not was_there and file.read_bytes() == chosen("https://ms40.late.example", "Late"))

    def by_link(_: Card) -> None:   # the sign-in of a patch that isn't from the list
        c = Community("by-link")
        file = f"{files}/by-link"
        both = "0100ABCD00060000"
        patch("by-link/tested.zip", first, "0.1.0", servers="starkartmp")
        patch("by-link/spoof.zip", second_, "0.1.0", mod="FreeKartMP", servers="turbokartmp", key=stranger)
        patch("by-link/nameless.zip", third_, "0.1.0", mod="NamelessMP")
        turbo = c.offer("turbokartmp", "TurboKartMP", second_, "2.0.0")
        star = c.offer("starkartmp", "StarKartMP", first, title=both, versions=("1.0.1",))
        c.publish(turbo, star)
        key = lambda app: f"\nkey={app_key(app)}\n"
        tests = lambda app: Server.seen.count(f"{c.name}: testing key for {app}")
        c.play("w A , w A w A A w A w + w")
        check("a patch of the list asks for no testing key", key("turbokartmp") in c.login.read_text() and not tests("turbokartmp"))
        c.play(f"w k:{file}/spoof.zip Y w =link-ask A w =link-no-key A =link-no-key-list A A =link-no-key-page + w")
        check("one by link that names an app gets no key from somebody who doesn't test it", c.kart.read_bytes() == second_ and "app=\n" in c.record() and tests("turbokartmp") == 1 and not c.login.exists())
        asked = c.keys("turbokartmp")
        c.play("w + w")
        check("and is asked about again at the next start, as testing alone", tests("turbokartmp") == 2 and c.keys("turbokartmp") == asked and not c.login.exists())
        Server.testers.add("turbokartmp")
        c.play("w + w")
        check("so it signs in once the player became a tester", key("turbokartmp") in c.login.read_text())
        c.play("w + w")
        check("and isn't asked about any more", tests("turbokartmp") == 3)
        c.play(f"w k:{file}/nameless.zip Y w A w =link-nameless + w")
        check("one that names no app gets none, and loses the one before it", c.kart.read_bytes() == third_ and not c.login.exists())
        # An app has one key here. Its patch of the list and its developer's own, each for another game, have the same.
        c.play(f"w k:{file}/tested.zip Y w A w =link-tested A A =link-tested-page + w")
        other = c.contents / both / "romfs/infinity/login.txt"
        check("a tester's patch gets a key", key("starkartmp") in c.login.read_text() and tests("starkartmp") == 1)
        c.play("w D A w A A w A w + w")
        check("a patch of the list, of that app and for another game, brings both a new one, made for testing", other.read_text() == c.login.read_text() and key("starkartmp") in other.read_text() and c.keys("starkartmp") == 1 and tests("starkartmp") == 2)
        Server.deaf.add(c.name)
        c.login.unlink()
        c.play("w =link-no-answer + w")
        check("without an answer nobody loses a key", other.is_file() and not c.login.exists())
        Server.deaf.discard(c.name)
        Server.testers.discard("turbokartmp")
        c.login.write_text(f"v=1\nname=PlayerOne\nkey={PLAY_KEY}\nuid={UID}\n#end\n")
        c.play("w + w")
        check("the player's own key, from a test build, doesn't stay in a patch", key("starkartmp") in c.login.read_text() and PLAY_KEY not in c.login.read_text())

    # ---- Infinity's list. These parts make their own cards, and each has a list that no other part changes
    def picture(color: str) -> str:
        image, out = Image.new("RGB", (256, 256), color), io.BytesIO()
        ImageDraw.Draw(image).ellipse((48, 48, 208, 208), fill="white")
        image.save(out, "PNG")
        name = hashlib.sha256(out.getvalue()).hexdigest()
        Server.pictures[name] = out.getvalue()
        return name

    class Community(Card):
        """A console whose Infinity has a list, which nobody else changes."""
        def __init__(self, name: str) -> None:
            super().__init__(name, identity=f"{base}/community/{name}")
            self.name = name

        def zip(self, app: str, version: str) -> Path:
            return OUT / "files" / self.name / f"{app}-{version}.zip"

        def offer(self, app: str, mod: str, module: bytes, version: str = "0.1.0", title: str = KART, versions: tuple = ("4.0.1",), login: bool = True, key=signer, servers: str = "", **more) -> dict:
            path = self.zip(app, version)
            patch(f"{self.name}/{path.name}", module, version, title, mod, versions, login, key, servers)
            data = path.read_bytes()
            return {"state": "ok", "app": app, "name": mod, "about": f"{mod} plays on servers of its own.", "developer": "Some Body", "verified": True, "picture": "", "gameId": title,
                    "gameVersions": list(versions), "version": version, "patchFormat": 1, "url": f"{files}/{self.name}/{path.name}", "size": len(data),
                    "sha256": hashlib.sha256(data).hexdigest(), "signer": make_patch.public(key), "login": login, "servers": servers, "approved": 1798070400, **more}

        def publish(self, *entries: dict) -> None:   # sealed by the owner, unless the entry comes with a seal of its own
            Server.lists[self.name] = {"format": 1, "platform": "switch", "patches": [app_test.sealed(e, seal) if e["state"] == "ok" and "seal" not in e else e for e in entries]}

        def keys(self, app: str) -> int:
            return Server.seen.count(f"{self.name}: key for {app}")

    def fetched(text: str, what: str = "/files/") -> int:
        return sum(s.startswith("download:") and what in s for s in text.splitlines())

    def browse() -> None:
        c = Community("browse")
        star = c.offer("starkartmp", "StarKartMP", first, verified=True, developer="PlayerOne", picture=picture("#8a6bff"),
                       about="Races for up to twelve players, with everybody who plays StarKartMP on a PC. Friends join each other's rooms, and the results count for the season. New cups arrive "
                             "every month, and there is a server for each part of the world, so that nobody waits for long.")
        turbo = c.offer("turbokartmp", "TurboKartMP", second_, "2.0.0", key=stranger, picture=picture("#ff40b8"), verified=False)
        dungeon = c.offer("dungeonmp", "DungeonMP", third_, title=DUNGEON, versions=("2.7.7",), login=False, picture=picture("#2fe0ff"))
        old = c.offer("oldracermp", "OldRacerMP", first, title="0100ABCD00050000", versions=("3.0.5",))
        away = c.offer("nobodymp", "NobodyMP", first, title="0100ABCD00990000", picture="f" * 64)
        nokey = c.offer("nokeymp", "NoKeyMP", first, title="0100ABCD00060000", versions=("1.0.1",))
        c.publish(away, star, turbo, old, dungeon, nokey)
        # A game's patches are behind the game, and one for a game that this console doesn't have is nowhere. Games with patches come first:
        # Star Kart, Dungeon, Old Racer, Quest.
        text = c.play("w A , w =badges A w =list D A =offer-2 B U A w =offer B B D A w =list-one B D A =list-other-version B D D =badges-end + w")
        check("the patches are shown, and nothing is fetched by itself", not fetched(text) and not c.contents.exists())
        check("its pictures come from Infinity, each once", all(text.count(f"pictures/{e['picture']}.png -> 200") == 1 for e in (star, turbo, dungeon)))
        check("nothing is asked about a patch whose game isn't on this console", "f" * 64 not in "".join(Server.seen))
        text = c.play("w A w A A w =turn-on B w + w")
        check("a patch isn't turned on when the player says no", fetched(text) == 1 and not c.kart.exists())
        text = c.play("w A w A A w A w =turned-on B =list-on B =ready + w")
        check("a patch of the list is turned on", c.kart.read_bytes() == first and "app=starkartmp\n" in c.record() and f"package={star['sha256']}\n" in c.record())
        check("it plays with a key for that app alone", c.login.read_bytes() == f"v=1\nname=PlayerOne\nkey={app_key('starkartmp')}\nuid={UID}\n#end\n".encode())
        check("the pictures are kept on the card", not fetched(text, "pictures/" + star["picture"]))
        asked = c.keys("starkartmp")
        text = c.play("w A w A =listed-page A w =listed-newest + w")
        check("the newest one is not fetched again, and its key is renewed", not fetched(text) and c.kart.read_bytes() == first and asked and c.keys("starkartmp") == asked + 1)

    def others() -> None:
        c = Community("others")
        c.publish(c.offer("starkartmp", "StarKartMP", first), c.offer("turbokartmp", "TurboKartMP", second_, "2.0.0", key=stranger), c.offer("oldracermp", "OldRacerMP", first, title="0100ABCD00050000", versions=("3.0.5",)),
                  c.offer("nokeymp", "NoKeyMP", first, title="0100ABCD00060000", versions=("1.0.1",)))
        c.play("w A , w A w A A w A w + w")
        c.play("w D D A w A A w A w =no-key A w + w")
        check("a patch that gets no key isn't turned on", c.keys("nokeymp") == 1 and not (c.contents / "0100ABCD00060000").exists())
        text = c.play("w D A w A =offer-version A w + w")
        check("one for another version of the game can't be", not fetched(text))
        # A game has one patch: another app's takes its place, after asking. Then back to the first.
        c.play("w A w D A w A w =offer-instead A w =instead-on B =instead-list + w")
        check("another app's patch takes the first one's place", c.kart.read_bytes() == second_ and "app=turbokartmp\n" in c.record() and app_key("turbokartmp") in c.login.read_text())
        c.play("w A w D A A w A w + w")
        check("and the other way round", c.kart.read_bytes() == first and app_key("starkartmp") in c.login.read_text())

    def exact() -> None:   # only the file on the list, only from the same signer
        c = Community("exact")
        c.publish(c.offer("starkartmp", "StarKartMP", first, picture="e" * 64))
        c.play("w A , w A w A A w A w =only-one + w")
        check("a picture that isn't there is only missing", c.kart.is_file() and not (c.state / f"pictures/{'e' * 64}.png").exists())
        path, good = c.zip("starkartmp", "0.2.0"), c.offer("starkartmp", "StarKartMP", second_, "0.2.0")
        c.publish(good)
        data = path.read_bytes()
        for name, changed in (("same-size", data[:-1] + bytes([data[-1] ^ 1])), ("longer", data + b"x")):
            path.write_bytes(changed)
            text = c.play(f"w =update-there-{name} A A w =swapped-{name} A w + w")
            check(f"a file that was swapped behind its link is refused ({name})", "starkartmp-0.2.0.zip -> 200" in text and c.kart.read_bytes() == first and "version=0.1.0\n" in c.record())
        path.write_bytes(data)
        for what, wrong in (("version", {"version": "0.2.1"}), ("game versions", {"gameVersions": ["4.0.1", "4.0.2"]}), ("sign-in", {"login": False}), ("signature", {"signer": make_patch.public(stranger)}), ("servers", {"servers": "othermp"})):
            c.publish({**good, **wrong})
            text = c.play(f"w A A w =differs-{what.replace(' ', '-')} A w + w")
            check(f"an entry that says something else than its zip is refused ({what})", f"about its {what}" in text and c.kart.read_bytes() == first)
        c.publish(c.offer("starkartmp", "StarKartMP", third_, "0.2.5", key=stranger))
        text = c.play("w A A w =list-other-signer A w + w")
        check("an update that somebody else signed is refused, on the list or not", "isn't signed by the one" in text and c.kart.read_bytes() == first)
        c.publish(good)
        c.play("w A A w =list-updated + w")
        check("an update of the list is installed", c.kart.read_bytes() == second_ and "version=0.2.0\n" in c.record() and "app=starkartmp\n" in c.record())

    def other_version() -> None:   # the newest patch is for a game version that this console doesn't have
        c = Community("other-version")
        c.publish(c.offer("starkartmp", "StarKartMP", first))
        c.play("w A , w A w A A w A w + w")
        c.publish(c.offer("starkartmp", "StarKartMP", second_, "0.2.0", versions=("4.0.2",)))
        text = c.play("w =newer-doesnt-fit A =newer-doesnt-fit-page A w =newer-doesnt-fit-asked A w + w")
        check("a newer patch for another version of the game is no update", c.kart.read_bytes() == first and "is for version 4.0.2 of Star Kart Example. Yours is 4.0.1." in text)
        c.publish(c.offer("starkartmp", "StarKartMP", third_, "0.3.0", versions=("4.0.1", "4.0.2")))
        c.play("w =newer-fits A A w + w")
        check("one for both is", c.kart.read_bytes() == third_)

    def refused() -> None:   # Infinity doesn't take the sign-in any more
        c = Community("refused")
        c.publish(c.offer("starkartmp", "StarKartMP", first))
        c.play("w A , w A w A A w A w + w")
        before = c.login.read_bytes()
        for what, why in (("privacy", (403, "PRIVACY_REQUIRED", "accept it first")), ("ended", (401, "PIN_WRONG", "wrong PIN")), ("banned", (403, "BANNED", "This account is banned from Infinity."))):
            Server.refuses[c.name] = why
            text = c.play(f"w =refused-{what} A , =refused-{what}-after + w")
            check(f"the player reads why their games can't sign in ({what})", "account: refused" in text and c.login.read_bytes() == before)
        Server.refuses.pop(c.name)
        text = c.play("w =refused-no-more + w")
        check("and nothing once Infinity takes it again", "account: refused" not in text and c.login.read_bytes() == before)
        # A new privacy policy stops the keys for games, and not the sign-in.
        Server.keyless[c.name] = (403, "PRIVACY_REQUIRED", "accept this server's privacy policy first")
        c.login.unlink()
        text = c.play("w =refused-key A , =refused-key-after A w X w =refused-key-again + w")
        check("a game that gets no key tells the player where to accept the policy", "/me/account" in text and not c.login.exists())
        Server.keyless.pop(c.name)
        c.play("w + w")
        check("and has one again afterwards", c.login.read_bytes() == before)

    def unreachable() -> None:   # the last list is there to look at, and nothing can be turned on from it
        c = Community("unreachable")
        c.publish(c.offer("starkartmp", "StarKartMP", first), c.offer("turbokartmp", "TurboKartMP", second_, "2.0.0"))
        c.play("w A , w A w A A w A w + w")
        kept = c.files()
        Server.lists[c.name] = None
        text = c.play("w =games-old A w =list-old D A w A w =unreachable A w + w")
        check("without Infinity nothing is turned on, and what is installed stays", not fetched(text) and c.files() == kept and c.kart.is_file())
        empty = Community("no-list")
        text = empty.play("w - w =no-list A =no-list-page B X w + w")
        check("a list that isn't there can be asked for again", text.count("log: list: http 404") == 2)
        Server.lists[empty.name] = {"format": 2, "platform": "switch", "patches": []}
        empty.play("w - w =list-too-new + w")

    def any_accounts() -> None:   # a patch that needs no account plays on every server
        c = Community("any-accounts")
        Server.servers["openkartmp"] = [listed("https://ms60.open.example", "Open"), listed("https://ms12.league.example", "Private League", identity=None)]
        c.publish(c.offer("openkartmp", "OpenKartMP", first, login=False, servers="openkartmp"))
        c.play("w - w A w A A w A w =server-any B B + w")
        check("a patch without an account takes the closest of all", (c.contents / KART / "romfs/infinity/server.txt").read_bytes() == chosen("https://ms12.league.example", "Private League") and not c.login.exists())

    def taken_back() -> None:   # off, with the reason, and the game is as before
        c = Community("taken-back")
        star, turbo = c.offer("starkartmp", "StarKartMP", first), c.offer("turbokartmp", "TurboKartMP", second_, "2.0.0")
        c.publish(star, turbo)
        c.play("w A , w A w A A w A w + w")
        shutil.copy(c.zip("starkartmp", "0.1.0"), OUT / "files/by-link.zip")
        linked = Card("linked", identity=c.identity)
        linked.play(f"w - w k:{files}/by-link.zip Y w A w + w")
        c.publish({"state": "withdrawn", "scope": "version", "app": "starkartmp", "name": "StarKartMP", "gameId": KART, "sha256": ["0" * 64, star["sha256"]], "reason": "It breaks saved games."}, turbo)
        c.play(f"g:{KART} w =withdrawn-open + w")
        check("not while the game is open", c.kart.is_file())
        withdrawn, Server.lists[c.name] = Server.lists[c.name], None
        c.play("w =withdrawn-offline + w")
        check("nor from the last list, without a connection", c.kart.is_file())
        Server.lists[c.name] = withdrawn
        c.play("w =withdrawn A w =withdrawn-after + w")
        check("what Infinity withdraws is turned off", not (c.contents / KART).exists() and not c.record())
        linked.play("w - w =withdrawn-link A w =withdrawn-link-list A =withdrawn-link-page + w")
        check("a patch from a link stays", linked.kart.is_file() and "app=\n" in linked.record())
        c.publish(star, turbo)
        c.play("w A w A A w A w + w")
        was_on = c.kart.is_file()
        c.publish(star, {"state": "withdrawn", "scope": "version", "app": "turbokartmp", "name": "TurboKartMP", "gameId": KART, "sha256": [star["sha256"]], "reason": "It isn't ours."})
        c.play("w =withdrawn-elsewhere + w")
        check("another app that had the same file doesn't take this one's back", was_on and c.kart.is_file() and "app=starkartmp\n" in c.record())
        c.play("w A X A w + w")
        c.publish(star, turbo)
        c.play("w A w A A w A w + w")
        was_on = c.kart.is_file()
        c.publish({"state": "paused", "scope": "app", "app": "starkartmp", "name": "StarKartMP", "reason": "Its developer turned crossplay off."}, turbo)
        c.play("w =paused A w + w")
        check("an app that is paused is turned off too", was_on and not (c.contents / KART).exists())
        c.publish(star, turbo)
        c.play("w A w A A w A w X =turn-off A w =turned-off + w")
        check("the player can turn it off", not (c.contents / KART).exists() and not c.record() and not (c.state / f"removed/{KART}.txt").exists())
        c.play("w A w A A w A w + w")
        was_on = c.login.is_file()
        c.play("w - A w + w")
        check("signing out takes its key off the card", was_on and c.kart.is_file() and not c.login.exists())

    def community() -> None:   # patches of developers whom Infinity doesn't trust, which nobody looked at
        c = Community("community")
        theirs = lambda module, version, **more: c.offer("starkartmp", "StarKartMP", module, version, verified=False, **{"seal": "", **more})
        c.publish(theirs(first, "0.1.0"), c.offer("dungeonmp", "DungeonMP", third_, title=DUNGEON, versions=("2.7.7",), login=False, seal=""))
        asked = lambda text: text.count("log: community: ")
        text = c.play("w A , w A A =community-page A w =community-ask B w + w")
        check("a community mod isn't even fetched before the player took the risk", " 2 entries" in text and asked(text) == 1 and not fetched(text) and not c.kart.exists() and not (c.state / "community.txt").exists())
        text = c.play("w A A A w A w =community-on + w")
        check("then it is on, without a second question", fetched(text) == 1 and c.kart.read_bytes() == first and app_key("starkartmp") in c.login.read_text())
        text = c.play("w D A A A w =trusted-ask A w + w")
        check("a trusted developer's patch comes without that question", not asked(text) and c.dungeon.read_bytes() == third_ and "dungeonmp" not in (c.state / "community.txt").read_text())
        c.publish(theirs(second_, "0.2.0"))
        text = c.play("w A A w + w")
        check("nor is it asked again for the same app and developer", not asked(text) and c.kart.read_bytes() == second_)
        c.publish(theirs(third_, "0.3.0", developer="Somebody Else"))
        text = c.play("w A A w =community-other-developer B w + w")
        check("but it is for another developer", asked(text) == 1 and not fetched(text) and c.kart.read_bytes() == second_)
        c.play("w A A w A w =community-installed-page + w")
        check("whose update comes with the yes", c.kart.read_bytes() == third_)
        c.publish(theirs(first, "0.4.0", versions=("4.0.2",), developer="A Third"))
        text = c.play("w A A w A w + w")
        check("nobody is asked about one that doesn't fit the game", not asked(text) and not fetched(text) and "is for version 4.0.2" in text and "A Third" not in (c.state / "community.txt").read_text())
        turbo = c.offer("turbokartmp", "TurboKartMP", second_, "2.0.0", verified=False, seal="")
        c.publish(theirs(third_, "0.3.0", developer="Somebody Else"), turbo)
        text = c.play("w A w D A A w A w =community-instead B w + w")
        check("one that takes another's place says so too", asked(text) == 1 and fetched(text) == 1 and c.kart.read_bytes() == third_)
        c.publish({**turbo, "seal": app_test.sealed(turbo, stranger)["seal"]})
        check("a seal that is there has to be good all the same", " 0 entries" in c.play("w + w"))

    def renamed() -> None:   # an app that gets another short name and another title, while its patch is on the card
        c = Community("renamed")
        own = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Server)   # with a port of its own: a server of games names its Identity without a path
        own.community = c.name
        threading.Thread(target=own.serve_forever, daemon=True).start()
        c.identity = f"http://127.0.0.1:{own.server_port}"
        near, picked = (listed(f"https://ms{ms}.cup.example", name, identity=c.identity, official=True) for ms, name in ((20, "Cup One"), (80, "Cup Two")))
        Server.servers["oldcupmp"] = [near, picked]
        theirs = lambda app, name, module, version, **more: c.offer(app, name, module, version, verified=False, **{"servers": "oldcupmp", **more})
        cup = theirs("oldcupmp", "OldCupMP", first, "0.5.0")
        c.publish(cup)
        server = c.contents / KART / "romfs/infinity/server.txt"
        c.play("w A , w A A A w A w R w D D A w + w")
        check("a patch is there, and a server is picked", c.kart.read_bytes() == first and server.read_bytes() == chosen("https://ms80.cup.example", "Cup Two") and "app=oldcupmp\n" in c.record() and app_key("oldcupmp") in c.login.read_text())
        paused, unknown = Card("renamed-paused", c, c.identity), Card("renamed-unknown", c, c.identity)
        Server.names[c.name] = {"oldcupmp": "new-cup"}
        alias_first = Card("renamed-alias-first", c, c.identity)
        text = alias_first.play("w =renamed-alias-first A A w + w")
        check("the server says it before the list has the new name: nothing changes", not fetched(text) and "names: http 200, 1 changed" in text and alias_first.kart.read_bytes() == first
              and alias_first.record() == c.record() and (alias_first.contents / KART / "romfs/infinity/server.txt").read_bytes() == chosen("https://ms80.cup.example", "Cup Two"))
        del Server.names[c.name]
        c.publish({**cup, "app": "new-cup", "name": "New-Cup"})   # the same file
        text = unknown.play("w =renamed-unknown A A A w =renamed-unknown-update A w + w")
        check("while the server doesn't say that it is the same app, the patch stays as it is", unknown.kart.read_bytes() == first and not fetched(text) and unknown.record() == paused.record() and unknown.login.is_file())
        Server.names[c.name] = {"oldcupmp": "new-cup", "elsewhere": "else"}
        text = c.play("w =renamed A =renamed-page A w =renamed-newest + w")
        check("the patch is the same under the new name, and the list has it as the newest", not fetched(text) and "names: http 200, 2 changed" in text and c.kart.read_bytes() == first and "app=oldcupmp\n" in c.record())
        check("the key is one of the app under its new name", app_key("new-cup") in c.login.read_text())
        silent = Card("renamed-silent", c, c.identity)
        c.publish(theirs("new-cup", "New-Cup", second_, "0.6.0"))
        text = c.play("w =renamed-update A A w =renamed-updated + w")
        check("its update comes without the question about its developer", "community: " not in text and c.kart.read_bytes() == second_ and "app=new-cup\n" in c.record() and "name=New-Cup\n" in c.record())
        check("the player's server stays while the patch has the game's old name in it", server.read_bytes() == chosen("https://ms80.cup.example", "Cup Two"))
        check("and the versions are one count", f"new-cup {KART}=0.6.0\n" in (c.state / "versions.txt").read_text() and "oldcupmp" not in (c.state / "versions.txt").read_text())
        Server.servers["new-cup"] = Server.servers.pop("oldcupmp")
        c.publish(theirs("new-cup", "New-Cup", third_, "0.7.0", servers="new-cup"))
        c.play("w A A w R w =renamed-servers + w")
        check("also when the patch itself has the new name", c.kart.read_bytes() == third_ and server.read_bytes() == chosen("https://ms80.cup.example", "Cup Two") and "servers=new-cup\n" in c.record())
        del Server.names[c.name]
        was = "app=oldcupmp\n" in silent.record()
        text = silent.play("w A A w + w")
        check("the card knows the names when the server doesn't tell them", was and "names: http 404" in text and "community: " not in text and silent.kart.read_bytes() == third_ and "app=new-cup\n" in silent.record())
        Server.names[c.name] = {"oldcupmp": "new-cup"}
        c.publish({"state": "paused", "scope": "app", "app": "new-cup", "name": "New-Cup", "reason": "Its developer turned crossplay off."})
        paused.play("w =renamed-paused A w + w")
        check("what takes the app back takes the patch from before too", not (paused.contents / KART).exists())
        own.shutdown()

    def seals() -> None:   # for when seals are needed again: somebody has Infinity's server, and not the owner's key
        c = Community("seals")
        c.env = {"SEAL_NEEDED": "1"}
        star, turbo = c.offer("starkartmp", "StarKartMP", second_, "0.2.0"), c.offer("turbokartmp", "TurboKartMP", third_, "2.0.0")
        c.publish(star, {**turbo, "seal": ""}, app_test.sealed(c.offer("dungeonmp", "DungeonMP", third_, title=DUNGEON, versions=("2.7.7",), login=False), stranger))
        text = c.play("w A , w =unsealed A w A A w A w + w")
        check("a patch that the owner didn't seal isn't there", "3 entries" not in text and " 1 entries" in text and c.kart.read_bytes() == second_)
        c.publish({**turbo, "app": "starkartmp", "version": "0.3.0", "seal": app_test.sealed(star, seal)["seal"]})
        text = c.play("w =unsealed-update A A w + w")
        check("nor is an update with another version's seal", " 0 entries" in text and not fetched(text) and c.kart.read_bytes() == second_)
        older = c.offer("starkartmp", "StarKartMP", first, "0.1.0")
        c.publish({"state": "withdrawn", "scope": "version", "app": "starkartmp", "name": "StarKartMP", "gameId": KART, "sha256": [star["sha256"]], "reason": "It breaks saved games."}, older)
        text = c.play("w A w =older-hidden A w + w")
        check("a version taken back doesn't bring an older one, sealed or not", not c.kart.exists() and not fetched(text))
        c.play("w X w A w A A w A w + w")
        check("not the next time either", not c.kart.exists() and f"starkartmp {KART}=0.2.0\n" in (c.state / "versions.txt").read_text())
        c.publish(c.offer("starkartmp", "StarKartMP", third_, "0.2.1"))
        c.play("w A w A A w A w + w")
        check("a newer one is taken", c.kart.read_bytes() == third_ and f"starkartmp {KART}=0.2.1\n" in (c.state / "versions.txt").read_text())
        c.play("w A X A w + w")
        removed = not c.kart.exists() and not c.record()
        c.publish({**older, "gameId": KART.lower()})
        text = c.play("w A w A A w A w + w")
        check("removing a patch doesn't make the app forget its version", removed and " 1 entries" in text and not fetched(text) and not c.kart.exists())
        c.publish(c.offer("starkartmp", "StarKartMP", third_, "0.2.1"))
        c.play("w A w A A w A w + w")
        check("and the same version can come back", c.kart.read_bytes() == third_)

    def picture_of_screen(path: Path) -> None:
        Image.open(path).convert("RGB").resize((1280, 720), Image.LANCZOS).save(path.with_suffix(".png"))
        path.unlink()

    with ThreadPoolExecutor(10) as pool:
        jobs = [pool.submit(part) for part in (browse, others, exact, community, other_version, refused, taken_back, unreachable, any_accounts, renamed, seals)]
        card = pool.submit(basics).result()
        parts = (updates, more_updates, unusable, another, before_links, own_system, sign_out, choose_server, no_directory, other_accounts, by_link)
        jobs += [pool.submit(part, copy) for part, copy in [(part, Card(part.__name__, card)) for part in parts]]
        for job in jobs:
            job.result()
        list(pool.map(picture_of_screen, sorted(OUT.glob("*.bmp"))))
    server.shutdown()
    print(f"{len(list(OUT.glob('*.png')))} pictures in {OUT}; {len(FAILED)} failed")
    for path in (OUT / "files", OUT / "cards"):
        if "--keep" not in sys.argv:
            shutil.rmtree(path, ignore_errors=True)
    for name in ("signer.key", "stranger.key", "seal.key"):
        (OUT / name).unlink()
    return bool(FAILED)


if __name__ == "__main__":
    sys.exit(main())
