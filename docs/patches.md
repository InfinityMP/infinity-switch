# Patches

A **patch** is one zip on any website, for one game. A player gets one in two ways:

- **From Infinity's list.** Developers from the community put their apps on Infinity and turn on crossplay with the Switch. The app shows
  those for the games on this console, and the player turns on the ones they want.
- **By its link.** The player types it. Nothing depends on one host.

**Infinity doesn't check either of them** and takes no responsibility for what they contain or do. Players install them at their own risk. The app says so
before one by its link, and before one of a developer whom Infinity doesn't trust ("Community mods" below). It has no patch built in. When Infinity gets a proper notice about an app, it takes that app down.

## In the app

| The player wants to | How |
|---|---|
| See what there is | The list of games says it: "2 patches available". **A** on a game shows its patches |
| Turn one on | **A** on the patch, then **A** again. The first time the app says that it is a community mod |
| Add a patch by its link | **Y** in the list of games. The zip says which game it is for |
| See which patch a game uses | The list says it under each game. In the game's patches it is the first one, with "On". **A** opens its page: where it is from, game versions, signer, account, SHA-256 |
| See where a game plays | The list says it under each game: `server: play.example.net · 24 ms` |
| Pick another server | **R** or **L** in the list of games or on a game's page. "Automatic" is the closest official one |
| Update | **A** on that page. The game says "Update" by itself when the list has a new one for its version |
| Turn off, or remove one that came by a link | **X** on that page. The game goes back to how it was |

The games are the only list. Those with a patch come first, then those that there are patches for. Patches for games that
aren't on this console aren't shown anywhere, and patches for another version of a game aren't counted, only shown inside it. A game whose only
patch is the one it uses opens that patch's page at once.

A game has one patch at a time. The app asks before it turns one on, adds one or puts one in another's place. An update runs without a
question, except when it is older than the installed one, wants the player's sign-in for the first time, or finds changed files.

At the start the app checks the player's sign-in, fetches Infinity's list and which apps have another short name now, and looks for the servers of the
patches that are on. It never installs or updates by itself.

## The zip

```
patch.json     which game it is for, and what the player sees
exefs/subsdk4  its code: subsdk0 to subsdk9, and no other name
romfs/...      files it needs. No programs (.nro, .nrr, .nso)
patch.sig      the signature. The list takes no patch without one
README.txt     optional, not installed. LICENSE.txt too
```

```json
{
 "infinity_patch": 1,
 "name": "ExampleMP",
 "version": "0.3.0",
 "game_id": "0123456789ABCDEF",
 "game_versions": ["4.0.1"],
 "login": true,
 "servers": "examplemp"
}
```

| Field | Rule |
|---|---|
| `infinity_patch` | The format, 1. An app that doesn't know the number asks for an app update |
| `version` | The patch's own, such as `0.3.0`, without a `+`. It goes up with every change |
| `game_id` | The game's title id, 16 digits. The files go to `atmosphere/contents/<game_id>/` and nowhere else |
| `game_versions` | Up to 8, each exactly as the console shows it, build number included: `2.7.7.92380`, not `2.7.7` |
| `login` | Optional. `true`: the patch plays as the player ("The sign-in" below), so the app leaves a login in `romfs/infinity/login.txt` of that game, which no other game can read. No zip may bring that file |
| `servers` | Optional. The app's short name at Infinity, such as `examplemp` or `example-mp`, 1 to 24 of `a-z 0-9` with single hyphens between them: the player chooses one of its servers, and the patch reads the choice (below). It isn't the App ID, which starts with `app_`. Without it, or with `""`, the patch plays on the server its maker built in |

One other file in the zip and the app refuses all of it. Above all `exefs/main.npdm`, which says what a game may reach on the console: with it a
patch could read the whole SD card, other games' logins included. Names are plain ASCII, at most 122 characters, and no part of one ends in a dot
or a space: the card drops those, so `login.txt.` would be the login. No file has the name of a folder, in capitals or not, and
`romfs/infinity/login.txt` and `romfs/infinity/server.txt` always count as files: a patch with a folder of that name could never be removed again.
Limits: 48 files, 64 MB. The full rules, which Infinity's site checks too,
are in the documentation of Infinity's Identity, "Crossplay with a console".

