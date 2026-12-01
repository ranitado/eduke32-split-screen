# EDuke32 Split-Screen

Fork of EDuke32 adding native 2-4 player split-screen support for Duke Nukem 3D, on PC and on Xbox Series X|S (Developer Mode).

<p align="center">
  <img src="docs/images/main-screen-cover.png" alt="EDuke32 Split-Screen title screen" width="820">
</p>

This project is maintained by **Ranitado**. It is based on EDuke32, whose official upstream repository is:

https://voidpoint.io/terminx/eduke32

## What This Adds

- Native local split-screen for 2, 3, and 4 players.
- Gamepad-focused local multiplayer, with per-player controller and player setup.
- Cooperative save/load support.
- Optional Extra Content support for Duke Caribbean, Duke It Out in D.C., and Nuclear Winter when the user provides the required legal addon files.
- Various general adjustments to improve the overall experience in both single-player and split-screen co-op.

## Requirements

- Windows x64, or an Xbox Series X|S in Developer Mode.
- A legal copy of Duke Nukem 3D.
- The original game data file, usually named `DUKE3D.GRP`.
- One gamepad per split-screen player, unless keyboard/mouse is assigned to one player.

This repository and its releases do **not** include `DUKE3D.GRP` or any commercial Duke Nukem 3D game data.

Optional Extra Content packs also require the user to provide their own legal addon files. They are not included in this repository or in release downloads.

## Installing the Windows Release

1. Download `eduke32-split-screen-v0.7-windows-x64.zip` from the GitHub release.
2. Extract it to a new folder.
3. Copy your legal `DUKE3D.GRP` into that same folder.
4. Run `eduke32-split-screen.exe`.

Do not copy old `eduke32.cfg` files into the release folder unless you want to keep existing settings. For the intended default controls, start with a fresh config.

## Installing on Xbox Series X|S (Developer Mode)

You need an Xbox in Developer Mode (Dev Home) and a PC on the same network.

1. Download `eduke32-split-screen-v0.7-xbox.zip` from the GitHub release and extract it on the PC.
   It holds the app (`eduke32-split-screen-v0.7.msix`) and the C++ runtime it needs
   (`Microsoft.VCLibs.x64.14.00.appx`).
2. On the Xbox, open **Dev Home**, turn on **Remote Access** (Device Portal) and note the address
   it shows, for example `https://192.168.1.20:11443`.
3. Open that address in a browser on the PC (accept the certificate warning). Under
   **My games & apps** choose **Add**, pick the `.msix`, choose **Next**, add
   `Microsoft.VCLibs.x64.14.00.appx` as a dependency and choose **Start**.
4. In Dev Home, select **Duke Nukem 3D Split-Screen**, open **View details** and set
   **App type** to **Game** (it then gets the console's full graphics power).
5. Give it your `DUKE3D.GRP`, in either of these ways:
   - **USB drive:** copy it into a folder named `DukeSplitScreen` on a USB drive, plug the drive
     into the Xbox and start the game. It copies the file into its own storage the first time,
     so the drive isn't needed afterwards.
   - **Device Portal:** start the game once (it will say the game data is missing), then in the
     Device Portal open **File explorer** → **LocalAppData** → `Ranitado.EDuke32SplitScreen_...` →
     **LocalState** and upload `DUKE3D.GRP` there.

To update, install the new `.msix` the same way. Settings and saves are kept.

The same `DukeSplitScreen` folder also gives music to
[Rednukem Split-Screen](https://github.com/ranitado/rednukem-split-screen) (Duke Nukem 64) on Xbox.

Extra Content (Duke Caribbean, Duke It Out in D.C., Nuclear Winter) has not been tested on Xbox
yet. How the Xbox version is built is described in
[platform/UWP/README.md](platform/UWP/README.md).

## Controls

Default keyboard/mouse controls for player 1 use a modern FPS-style layout:

- Move: `W`, `A`, `S`, `D`
- Aim: mouse
- Fire: left mouse button
- Open/use: `E`
- Jump: `Space`
- Crouch: `Ctrl`

Default gamepad controls use an Xbox-style layout:

- Move: left stick
- Aim: right stick
- Jump: `A`
- Menu/select: `Start` / `A`
- Back: `B`
- Fire: right trigger

Controls can be changed from the in-game menus. Player 1 settings are available from the main options menu. Players 2-4 can open their own in-game setup menu with `Start`.

## Split-Screen Notes

- Cooperative and DukeMatch are intended for local split-screen.
- Use `Assign Input` to choose which player receives keyboard/mouse or each gamepad. Player 1 can optionally use keyboard/mouse plus a gamepad.
- Savegames show the player count and support split-screen cooperative sessions.

## Legal

EDuke32 and this fork are distributed under the GNU General Public License version 2. See `LICENSE`.

Duke Nukem 3D is a commercial game. This project does not grant rights to the original game data, artwork, sounds, maps, or trademarks. You need your own legal copy of Duke Nukem 3D to play.

## Building

The Windows x64 project is located under `platform/Windows`. The release builds are produced with Visual Studio 2022 using the `Release|x64` configuration.

## Upstream

This is a source fork of EDuke32, but the GitHub repository is not a GitHub visual fork because the official upstream is hosted on Voidpoint:

https://voidpoint.io/terminx/eduke32
