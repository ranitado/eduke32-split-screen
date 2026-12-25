# EDuke32 Split-Screen

Fork of EDuke32 adding native 2-4 player split-screen support for Duke Nukem 3D, on PC and on Xbox Series X|S (Developer Mode).

<p align="center">
  <img src="docs/images/main-screen-cover.png" alt="EDuke32 Split-Screen title screen" width="820">
</p>

This project is maintained by **Ranitado**. It is based on EDuke32, whose official upstream repository is:

https://voidpoint.io/terminx/eduke32

## What This Adds

- Native local split-screen for 2, 3, and 4 players, with a horizontal or vertical split for two.
- Gamepad-focused local multiplayer, with per-player controller and player setup.
- Cooperative save/load support.
- Duke Match for 1-4 players with up to 10 Duke Bots (experimental).
- Survival, ten waves of enemies for 1-4 players on five maps (experimental).
- Optional Extra Content support for Duke Caribbean, Duke It Out in D.C., and Nuclear Winter when the user provides the required legal addon files.
- Various general adjustments to improve the overall experience in both single-player and split-screen co-op.

## Requirements

- Windows x64, or an Xbox Series X|S in Developer Mode (tested on Xbox Series S; Series X and
  Xbox One have not been tested).
- A legal copy of Duke Nukem 3D.
- The original game data file, usually named `DUKE3D.GRP`.
- One gamepad per split-screen player, unless keyboard/mouse is assigned to one player.

This repository and its releases do **not** include `DUKE3D.GRP` or any commercial Duke Nukem 3D game data.

Optional Extra Content packs also require the user to provide their own legal addon files. They are not included in this repository or in release downloads.

## Installing the Windows Release

1. Download `eduke32-split-screen-v0.8-windows-x64.zip` from the GitHub release.
2. Extract it to a new folder.
3. Copy your legal `DUKE3D.GRP` into that same folder (see
   [Where to find DUKE3D.GRP](#where-to-find-duke3dgrp)).
4. Run `eduke32-split-screen.exe`.

Do not copy old `eduke32.cfg` files into the release folder unless you want to keep existing settings. For the intended default controls, start with a fresh config.

### Where to find DUKE3D.GRP

| Your copy of Duke Nukem 3D | Where the file is |
| --- | --- |
| Steam, Megaton Edition | `steamapps\common\Duke Nukem 3D\gameroot\DUKE3D.GRP` |
| Steam, 20th Anniversary World Tour | `steamapps\common\Duke Nukem 3D Twentieth Anniversary World Tour\DUKE3D.GRP` |
| GOG, Atomic Edition | the game's folder, for example `C:\GOG Games\Duke Nukem 3D Atomic Edition` |
| Original CD or DOS install | the game's folder |

## Installing on Xbox Series X|S (Developer Mode)

You need an Xbox in Developer Mode and a PC on the same network. The same steps are in
`INSTALL-XBOX.txt` inside the Xbox ZIP.

1. Download `eduke32-split-screen-v0.8-xbox.zip` from the GitHub release and extract it on the PC.
   It has the game (`eduke32-split-screen-v0.8.msix`), a runtime the game needs
   (`Microsoft.VCLibs.x64.14.00.appx`) and these steps (`INSTALL-XBOX.txt`).
2. On the Xbox, open **Dev Home** → **Remote Access Settings** and tick **Enable Xbox Device
   Portal**. Dev Home shows its address, for example `https://192.168.1.20:11443`.
3. On the PC, open that address in a browser. At the certificate warning choose **Advanced** →
   **Continue** (the console uses its own certificate).
4. In **My games & apps** choose **Add**. Pick the `.msix` and choose **Next**. Pick
   `Microsoft.VCLibs.x64.14.00.appx` and choose **Start**. Wait until it finishes.
5. On the Xbox, in Dev Home, highlight **Duke Nukem 3D Split-Screen**, press the **View** button
   (the two squares), choose **View details** and set **App type** to **Game**. Without this the
   game gets only part of the console's power.
6. Start the game once from Dev Home. It says the game data is missing and closes: that creates
   the folder where `DUKE3D.GRP` goes.
7. On the PC, in the Device Portal, open **File explorer** → **LocalAppData** → **Duke Nukem 3D
   Split-Screen** → **LocalState**. Under **Upload a file to this directory** pick `DUKE3D.GRP`
   and choose **Upload**.
8. Start the game.

**With a USB drive instead of steps 6 and 7:** copy `DUKE3D.GRP` into a folder named
`DukeSplitScreen` at the top of the drive (`E:\DukeSplitScreen\`), plug the drive into the Xbox
and start the game. It copies the file the first time; after that the drive is not needed. The
same folder also gives music to [Rednukem Split-Screen](https://github.com/ranitado/rednukem-split-screen)
(Duke Nukem 64) on Xbox.

**Updating:** do steps 3 and 4 with the new `.msix`. Your game files, settings and saves are kept.
Don't uninstall first: uninstalling deletes them.

How the Xbox version is built is described in [platform/UWP/README.md](platform/UWP/README.md).

## Extra Content (Duke It Out in D.C., Duke Caribbean, Nuclear Winter)

The three official add-ons can be played, alone or in split-screen, on Windows and on Xbox. You
need their files from your own copy. Megaton Edition has them in
`steamapps\common\Duke Nukem 3D\gameroot\addons`:

| Add-on | File |
| --- | --- |
| Duke It Out in D.C. | `addons\dc\DUKEDC.GRP` |
| Duke Caribbean: Life's a Beach | `addons\vacation\VACATION.GRP` (older copies may also have `VACATION.CON` or `VACATION.PRG`: add it too) |
| Duke: Nuclear Winter | `addons\nw\NWINTER.GRP` |

1. Copy the files themselves, not their folders:
   - **Windows:** into the game folder, next to `DUKE3D.GRP`.
   - **Xbox:** upload them to the same **LocalState** folder as `DUKE3D.GRP` (step 7 above), or
     put them in `DukeSplitScreen` on the USB drive and start the game. Subfolders are ignored.
2. In the game choose **New Game**, then **Single Player** or **Cooperative** (and the number of
   players), then **Extra Content**, the add-on and the skill. The game restarts with the add-on
   loaded and starts it. From then on **New Game** > **Duke Match** offers the add-on's maps.

An add-on whose files are missing is greyed out, and selecting it says which file to add.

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

- The controller that starts the game is player 1. Other players join with `Start` on a free controller.
- If a controller goes off, the game pauses. Its player can go on with the same controller or any free one.
- `Player Input` chooses which player gets the keyboard/mouse or each gamepad. Player 1 can optionally use keyboard/mouse plus a gamepad.
- With two players, `Display Setup` > `2P Split` puts the views one above the other or side by side.
- Savegames show the player count and support split-screen cooperative sessions.

## Legal

EDuke32 and this fork are distributed under the GNU General Public License version 2. See `LICENSE`.

Duke Nukem 3D is a commercial game. This project does not grant rights to the original game data, artwork, sounds, maps, or trademarks. You need your own legal copy of Duke Nukem 3D to play.

## Building

The Windows x64 project is located under `platform/Windows`. The release builds are produced with Visual Studio 2022 using the `Release|x64` configuration.

## Upstream

This is a source fork of EDuke32, but the GitHub repository is not a GitHub visual fork because the official upstream is hosted on Voidpoint:

https://voidpoint.io/terminx/eduke32
