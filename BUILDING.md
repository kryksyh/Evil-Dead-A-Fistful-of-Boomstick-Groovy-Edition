# Evil Dead: A Fistful of Boomstick – Groovy Edition

Groovy Edition is an unofficial, AI-assisted Windows x64 recompilation of the original 2003 Xbox game. Play the campaign and Arcade challenges with widescreen support, higher frame rates and remappable controls, or take on Deadite Survival and Boss Rush. You’ll need your own copy of the Xbox game.

## Native macOS build

The Apple Silicon build uses Metal for NV2A rendering and SDL2 for the window, input, audio and presentation. FFmpeg decodes the installed disc movies in place. The app loads game files and locally generated artwork from the checkout. Keep the app in its build directory.

**Build status.** The Russian localization reaches playable Story Mode on Apple Silicon. The German revision builds but exits during the DVD check. Both translations report two fallback call stubs and 12 unimplemented instruction sites. The U.S. translation and Linux build remain unverified on this branch.

### Prepare a Mac

Install the Xcode Command Line Tools. From the checkout root, install the build dependencies and prepare a local Python environment. Keep `media/costumes`, `media/crystal-lake` and `tools/wardrobe_art` in any sparse checkout. They supply the wardrobe, voice and texture inputs.

```sh
brew install cmake python@3.13 sdl2 openssl pkgconf ffmpeg
python3.13 -m venv .venv
.venv/bin/python -m pip install capstone==5.0.7 numpy pillow
```

### Import and build

Use your own Xbox game files with title ID `5451000B`. Native setup recognizes these exact SHA-256 digests of `Default.xbe`.

| Xbox release | Required files | Executable SHA-256 |
| --- | ---: | --- |
| [U.S.](recomp/disc.json) | 891 | `b55bfe4b13db7d90264b92761248e461e2496ea0cf5c2b7f7bc717295365f889` |
| [Germany](recomp/germany.json) | 889 | `f3aad3506b2a7ed0866aab62b8ffa1bafb353cd8354e5d6c40441923663110da` |
| [USA/Europe, Russian localization](recomp/russian.json) | 891 | `e4ee3af7522728f1cdcce95a25d8fadf8b9c294c3d2363144705142689105e7d` |

The first command reads only the executable from an ISO, XISO, extracted directory or `Default.xbe`. The build needs the complete disc. Other PAL releases and localized copies may have different executables. Use a separate checkout for each revision.

```sh
.venv/bin/python tools/release/setup_game.py --identify-xbe "/path/to/Boomstick.iso"
.venv/bin/python tools/release/setup_game.py "/path/to/Boomstick.iso"
open build-native/Boomstick.app
```

Setup verifies every required file while staging a private copy under `game/`. The German disc shares 888 files with the U.S. disc and omits the two making-of videos. Setup generates the translated sources in `src/recomp/gen/` and builds the app. Both directories are ignored by Git. Rerun setup without a disc argument to reuse the installed files. After source-only changes, rebuild with `cmake --build build-native --parallel 4`. For console logs, launch `build-native/Boomstick.app/Contents/MacOS/Boomstick` from Terminal. The executable accepts an optional path to a prepared checkout of the same Xbox revision.

**Known German startup failure.** The Xbox executable requests a physical disc descriptor via `READ DVD STRUCTURE`. The extracted game directory contains only files. The runtime reports `STATUS_NOT_SUPPORTED` for this request and records it in `xbox_kernel.log` in the checkout root. The German ISO used for this build passed file verification but did not supply the requested descriptor. Reimporting those same files will not resolve the startup failure.

The Russian localization uses the U.S. function addresses and patch locations. Its [manifest](recomp/russian.json) supplies separate hashes for `Default.xbe`, `gfx/FONTS.xmf`, `Text/EngText.cze` and five translated source files. All other inputs and generated sources must match the U.S. manifest. This applies only to the listed revision.

After translation, CMake runs [level_hooks.py](tools/release/level_hooks.py) on five source files and compiles the copies under `<build>/level/`. This keeps `src/recomp/gen/` available for verification against the original release manifests. Run `cmake --build build-native --parallel 4` to pick up timing and camera changes on an existing installation.

The [level clock](src/recomp_manual.c) accumulates active game time for the Talk, Read and Use animations. Selected particle emitters, quake effects and FriendlyDog health use the disc's field duration (NTSC 60 Hz or PAL 50 Hz). When a slow update crosses several emission intervals, the effect runs once for that update. The guest frame counter still handles work scheduling and menu input.