If a file on the card, the player's own or of the version before, stands where the patch needs a folder, the app says so before it changes
anything. `tools/rule_cases.py <empty folder>` makes some 80 zips with what this app and Infinity's site should say to each;
`tools/app_test.py` runs them through the app.

`tools/make_patch.py` makes the zip and refuses what the app would refuse:

```
make_patch.py key  my.key
make_patch.py make kart-0.3.0.zip --name ExampleMP --version 0.3.0 --game-id 0123456789ABCDEF --game-version 4.0.1
                   --file exefs/subsdk4=<module> --login --servers examplemp --key my.key
make_patch.py show kart-0.3.0.zip
```

**Which link:**

- For Infinity's list, every version has **a link of its own, and the file behind it never changes**. What is on the list is that one file.
- For players who add it by its link, **keep one link for all versions**: "Update" gets that one again. A git host's "latest release" address does it.

## The server

A patch with `servers` finds the player's choice in `romfs/infinity/server.txt` of its game:

```
v=1
address=https://play.example.net:8460
name=Example
#end
```

- **Read it once, when the game starts.** The app never changes it while the game is open. No zip may bring that file.
- **Without the file, or without its last line `#end`, use the built-in server.** It isn't there until the app has reached the directory once.
- `address` is exactly what the server announces: `http(s)://host[:port]`, no path. A pass (`aud`) has to name it letter by letter. Skip lines you
  don't know.
- **The login goes to Infinity's Identity Provider only**, never to the address in this file. That server gets the pass.

**Where the servers come from:** `GET https://beholder.infinitymp.dev/v2/<servers>/listings`, the directory the PC uses too. A server is there while
it announces itself, and goes 90 s after it stops.

- **Automatic** is the closest official server that answers, as on the PC, and the closest of the others when no official one does.
  How far one is, is the middle of three connections to its address, and nothing is sent. The app looks again each time it opens, and
  measures 50 servers at most: the one in use, then the official ones.
- **Official** means run by the mod's makers. An app has one secret, the same on all of its makers' servers. A server announces itself signed with it, and
  the directory marks it (`official`) for that game alone, wherever it runs. Anybody can host a community server, but without the secret it never gets the
  mark. The secret belongs on those servers only, never in a patch or in public code.
- **A server has to look at the `game` of a pass itself,** and let in its own app's short name alone, or one that
  `gameAliases` says is the same app. Infinity doesn't know where an app's servers are, so
  it can't keep its passes to them.
- **A server the player picked stays** until they pick another, also when it is slow, silent or out of the directory. So does the last one when the
  directory can't be reached. The choice is kept in `config/infinity/servers.txt`, also when the patch is removed.
- **A patch with `login` plays only on servers that take Infinity's accounts.** The others are shown as "Own accounts" and can't be picked.

## Whose it is, and what it is called

- **The name of a patch from the list is the app's name there.** Only one added by its link shows the `name` in its `patch.json`.
- **"By" is the developer** who has the app at Infinity. The page also says where the file comes from, and for a release on GitHub or Codeberg whose
  repository it is: `github.com/<owner>`.
- **An app can change its short name.** Infinity's Identity tells the old ones as `gameAliases` in `GET /identity/v1/keys`, and the app counts both as one:
  the installed patch gets its updates, and the player's server, their yes to a community mod, the highest version and what was taken back stay. The last
  answer is kept in `config/infinity/renamed.txt`. A patch that is out keeps its old `servers`, for the directory answers to both names. While the list has the app under
  both, what it says under the new one counts.

## What the app checks with the list

**Community mods.** A developer's version is on the list as soon as they add it: nobody at Infinity looks at it first.

- Before the app gets a patch of a developer whom Infinity doesn't trust (`"verified": false`), it says who made it, that Infinity doesn't check it and
  takes no responsibility, and that the player installs it at their own risk. Nothing is fetched before the yes.
- What a developer wrote about their app is shown as theirs ("Somebody says: …"), for nobody at Infinity read it before.
- It asks once for an app and its developer together, and keeps the answer in `config/infinity/community.txt`. Updates come without the question. An
  app that gets another developer brings it back.
- For a patch by its link, the question before it is installed says the same each time.
- What the list says rests on Infinity's server alone, `verified` included. Whoever got into it, or into a developer's account, could offer a file of
  their own. An installed patch still takes no update that somebody else signed.

