# Xbox Series X|S (UWP, Dev Mode) build

This folder builds EDuke32 Split-Screen as a UWP app that runs on Xbox Series X|S
(and Windows 10/11) in **Developer Mode**. It is a homebrew build: it is not, and cannot
be, published on the Microsoft Store.

The desktop projects in `platform/Windows` are untouched. Every UWP-specific code path
is behind `EDUKE32_UWP`, which only this project defines. The same UWP layer is used by
the Duke Nukem 64 (Rednukem) split-screen port.

## How it works

- `uwp_main.cpp` is the only C++/CX file. It starts SDL's WinRT app, which then calls
  the engine's normal entry point (`SDL_main` in `source/build/src/sdlayer.cpp`).
- Rendering is OpenGL (Polymost/Polymer, and the classic renderer is presented through
  GL too). On UWP, OpenGL is provided by **Mesa-UWP** (OpenGL on top of Direct3D 12)
  through **SDL-uwp-gl**, an SDL 2.28.5 fork whose WinRT backend creates WGL contexts on
  the CoreWindow. Mesa's D3D12 driver signs the shaders it compiles with `dxil.dll`
  (Windows SDK redistributable), which is shipped next to it.
  Our SDL build carries one fix (`patches/SDL-uwp-gl-pointerposition.patch`):
  `CoreWindow::PointerPosition` throws `E_ACCESSDENIED` while the app is not in the
  foreground, and that exception used to end the app inside `SDL_CreateWindow`.
- The game always renders at the size of the surface it draws to: the console's video
  output on Xbox (the same size SDL gives the window and Mesa gives the GL framebuffer),
  whatever resolution the config asks for. The GL context is a plain legacy context.
- `source/build/src/uwpbits.cpp` replaces `winbits.cpp` (multimedia timers, DWM, keyboard
  layouts, process priority: none of it exists in a UWP app). It also copies files from a
  USB drive into `LocalState` (see below).
- Audio uses SDL (WASAPI). The WinMM MIDI and DirectSound drivers are left out, as are
  mimalloc and the libvpx video decoder.
- The in-game online updater is desktop-only and is hidden on UWP.
- The log (`eduke32.log`) is written to `LocalState` from the very start. There is no
  start-up window, so `initprintf()` output and message-box texts (including fatal
  errors) also go to the log, and so does the call stack (`module+offset` per frame) of
  any exit or unhandled exception.
- The frame-rate cap (`r_maxfps -1`) follows the HDMI output's refresh rate on Xbox, and
  60 Hz elsewhere: SDL's WinRT display modes don't report a usable rate.
- Split-screen input defaults to controllers: the pad that starts the game is player 1, and
  the others join in order. A keyboard is offered only after a key is pressed on it. Players
  can still be reassigned in the menu.

### Where files live on the console

| What | Where |
| --- | --- |
| Program + bundled mod files (`duke3d.def`, `splitscreen_*.def`, `assets`, level thumbnails) | package install folder (read-only) |
| Config, saves, logs | the app's `LocalState` folder |
| `DUKE3D.GRP` (and any add-on GRPs) | a `DukeSplitScreen` folder on a USB drive, **or** `LocalState` |

A UWP app's ordinary file calls can't reach USB drives (`broadFileSystemAccess` only
covers the WinRT storage APIs and the `*FromApp` Win32 calls). So at startup the game data
directly inside `DukeSplitScreen` on drives `D:` to `H:` (`E:\DukeSplitScreen\` for the
first USB drive) is copied into `LocalState` with `CopyFileFromAppW`, unless a copy of the
same size is already there. The log lists what was copied. Settings (`.cfg`) and saves are
copied only when the console has none, and files that come with the app are never copied, so
the folder can be a copy of a whole PC game folder.

## Building

Requirements: Visual Studio 2022 with the **Universal Windows Platform development**
workload and **C++ (v143) Universal Windows Platform tools**.

```
python platform/UWP/make_assets.py                                      # only after changing the art (needs Pillow)
python platform/UWP/gen_uwp_project.py                                  # only after adding/removing source or asset files
powershell -ExecutionPolicy Bypass -File platform/UWP/make_test_cert.ps1  # once, creates the signing .pfx
msbuild platform/UWP/eduke32-uwp.vcxproj -p:Configuration=Release -p:Platform=x64 -p:GenerateAppxPackageOnBuild=true
```

Or open `eduke32-uwp.vcxproj` in Visual Studio (Release | x64). The package ends up in
`platform/UWP/AppPackages/eduke32-uwp_<version>_x64_Test/`:

- `eduke32-uwp_<version>_x64.msix`: the app
- `Dependencies/x64/Microsoft.VCLibs.x64.14.00.appx`: C++ runtime it depends on

`eduke32-uwp.vcxproj` is generated from the desktop `.vcxproj` files by
`gen_uwp_project.py`. Edit the script (file exclusions, defines), not the project.

The tile, icon and splash images in `Assets/` are made by `make_assets.py` from
the split-screen title screen in `docs/images/main-screen-cover.png`.

## Installing on Xbox (Dev Mode)

See [Installing on Xbox Series X|S](../../README.md#installing-on-xbox-series-xs-developer-mode)
in the main README. In short: install the `.msix` with the Device Portal (**Add**, with
`Microsoft.VCLibs.x64.14.00.appx` as a dependency), set **App type** to **Game** in Dev
Home, and give it `DUKE3D.GRP` in a `DukeSplitScreen` folder on a USB drive or through the
Device Portal file explorer.

## Testing on a Windows PC

The same package runs on Windows 10/11 with **Developer Mode** on (Settings → System →
For developers). Without signing anything, unzip the `.msix` into a folder, delete
`AppxSignature.p7x`, `AppxBlockMap.xml` and `[Content_Types].xml`, and register it:

```
Add-AppxPackage -Register <folder>\AppxManifest.xml -ForceApplicationShutdown
```

It then shows up in the Start menu. Copy `DUKE3D.GRP` into
`%LOCALAPPDATA%\Packages\Ranitado.EDuke32SplitScreen_*\LocalState`. Windows suspends
UWP apps while they are minimized, so keep the window visible while testing.

## Third-party binaries in this folder

| Files | Source | License |
| --- | --- | --- |
| `include/SDL2/*`, `lib/x64/SDL2.lib`, `bin/x64/SDL2.dll` | [aerisarn/SDL-uwp-gl](https://github.com/aerisarn/SDL-uwp-gl), branch `release-2.28.5-uwp-gl` (commit `b845464`) plus `patches/SDL-uwp-gl-pointerposition.patch`, built here with VS 2022 (`VisualC-WinRT/SDL-UWP.vcxproj`, Release x64) | zlib |
| `bin/x64/opengl32.dll`, `libgallium_wgl.dll`, `libglapi.dll`, `z-1.dll` | [aerisarn/mesa-uwp](https://github.com/aerisarn/mesa-uwp) release `alpha-2-resfix` | MIT |
| `bin/x64/dxil.dll` | Windows SDK, `Redist\D3D\x64\dxil.dll` (version 101.6.2112.13) | Microsoft redistributable (Windows SDK license) |