For the German build, [the revision adapter](tools/release/germany.py) adjusts function metadata, patch locations and references in the handwritten edits. It leaves the disc executable unchanged. [The host bindings](src/title_revision.h) relocate static addresses in the C and C++ hooks. The build checks both original and patched translations against revision-specific hashes. Use `--record` only with the U.S. sources.

To compile the host and runtime before importing a disc, use the following commands. This mode produces object files and runtime libraries only.

```sh
cmake -S . -B build-host -DCMAKE_BUILD_TYPE=Release -DBOOMSTICK_HOST_ONLY=ON
cmake --build build-host --parallel 4
```

### Controls and current limits

- Use an SDL game controller or the keyboard. Arrows control the D-pad. WASD and IJKL move the two sticks. Z, X, C and V correspond to A, B, X and Y. Enter is Start, Backspace is Back, and 1 and 3 are the triggers.
- By default the camera looks in the direction you push the right stick. Press **I** to look up, **K** to look down, **J** to look left and **L** to look right. Looking straight up or down suspends automatic horizontal steering during free-look.
- Under **Controller → Remap**, use left and right to change **Camera X speed** and **Camera Y speed** from 0.50x to 2.00x in 0.05x steps. The defaults are 1.00x horizontal and 1.25x vertical with both inversion switches off. **Restore original controls** restores inverted movement and 1.00x speed on both camera axes.
- Press **F1** or click both sticks to open **Groovy Menu**. **Appearance** includes upscaled art, costume visibility, enhanced lighting, scaling, gamma and contrast. **Teleport** can store a bookmark and return to it during a level.
- **Options → Display** defaults to **Balanced** (1080p), **VSync On** and **Match display**. The presenter reads the current monitor's refresh interval and follows the window when it moves. The title bar reports frames actually presented. Set `RECOMP_DISPLAY_TIMING=1` for per-second counts. Use **Low** (720p) or **Original** (640×480) for lighter GPU workloads. **Ultra** selects 2160p. Manual changes to resolution, lighting, art, FXAA, filtering or reflections select **Custom**.
- Display also controls window mode, frame limits, field of view, subtitle size, background gameplay and movie framing. **Fit** preserves the whole movie and **Fill** crops it to the window. Press **X** or **Enter** to skip a movie. Set `RECOMP_MOVIES=0` to skip all disc movies on launch.
- **Audio** includes output device, focus behavior and Ashley voice selection. The voice setting applies to the Ashley outfit. **Controller** includes remapping and automatic, Xbox or PlayStation prompts. **Extras → Costumes** previews the wardrobe and shows each unlock condition. **Pause → Options** toggles the mini-map. **Pause → Map** opens the full map.
- Saves, `Boomstick-SDL.ini` and emulated disk images use the SDL preference directory for `xboxrecomp/Boomstick` under `~/Library/Application Support`. Set `RECOMP_SAVE_DIR` to choose a different writable directory.
- For troubleshooting, `RECOMP_SOFTWARE_RENDERER=1` selects the original 640×480 CPU renderer. Metal graphics enhancements require the default renderer. The Mac app uses native panels for costumes, the map, achievements, codes and Survival rewards. The Windows launcher, museum, Crystal Lake expansion, wardrobe portal animation and frame interpolation are separate features outside the current Mac port.
- Platform entry points and storage backends live in `src/host/windows` and `src/host/sdl`. Apple-specific Metal and AppKit code lives in `src/host/macos`. Shared Xbox startup stays in `src/main.c`.

### Linux build path

The same Python setup command selects the SDL backend on Linux with a C11/C++17 compiler, SDL2, OpenSSL, pkg-config and FFmpeg development libraries (libavformat, libavcodec and libavutil). The expected output is `build-native/evil_dead_recomp`. Linux verification is pending.

## Windows player download

1. Extract the complete **EvilDead-Boomstick-Windows-x64.zip** into a new writable folder such as `C:\Games\Evil Dead`. Allow at least 6 GB free for the installation.
2. Open **Evil Dead Launcher.exe**. Use **Select ISO** for an Xbox ISO or XISO, or **Select Folder** for an extraction with `Default.xbe`. You can also drop the ISO, XISO, executable or folder on the Boomstick tab.
3. Choose **Play Game**. The launcher returns after the game closes. **Verify Files** checks the local install without a disc. **? → Import again** rebuilds the game and keeps a backup beside it.