**The seal** is a second yes that Infinity can ask for when it approves patches: its owner signs the app, the version, the file's SHA-256 and size, and
the game with a key that is on no server (the documentation of Infinity's Identity, "The seal"). It is off for now: `SEAL_NEEDED` in `tools/build_app.py`.

- An entry may have an empty seal. One that isn't good for exactly this file, by a key in `SEAL_KEYS`, leaves the entry out.
- With `SEAL_NEEDED`, an entry without a good seal isn't shown at all, so somebody who gets into Infinity's server still can't put a patch on a console.
- To change the key: add the new one beside the old one in an update of the app, seal everything again, then drop the old one.

**What was taken back** comes without a seal in any case:

- The app never offers a version below the highest that was installed, also not when that one is
  taken back. It remembers it for each app and game in `config/infinity/versions.txt`. A player who never had the patch isn't covered by this.
- **Only its own app takes a patch back.** Two apps can offer the same file, so the app goes by the app's short name and the file's hash together. A patch that
  the player added by a link belongs to no app: there the hash alone is enough for the warning, whoever withdrew the file.

The app gets the list again before it turns anything on, and then:

1. The download has the size and the SHA-256 of the list's entry. Otherwise it isn't even opened.
2. The signature is good and from the entry's signer. An update has to be from the signer of the installed one, on the list or not.
3. The game, version, game versions, sign-in and servers in `patch.json` are those of the entry.
4. The rules for files above.

Without a connection the app shows the last list, and turns nothing on or off from it. What is installed stays.

**What Infinity takes back** (a version for good, or an app for now) the app turns off the next time it opens with a connection, and it says why. It leaves a patch
alone that the player added by its link, even if it is the same file, and shows the warning on the game's page. Not while the game is open.

## The sign-in

**No patch gets the player's own key.** A patch is somebody else's code, so the app asks Infinity for a key that plays one app and does nothing else.

- **From the list:** `POST play-keys {"game": "<app>"}`. If the server gives none, the patch isn't turned on.
- **By its link:** `{"game": "<servers>", "testing": true}`. Anybody can write any app into a zip, so the server gives this key only to that app's developer
  and its testers. That is how developers try a version before it is on the list. For everybody else the patch is installed without a sign-in, and the
  app says why: "No sign-in" in the list of games. It asks again at each start. A patch with `login` and without `servers` gets none.
- **An app has one key on this console:** a new one ends the one before. So all patches of an app, for whichever games, get the new one. If one of
  them came by its link, the app asks for a testing key first, which is good for all of them.
- **A key never passes to a patch from elsewhere:** the app deletes it before another app's patch, or one by link, takes the place of the one before.
- **When Infinity doesn't take the console's own sign-in any more** (the player ended it on the website, or has to accept a new privacy policy there), the
  app says at its start what to do. It leaves the patches and their logins as they are.

## The signature

`patch.sig` has two lines, base64url: an Ed25519 public key, and its signature of this text, with every file but `patch.sig`, sorted
by name:

```
infinity patch 1
<sha256>  <name>
```

- **With a signature,** the app keeps the key and takes updates only from its owner. A website that is taken over can't slip in another
  patch. The private key stays with its owner, never in a repository. Whoever loses it has to ask players to remove the patch and add
  it again.
- **Without one,** a patch can only be added by its link, and the app says that nobody signed it. Updates then rest on the website's https alone.
- **What neither solves: a patch's code runs inside the player's game.** The app says so before it adds one, and each
  patch gets a key that is good for one app and nothing else.

## On the SD card

Everything is written down first in `config/infinity/installed/<title id>.txt`, link, signer and app included. If the power goes, the next
start puts everything back. Removing deletes only files that are still what the app wrote, and puts back what was there before. The
link of a removed patch stays in `config/infinity/removed/<title id>.txt`. The last list is in `config/infinity/list.txt`, its pictures in
`config/infinity/pictures/`, the highest versions in `config/infinity/versions.txt`, the servers that the player picked in `config/infinity/servers.txt`, the
community mods they agreed to in `config/infinity/community.txt`, and their sign-in in `config/infinity/accounts.dat`. **Never give that last file to anybody:**
whoever has it can play as that player. The app installs only on an emuMMC and never while the game is open.

## Not there yet

- **Patches for homebrew.** A patch is for a game with a title id, and a homebrew program has none. How the app would recognise one isn't decided.
