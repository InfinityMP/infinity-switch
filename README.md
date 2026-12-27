<p align="center">
  <img src="https://raw.githubusercontent.com/InfinityMP/.github/main/profile/banner.png" alt="Infinity" width="100%">
</p>

# Infinity for Switch

**The Infinity app for the Nintendo Switch: sign in once with Discord, choose community patches for your games, and play on community servers.**

[![Discord](https://img.shields.io/badge/Discord-Join%20Infinity-5865F2?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/tseGvPmBED)

## Install it

1. Download [`Infinity.nro`](https://github.com/InfinityMP/infinity-switch/releases/latest/download/Infinity.nro) from the
   [latest release](https://github.com/InfinityMP/infinity-switch/releases/latest).
2. Copy it to `/switch/Infinity/` on the SD card.
3. Open **Infinity** in the homebrew menu, press **A**, and scan the code with your phone to sign in with Discord.
4. Open a game in the list, choose a patch, and turn it on. Then start the game as always, and go online in it.

**To update,** put the new `Infinity.nro` in the place of the old one. Your sign-in and your patches stay. The app doesn't update itself yet.

## What it does

- **Signs you in** with a QR code: scan it with your phone and confirm on Infinity's website. The console keeps a key that can play as you and do nothing
  else. It can't rename or delete your account, and you can end it on the website or in the app.
- **Shows your games** and the patches that developers from the community offer for them. A patch counts as available only when it is for the exact
  version of the game on your console. When several developers have one for the same game, you choose.
- **Turns a patch on or off.** Off means that the game is as it was before: the app deletes what it installed and puts back what it had moved.
- **Chooses a server:** the closest official one, or the one that you pick.
- **Adds a patch by its link**, for one that isn't on Infinity's list.

## What it needs

- **A console with Atmosphère that runs from an emuMMC.** On anything else the app opens, and installs nothing. It was tried on firmware 23.5.0.
- **The version of the game that the patch is for.** The app shows both, and turns no patch on for another version.
- **Internet on the console,** without going through Nintendo: the app looks up addresses itself, so a DNS setting that keeps Nintendo out can stay.

## What it does to the console

- It writes to two places on the SD card: `config/infinity/`, and the folder of a game that you turn a patch on for, `atmosphere/contents/<title id>/`.
- It never touches saves, the console's own system or its network settings.
- Every change is written down first. If the power goes in the middle, the next start puts everything back.
- A patch is somebody else's code, and it runs inside your game. **Infinity doesn't check community mods** and takes no responsibility for what they
  contain or do. The app says so before it installs one, and you install it at your own risk.
- What the app does see to: the file is exactly the one on Infinity's list, an update is signed by whoever signed the patch you have, no patch brings
  anything but the few kinds of files a patch needs, and each gets a key of its own that plays one app. The rules are in
  [docs/patches.md](docs/patches.md).

## Making a patch

Patches are made with the [Infinity SDK](https://github.com/InfinityMP/infinity-sdk/tree/main/switch). [docs/patches.md](docs/patches.md) describes the zip, the
sign-in and the choice of a server.

## Building

On Windows, with [devkitPro](https://devkitpro.org) in `C:\devkitPro` and Python 3.12:

```
git clone --recurse-submodules https://github.com/InfinityMP/infinity-switch
pacman -S switch-dev switch-curl switch-sdl2 switch-sdl2_ttf switch-sdl2_image     (in devkitPro's own shell)
pip install cryptography pillow
python tools/build_app.py --identity https://id.infinitymp.dev --app-key <key>
```

The app is then `build/app/Infinity.nro`. The key names the app to the network: it is a program in the settings of the network's Identity, and without one
nobody can sign in. `--test` makes a build for your own network, which also takes patches from private `http://` addresses.

## Testing

The whole app also runs on a PC, without a console: a folder is the SD card, and a script presses the buttons. These need
[Zig](https://ziglang.org) 0.15, in `PATH` or named by `ZIG`. The last two also need SDL2 for Windows in devkitPro's shell:
`pacman -S mingw-w64-ucrt-x86_64-SDL2 mingw-w64-ucrt-x86_64-SDL2_ttf mingw-w64-ucrt-x86_64-SDL2_image`.

| Command | What it tests |
|---|---|
| `python tools/app_test.py` | Everything but the screen: patches good and bad, the list, the sign-in, and a power cut at each step of a change |
| `python tools/app_preview.py` | The app itself, from the first sign-in to signing out, against a made-up server. It saves a picture of each screen |
| `python tools/v2_test.py --site-exe <site.exe>` | The same against the program that Infinity runs for accounts |

## Layout

```
app/source     the app. sys_nx.c is all that knows the console, ui.c all that draws
app/romfs      its pictures
tests          what stands in for the console on a PC, and samples from Infinity's server
tools          the build and the tests
npln           the code that Infinity's games and apps share (submodule)
infinity-sdk   the kit that makes patches, for the tests (submodule)
```

## License

The GNU Affero General Public License, version 3 or later ([LICENSE](LICENSE)). [NOTICE.md](NOTICE.md) names what comes from others.

This project isn't affiliated with Nintendo. It contains no code, files or keys of theirs or of any game.
