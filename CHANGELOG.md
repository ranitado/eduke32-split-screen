# Changelog

## v0.8

- New Duke Match (experimental): 1-4 players against each other and against up to 10 Duke Bots with four skill levels. Normal, time limit, kill count and survivor matches, a scoreboard (hold BACK, or Tab) and automatic change of map.
- New Survival mode (experimental): 1-4 players against ten waves of enemies on five maps, with shared lives, extra lives to find, kill streaks and the Cycloid Emperor in the last wave.
- Vertical split for two players: Display Setup, "2P Split".
- Controllers and players rebuilt, on PC and Xbox. The controller that starts the game is player 1, and everybody keeps their own controller when others disconnect or come back. When a controller goes off the game pauses, and that player can go on with the same one or any free one.
- Xbox: players are no longer set to the keyboard by default. A keyboard is only used after a key is pressed on it, and old settings are corrected.
- Players can join with START and leave in every mode, and saved games keep the right players.
- Settings are saved as soon as they are changed. Finishing a level no longer resets them or the level progress.
- Co-op: each player keeps their own health, weapons and items on the next level, every player has a start on maps with few start points, and small marks show where team mates are.
- Each player opens the map only in their own view, and level titles, earthquakes, lightning and security cameras work for all the players.
- The weapon can be changed while fire is held, and picking up a weapon while firing no longer takes away the one in use.
- Sounds near any player are heard, not only those near player 1.
- Fixed a freeze when pausing, a crash with rockets, sounds that went missing for the rest of a level, add-on levels where player 2 had no body and fell forever, lifts that ran away from their riders and many other bugs. Saved games and settings from v0.7 still work.

## v0.7

- Adds an Xbox Series X|S version, a homebrew app for consoles in Developer Mode: 1080p, up to 4 controllers with rumble, and controller 1 is player 1. `DUKE3D.GRP` can be on a USB drive, in a `DukeSplitScreen` folder, or uploaded with the Xbox Device Portal. Extra Content (Duke It Out in D.C., Duke Caribbean, Nuclear Winter) works on Xbox too: put the add-on files in the same `DukeSplitScreen` folder.
- The Friendly fire setting is now saved in the config and no longer reset when starting a game.
- Simplifies the loading screen, without the texture counter.
- In split-screen, player 1's START now opens the same simplified menu as the other players, so player 1 can change their own settings without pausing the game. Its Pause Menu entry opens the full menu; the keyboard's Escape still opens it directly.
- Windows: "Check updates" in Game Setup now also finds a newer build of the same version. Game Setup shows the build number, for example "Version 0.7 build 5".

## v0.6

- Fixed several bugs and improved general stability.

## v0.5

- Adds a replayable Levels menu with per-level thumbnails and progress details.
- Adds configurable input assignment, including optional Player 1 keyboard/mouse plus gamepad.
- Improves in-game menu input, updater flow, HUD polish, and split-screen controls.
- Other bug fixes and improvements.

## v0.4

- Adds Extra Content support for Duke Caribbean, Duke It Out in D.C., and Nuclear Winter, with automatic relaunch into the selected content.
- Adds drop-in/drop-out local split-screen players during gameplay.
- Improves split-screen HUD handling, with Basic and Advanced HUD settings.
- Other bug fixes and improvements.

Note: Extra Content support requires the user to provide their own legal addon files. No commercial Duke Nukem 3D or addon data is included.

## v0.3

- Fixed auto aim not working and configuration save issues.
- Improved split-screen results screen with per-player kills/secrets.
- Fixed weapon pickup notifications and pickup sounds.
- Improved controller compatibility and first-run display handling.

## v0.2

- Improved gamepad controls, added LT precision aiming, auto-run disable option, default stick feel, and disabled view centering by default.
- Improved split-screen visual effects and fixed jetpack sound, input, and menu issues.

## v0.1

Initial public release.

- Added native 2-4 player local split-screen support.
- Added gamepad-focused split-screen input handling.
- Added per-player player setup and controller setup.
- Added cooperative split-screen save/load support.
- Added split-screen HUD, notification, audio, rumble, FOV, and end-of-level summary adjustments.
- Added custom split-screen menu branding and RPG HUD artwork support.
- Added safer default keyboard/mouse and gamepad controls.