Player setup runs offline using bundled tools. Keep the `Data` folder beside the launcher. The game installs into `Boomstick`. Look in `Data\Setup.log` for diagnostics. Regeneration is a preview tab only. See the [quick start](launcher/PLAY.txt) for controls.

Use Windows 10 or 11 x64 with .NET Framework 4.7.2 or later, Direct3D 11, Media Foundation and standard Windows fonts. Windows N editions need media playback components. See [performance settings](PERFORMANCE.md) for lower-end systems.

## RecompLauncher

The Windows ZIP includes [recomplauncher.json](recomplauncher.json) beside the launcher. If you're downloading the ZIP from GitHub, extract the whole folder and open **Evil Dead Launcher.exe**. You don't need a RecompLauncher account to play.

For a catalog install, choose your U.S. Xbox ISO, XISO or extracted disc folder in Easy Setup. It checks the files and prepares the game offline. **Play** starts Boomstick directly. Use **Skip Easy Setup** to open the usual launcher instead.

To test a local build in RecompLauncher, open **Settings → Developers**, turn on **Developer tools** and use **Add a build** on the folder containing **Evil Dead Launcher.exe**. [RecompLauncher 0.95 Beta 2](https://github.com/elripalda/RecompLauncher/blob/v0.95.0-beta.2/ui/app.js#L1035-L1037) only shows these tools to verified developers and users with an existing local developer build.

You can also test the same two commands from PowerShell in the extracted folder. Replace the example path with your own Xbox copy. Wait for setup to finish before starting the game.

```powershell
& '.\Evil Dead Launcher.exe' --prepare '--game=D:\Games\Boomstick.iso' | Out-Host
if ($LASTEXITCODE -eq 0) { & '.\Evil Dead Launcher.exe' --play | Out-Host }
```

RecompLauncher keeps its own saves and settings under `recompdata\profile`. Your standalone saves stay in `%LOCALAPPDATA%\xboxrecomp`. To bring over progress, close both programs, back up both profiles and copy the `UDATA`, `TDATA` and `Story` folders and the game's INI files into the new profile. Leave the partition images and caches behind.

The game files live in `recompdata\Boomstick`. Updates can reuse the verified disc files there. Setup writes `recompdata\Setup.log`. The runtime writes `recompdata\Boomstick\xbox_kernel.log`. Only the profile is listed for save backups.

## Launcher options

Open **Options** with the gear, **O**, **Menu** on Xbox or **Options** on PlayStation. Display, graphics, game audio, controller bindings and interface settings share the game’s profile. **Save changes** applies edits to the next play session. **Cancel** discards changes. The launcher refreshes its settings when you return from the game.

Under **Audio → Ashley voice**, choose **Ashley** (default) or **Ash** for the Ashley K. Williams outfit. This changes her voice only. When you reload a save, wardrobe portals stay at their usual level entrances.

Widescreen displays use the original 16:9 story movies. In **Display → Movie framing**, **Fit** keeps the entire picture and **Fill** crops the edges to cover your screen. Fit also preserves the full 4:3 making-of video.

The speaker icon, **M** or **X** toggles the launcher music. Its volume is independent of the game. The original launcher theme, *After Midnight*, plays from local data even before setup. Importing Boomstick adds the Dearborn and Museum ambient tracks. Music pauses while the game runs and when the launcher is minimized.

The launcher and game automatically switch prompts between Xbox and PlayStation. DualShock 4, DualSense and DualSense Edge work over USB or Bluetooth. If a controller mapper hides your pad's identity, choose **Options → Controls → Button prompts** and select **PlayStation** or **Xbox**. This leaves your bindings alone.

Set **Vibration** under **Options → Controls** in the launcher or **Options → Vibration** in the game. Both menus share one setting. New profiles start with vibration on. Rumble follows the active controller even if you change the button icons.

Use the D-pad or left stick to navigate, **A / Cross** to select, **B / Circle** to return and **LB/RB** or **L1/R1** to switch games or settings sections. The controller file browser lets you select an ISO or an extracted folder without switching to a mouse. During story cutscenes, hold **A** or **Start** on Xbox, **Cross** or **Options** on PlayStation, or **Z** or **Enter** on the keyboard until the ring fills. Release early to cancel. See [PLAY.txt](launcher/PLAY.txt) for shortcuts and controller prompts.

## Developer installation

These instructions work with a Git checkout or the source ZIP.

1. Clone the repository or extract the source ZIP to a new folder separate from your disc files. Allow 7 GB of free space.
2. Install x64 Python 3.13 with pip, the Python launcher and Tk. Install Visual Studio 2022 or newer with the Desktop development with C++ workload, Windows SDK, CMake and Ninja.
3. Run **Setup.cmd** and select an extracted Xbox folder containing `Default.xbe`. Developer setup uses pip to install the [pinned dependencies](tools/release/requirements.txt) in a private environment and can require internet access.
4. Launch `build\evil_dead_recomp.exe` when setup finishes.

### Supported disc

The Windows release supports the U.S. disc with Xbox title ID `5451000B`. The SHA-256 of `Default.xbe` is `b55bfe4b13db7d90264b92761248e461e2496ea0cf5c2b7f7bc717295365f889`. Setup checks all 891 original files against [the input manifest](recomp/disc.json). Use the complete, unmodified disc revision. Offline setup prepares all 26 Xbox movie variants locally, including the scene after Payne and the ending. Start or B skips the current movie. A also skips the logos and attract video. The Windows launcher accepts XDVDFS images with or without a video partition. Developer Setup.cmd expects an extracted folder. No original disc image or extracted game directory comes with the kit.

### Progress and updates

The default profile lives in `%LOCALAPPDATA%\xboxrecomp`. Back it up before testing or upgrading. Extract updates to a new folder and import the game there. Existing earned achievements and costumes carry over. A new profile starts with Original Ash. Wardrobe portals let you change outfits during the campaign. Finish Story Mode to unlock New Game+ and Boss Rush. Completing New Game+ unlocks Hail to the King Ash and his museum exhibit.

### Troubleshooting

- If import fails, check the selected game and file named by the launcher. Use a folder path shorter than 135 characters and close the game before importing.
- For a source build, run `Setup.cmd "D:\Xbox\Boomstick"` for a noninteractive build. To check an extracted disc only, run `py -3.13 tools\release\setup_game.py --verify-disc "D:\Xbox\Boomstick"`.
- When reporting a bug include Windows version, GPU, display settings, chapter and reproduction steps. Avoid attaching personal saves, local paths or game data.

## Building and testing

Setup generates 22 translation files from your local executable and the function metadata under `recomp`. It checks pristine hashes, applies the title edits, then verifies the results before writing to `src/recomp/gen`. Maintainers can use `.venv\Scripts\python tools\release\guest.py --record` after reviewing intentional edits to that generated tree. Keep `recomp/*.edits` and `recomp/translated.json` together. Generation stops on unrecognized local edits.

Run the regression tests from an x64 Native Tools prompt.

```bat
cmake -S tests -B build-tests -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-tests --parallel 4
ctest --test-dir build-tests --output-on-failure
```

## Packaging

Use 64-bit CPython 3.13 on a Windows build machine and a new destination folder for each export.

```bat
py -3.13 tools\release\package.py out\candidate --exe build\evil_dead_recomp.exe
```

Omit `--exe` for source only. Windows packaging compiles the launcher using the Windows .NET Framework C# compiler. It builds a private runtime from the build interpreter and the pinned [wheels](launcher/wheels.sha256). Supply `--wheels D:\wheelhouse` for offline packaging. Without that argument the packager fetches its build dependencies with pip. Windows packaging runs [launcher tests](tests/launcher_options.cs) in a temporary profile and renders the [original launcher theme](launcher/score.py) locally. The exporter validates both ZIPs and writes SHA-256 checksums locally. Use a tested Release executable.

Run the disc tests with `py -3.13 tests\launcher_disc.py`. Test the extracted Windows ZIP with a clean profile, an ISO import and file verification. Repeat with a second extraction and the original game folder.

Run `py -3.13 tests\launcher_recomp.py` for RecompLauncher checks. Set `BOOMSTICK_TEST_KIT` to the extracted folder containing the Windows launcher to include the startup and wrong-disc tests. Run those tests with the game closed.

Run `py -3.13 tests\launcher_updates.py` for the offline updater tests. The launcher build also checks log redaction and the issue template. Set AssemblyVersion in launcher/Launcher.cs to match the GitHub tag. Revision 5 means `v1.0.0-rc5` for version 1.0.0.5. Use revision 0 for a stable release. Keep the Windows ZIP name unchanged. The standalone updater verifies the size and SHA-256 digest from the GitHub release before it opens the ZIP.
