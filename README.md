<div align="center">

<img src="docs/images/icon.png" width="160" alt="Project Gauntlet icon">

# Project Gauntlet

**Gauntlet: Dark Legacy (Xbox) rebuilt as a native game for Windows, Linux and Android.**

[![Download the latest release](https://img.shields.io/badge/Download-latest%20release-2ea44f?style=for-the-badge&logo=data:image/svg%2bxml;base64,PHN2ZyB4bWxucz0iaHR0cDovL3d3dy53My5vcmcvMjAwMC9zdmciIHZpZXdCb3g9IjAgMCAyNCAyNCI%2BPGRlZnM%2BPGNsaXBQYXRoIGlkPSJsIj48cmVjdCB3aWR0aD0iMTIiIGhlaWdodD0iMjQiLz48L2NsaXBQYXRoPjxjbGlwUGF0aCBpZD0iciI%2BPHJlY3QgeD0iMTIiIHdpZHRoPSIxMiIgaGVpZ2h0PSIyNCIvPjwvY2xpcFBhdGg%2BPC9kZWZzPjxwYXRoIGQ9Ik03IDUgMi41IDEyIDcgMTkiIGZpbGw9Im5vbmUiIHN0cm9rZT0iI2Y1ZjdmYSIgc3Ryb2tlLXdpZHRoPSIyLjYiIHN0cm9rZS1saW5lam9pbj0ibWl0ZXIiLz48cGF0aCBkPSJNMTcgNSAyMS41IDEyIDE3IDE5IiBmaWxsPSJub25lIiBzdHJva2U9IiNmYjYxMTYiIHN0cm9rZS13aWR0aD0iMi42IiBzdHJva2UtbGluZWpvaW49Im1pdGVyIi8%2BPGcgZmlsbD0ibm9uZSIgc3Ryb2tlLXdpZHRoPSIyLjMiPjxnIGNsaXAtcGF0aD0idXJsKCNsKSIgc3Ryb2tlPSIjZjVmN2ZhIj48Y2lyY2xlIGN4PSIxMiIgY3k9IjgiIHI9IjMuMyIvPjxjaXJjbGUgY3g9IjEyIiBjeT0iMTYiIHI9IjMuNiIvPjwvZz48ZyBjbGlwLXBhdGg9InVybCgjcikiIHN0cm9rZT0iI2ZiNjExNiI%2BPGNpcmNsZSBjeD0iMTIiIGN5PSI4IiByPSIzLjMiLz48Y2lyY2xlIGN4PSIxMiIgY3k9IjE2IiByPSIzLjYiLz48L2c%2BPC9nPjwvc3ZnPgo=)](https://git.8gramlabs.com/8gramlabs/Project-Gauntlet/releases/latest)
<a href="https://git.8gramlabs.com/8gramlabs/Project-Gauntlet/releases/latest"><img src="https://git.8gramlabs.com/badge/8gramlabs/Project-Gauntlet/downloads.svg" alt="Downloads"></a>

[![HD textures (optional)](https://img.shields.io/badge/HD%20textures-optional%20pack-1e88e5?style=for-the-badge&logo=googledrive&logoColor=white)](https://drive.google.com/file/d/1QN0gNCpc3p0pgFx2zmSlYOAePSD4DEMY/view?usp=drive_link)

[![Windows](https://img.shields.io/badge/Windows-supported-0078D6?logo=windows&logoColor=white)](#install)
[![Linux](https://img.shields.io/badge/Linux-supported-FCC624?logo=linux&logoColor=black)](#linux)
[![Android](https://img.shields.io/badge/Android-supported-3DDC84?logo=android&logoColor=white)](#android)
[![Latest release](https://img.shields.io/gitea/v/release/8gramlabs/Project-Gauntlet?gitea_url=https%3A%2F%2Fgit.8gramlabs.com&color=8A2BE2&label=latest)](https://git.8gramlabs.com/8gramlabs/Project-Gauntlet/releases/latest)
[![60 fps](https://img.shields.io/badge/60_fps-default-success)](#whats-new)
[![Multiplayer](https://img.shields.io/badge/multiplayer-local_4_players-blue)](#whats-new)
[![Netplay](https://img.shields.io/badge/online_netplay-coming_soon-lightgrey)](#whats-new)

This project is free, and it stays free. I work on it in my free time. If you'd like to support that, you can leave a tip on Ko-fi. Donations are completely optional and don't unlock anything.

[![Support me on Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/8gram_labs)

**Play Gauntlet: Dark Legacy on your PC or phone, in HD, at 60 fps, with up to 4 players.**

You need your own Xbox copy of the game (a disc image). The installer turns it into a normal PC game. No emulator.

![Original textures vs our HD pack: the Desert world](docs/images/game_desert.jpg)

</div>

> No game code or data ships with this project. The installer builds the game **on your PC from your own
> Gauntlet: Dark Legacy (Xbox, USA) disc image**.

> [!NOTE]
> **Antivirus and "Windows protected your PC" warnings.** `ProjectGauntlet-Setup.exe` is not code-signed (signing
> certificates cost money), so Windows SmartScreen and some antivirus programs may warn about it or flag it on
> heuristics. The setup also compiles a brand-new `gauntlet.exe` on your PC (and, if you use it, a brand-new Android
> APK) that no antivirus has seen before, which some engines dislike. These are false positives: nothing in it is
> malicious.
>
> - **SmartScreen ("Windows protected your PC"):** click **More info**, then **Run anyway**.
> - **Your antivirus quarantines `gauntlet.exe` after the build:** restore it and allow the install folder, then
>   run the setup again (it updates in about a minute). Don't turn your antivirus off completely.
> - Only download from the official [Forge](https://git.8gramlabs.com/8gramlabs/Project-Gauntlet/releases),
>   [GitLab](https://gitlab.com/octagram-labs-group/Project-Gauntlet/-/releases) or [GitHub](https://github.com/760hdz-creator/Project-Gauntlet/releases) release pages,
>   or from recomp launcher sites like [RecompLauncher](https://recomplauncher.com) or [Quiver](https://github.com/tgeorgiadis/quiver). All of the source
>   code is right here, so you're always welcome to check what it does or [build it yourself](#for-developers).

## Contents

- [What's new](#whats-new)
- [Before and after](#before-and-after)
- [Install](#install)
- [Controls](#controls)
- [Item wheel](#item-wheel)
- [Shop](#shop)
- [Settings](#settings)
- [Lighting](#lighting)
- [Fog, motion blur and colour](#fog-motion-blur-and-colour)
- [Frame generation](#frame-generation)
- [What works](#what-works)
- [For developers](#for-developers)
- [Credits](#credits)
- [Legal](#legal)

## What's new

Everything here is optional or can be switched off in the launcher.

- **Runs on Windows, Linux and Android.** A real PC game, not an emulator.
- **HD and widescreen.** Sharp picture at your monitor's resolution, and widescreen shows more of the level.
- **Smooth 60 fps.** The game speed stays the same.
- **Up to 4 players** on one screen, with almost any controller.
- **New lighting (optional).** Torches and spells light the rooms, with real ray-traced shadows on RTX-class cards. [More](#lighting)
- **Fog and light beams, motion blur, colour moods (optional).** Mist on the floor, glowing air around torches, and brightness, contrast and colour controls. [More](#fog-motion-blur-and-colour)
- **FSR upscaling and quality presets.** AMD FSR 1 for slower cards, FSR 3 for the smoothest edges on Windows; Low to Ultra presets, or let the launcher pick one for your card.
- **Frame generation (optional).** AMD FSR 3 makes 60 fps look like 120 on a fast monitor. [More](#frame-generation)
- **Item wheel.** Pick your items with the right stick. [More](#item-wheel)
- **Shop.** Clear icons and prices, a Stats tab, and sell anything you carry. [More](#shop)
- **Gore (optional).** More blood, and it stays on the floor.
- **No black bars.** The bars the game puts over some scenes are gone. Their captions now show above the HUD.
- **HD texture packs.** Optional; see [HD textures](#hd-textures-optional).
- **New HUD (coming).** A new bar in your character's colour. Not in a release yet. The middle box shows the level name and the runestones and shards your group has found, and a boss's health in boss fights.
- **HD movies (coming).** All 37 movies, 4 times sharper. Not in a release yet.
- **Updates itself.** The launcher downloads new versions for you.

## Before and after

Left: the original. Right: our HD pack. Yellow boxes show the spot that is zoomed in, and what changed. The HD textures and
HD movies in these pictures are our own and are not in a release yet.

**In the game**

![Mountain: original vs HD](docs/images/game_mountain.jpg)
![Forest: original vs HD](docs/images/game_forest.jpg)

<details>
<summary><b>More worlds</b> (castle, ice, temple, province, underworld, battlefield, carnival, sky)</summary>

![Castle: original vs HD](docs/images/game_castle.jpg)
![Ice: original vs HD](docs/images/game_ice.jpg)
![Temple: original vs HD](docs/images/game_temple.jpg)
![Province: original vs HD](docs/images/game_province.jpg)
![Underworld: original vs HD](docs/images/game_underworld.jpg)
![Battlefield: original vs HD](docs/images/game_battlefield.jpg)
![Carnival: original vs HD](docs/images/game_carnival.jpg)
![Sky: original vs HD](docs/images/game_sky.jpg)

</details>

**Textures up close**

![Walls and doors: original vs HD](docs/images/tex_walls.jpg)

<details>
<summary><b>More textures</b> (ground, wood, plants, metal)</summary>

![Ground, wood and plants: original vs HD](docs/images/tex_ground.jpg)
![Brick, leather, metal and fire: original vs HD](docs/images/tex_details.jpg)

</details>

**Portal intro movies**

![Graveyard intro: original vs HD](docs/images/movie_graveyard.jpg)

<details>
<summary><b>More movies</b> (mountain, desert, temple, forest, battlefield, ice, carnival, sky, castle, dwarf)</summary>

![Mountain intro: original vs HD](docs/images/movie_mountain.jpg)
![Desert intro: original vs HD](docs/images/movie_desert.jpg)
![Temple intro: original vs HD](docs/images/movie_temple.jpg)
![Forest intro: original vs HD](docs/images/movie_forest.jpg)
![Battlefield intro: original vs HD](docs/images/movie_battlefield.jpg)
![Ice intro: original vs HD](docs/images/movie_ice.jpg)
![Carnival intro: original vs HD](docs/images/movie_carnival.jpg)
![Sky intro: original vs HD](docs/images/movie_sky.jpg)
![Castle intro: original vs HD](docs/images/movie_castle.jpg)
![Dwarf intro: original vs HD](docs/images/movie_dwarf.jpg)

</details>

## Install

### Windows

1. Download `ProjectGauntlet-Setup-<version>.exe` from the
   [releases page](https://git.8gramlabs.com/8gramlabs/Project-Gauntlet/releases).
2. Run it. Pick your disc image (`.iso` or `.xiso`) and a folder to install to.
3. Click **Install** and wait a few minutes. The first time, it also downloads a compiler (about 190 MB).
   You don't need admin rights.
4. Start **Project Gauntlet** from the shortcut. The launcher opens: click **Play**.

![Installer](docs/images/installer.jpg)

<details>
<summary><b>More Windows details</b></summary>

- No installer wanted? Use `ProjectGauntlet-<version>-Windows-x64.zip` from the same page.
- `launcher.exe` in the install folder opens the launcher too.
- You can move the install folder later. Start `launcher.exe` from the new place once; it moves the shortcuts and the
  uninstall entry with it.
- If the setup fails, the reason is in `%TEMP%\ProjectGauntlet-setup.log`. Please attach that file to a bug report.

</details>

### Linux

1. Download `ProjectGauntlet-Linux-x64-<version>.tar.gz` from the
   [releases page](https://git.8gramlabs.com/8gramlabs/Project-Gauntlet/releases) and unpack it.
2. Install what it needs:
   - Ubuntu/Debian: `sudo apt install python3 clang libvulkan1 mesa-vulkan-drivers`
   - Fedora: `sudo dnf install python3 clang vulkan-loader mesa-vulkan-drivers`
   - Arch: `sudo pacman -S python clang vulkan-icd-loader` (plus your GPU's Vulkan driver)
3. Run `./setup.sh --iso "<your disc image>"`, or double-click `setup.sh`.
4. Start **Project Gauntlet** from your apps menu.

<details>
<summary><b>More Linux details</b></summary>

You need glibc 2.38 or newer (Ubuntu 24.04, Debian 13, Fedora 39, Linux Mint 22, Arch, SteamOS 3.6 or newer),
Python 3.9 or newer, clang or gcc, and a Vulkan driver. Add `--hd <pack folder>` for HD textures. Settings are in
`settings.ini` in the install folder (default `~/.local/share/project-gauntlet`). See `README-Linux.txt` in the
package.

</details>

### Android

1. Install the game on your PC first (above).
2. In the launcher, click **Android...** The first time takes 10 to 20 minutes.
3. Copy `ProjectGauntlet-<version>-Android.apk` from the install folder to your phone and open it.
4. The first start takes about a minute.

Needs Android 13 or newer (arm64, Vulkan). There's on-screen touch control, and controllers work too.

<details>
<summary><b>Why there's no APK to download, and how it's made</b></summary>

An APK of the game would contain the game, so your PC makes it from the copy you installed:

1. Your PC already turned your disc's game code into a PC game.
2. **Android...** builds that same code for phones with Google's Android tools (downloaded once, about 700 MB).
3. It puts your game into an empty app (`android/template.apk`) that ships with each release and holds no game.
4. It signs the app with a key made on your PC (`android\signing-key.json`). Keep that file: an update only installs
   over the old app when it is signed with the same key.

Nothing leaves your PC except the APK you copy to your own phone. Busy scenes can dip below 60 fps on phones;
`GT_SCALE=2` in `settings.ini` in the app's folder (`Android/data/com.eightgramlabs.gauntlet/files`) helps.

</details>

### HD textures (optional)

The game looks fine without them. For HD textures, download the community *Gauntlet Dark Legacy HD 2.0* pack
([Google Drive](https://drive.google.com/file/d/1QN0gNCpc3p0pgFx2zmSlYOAePSD4DEMY/view?usp=drive_link)), unpack it,
and pick its folder (for example `...\SLUS-20047\replacements`) in the setup or the launcher. Our own HD pack,
with the HD movies, is coming.

## Controls

| Xbox pad | Keyboard |
|---|---|
| D-pad | Arrow keys |
| Left stick | W A S D |
| A / B / X / Y | Z / X / C / V |
| Black / White | F / G |
| LT / RT | Q / E |
| START / BACK | Enter / Backspace |
| | F11 or Alt+Enter: fullscreen |

Xbox, PlayStation, Switch Pro, 8BitDo and most other controllers work. Every connected controller is found
automatically, so more players can join. Remap buttons in the launcher under **Recomp Settings > Controls**, or in
game (pause, **Recomp Settings > Controls**).

![Launcher controls page](docs/images/launcher_controls.jpg)

## Item wheel

Each player gets their own wheel with the game's item icons.

| Action | Controller | Keyboard |
|---|---|---|
| Open the wheel | D-pad up | Up arrow |
| Pick an item | Right stick | Left / Right arrows |
| Next / previous page | R1 / L1 (RB / LB) | |
| Turn the item on or off | D-pad up | Up arrow |
| Close the wheel | D-pad down | Down arrow |

- The middle shows the item's name, **ON** or **OFF**, and the time left.
- Items that are **ON** show as small icons above your HUD with their seconds left. Below 10 seconds they blink.
- An item only uses up its time while it is **ON**.
- Want the old text menu back? Tick **Classic inventory** in the launcher.

<details>
<summary><b>Your own icons</b></summary>

Put PNG files in an `invui` folder in the game folder, named after the item (for example `fire_shield.png`) or after
the game's icon (for example `SHP_FIRE_SHIELD.png`). On Android the touch controls have no right stick, so there the
d-pad left/right steps through items.

</details>

## Shop

Each player gets their own shop, so up to 4 players can shop at once.

- **Shop** tab: everything for sale, with the price and how many you have.
- **Stats** tab: +10 Strength, Speed, Armor or Magic for 1000 gold each.
- **Owned** tab: everything you carry, and what it sells for. You can sell anything, even chest finds.
- **Sell All** sells everything at once.
- The buttons shown match your controller (Xbox, PlayStation, Nintendo or keyboard).

| Action | Xbox | PlayStation | Keyboard |
|---|---|---|---|
| Move | D-pad or left stick | D-pad or left stick | Arrows |
| Switch tab | LB / RB or LT / RT | L1 / R1 or L2 / R2 | Q / E |
| Buy | A | Cross | Z |
| Sell | X | Square | C |
| Sell All | Y | Triangle | V |
| Leave | B | Circle | X |

**Classic inventory** in the launcher also brings back the original shop.

## Settings

Open the launcher and choose **Recomp Settings** (Display, Graphics, Effects, Gameplay, HD Textures, Controls, Cheats, Tools).
The same settings are in the game too: pause, then **Recomp Settings** (or press F1), and use your controller or
keyboard. Most change at once; window and renderer settings (resolution, widescreen, 60 fps, anti-aliasing and
similar) say "next start". Everything is saved in `settings.ini` in the game folder. The launcher window can be resized.

| Setting | What it does |
|---|---|
| Resolution / scale | How sharp the picture is |
| Widescreen | Fills 16:9 and wider screens |
| 60 fps | On by default; untick for the original 30 fps |
| Anti-aliasing (MSAA, FXAA) | Smoother edges |
| FSR upscaling | FSR 1 draws fewer pixels for slower cards. FSR 3 (Windows) gives the smoothest edges, in place of MSAA. Elsewhere FSR 3 falls back to FSR 1 |
| Camera zoom out | Shows more of the level around you, up to 150%, like a wider field of view. Only in levels |
| Quality | Low, Medium, High or Ultra set the settings above, lighting and fog at once. In the launcher, **Auto-detect now** picks one for your graphics card |
| Sharpen, CRT look | Picture filters |
| Lighting | Original, Enhanced or Ray traced. See [Lighting](#lighting) |
| Fog, motion blur, colour mood, brightness, contrast, colour strength | See [Fog, motion blur and colour](#fog-motion-blur-and-colour) |
| Frame generation | Smoother motion on 120 Hz and faster monitors. See [Frame generation](#frame-generation) |
| Hit flash | How bright characters flash when hit (Soft, Full, Off) |
| Gore | More blood, stains on the floor |
| Radar | A small radar in the middle of the HUD bar (off by default) |
| HUD in your colour | Your HUD panel takes your hero's colour |
| Classic inventory | The game's original inventory and shop |
| HD textures | Pick a texture pack folder |
| Controls | Remap controller buttons (keyboard keys in the launcher). Every connected controller is found automatically |

Camera zoom out. Left: Off. Right: 150%.

![Camera zoom off vs 150%](docs/images/camera_zoom.jpg)

![Launcher](docs/images/launcher.jpg)

![Launcher Recomp Settings](docs/images/launcher_settings.jpg)

![Launcher Effects page](docs/images/launcher_effects.jpg)

## Lighting

Three looks, under **Recomp Settings > Effects > Lighting**. In game it changes at once.

| Choice | What you get |
|---|---|
| Original (default) | The Xbox lighting |
| Enhanced | Torches, fire and spells light the rooms, with soft shading in corners and a glow on bright things |
| Ray traced | The same, with real shadows from lights and from the sun |

Left: Original. Right: Ray traced. (The HD textures in these pictures are not in a release yet.)

![Original lighting vs ray traced lighting in the Tower](docs/images/lighting_tower.jpg)

- **Ray traced** needs Windows and a graphics card with ray tracing (NVIDIA RTX, AMD RX 6000 or newer). Other cards, Linux
  and Android get Enhanced instead.
- On a slower card it lowers its own quality to keep the game smooth.
- Only tested on an RTX 4080 SUPER so far. Tell us how it runs on yours.

## Fog, motion blur and colour

All under **Recomp Settings > Effects**, all off by default, and all change at once in game.

| Setting | Choices | What you get |
|---|---|---|
| Fog and light beams | Off, Light, Strong | A thin haze, mist on the floor where the heroes walk, glowing air around torches and spells, and beams of light |
| Motion blur | Off, Light, Strong | What moves fast is smeared; your hero and the HUD stay sharp |
| Colour mood | Original, Warm, Cold, Gothic, Vivid | The look of the whole picture |
| Brightness, Contrast, Colour strength | -30% to +30% | Fine tuning of the picture |

Left: fog off. Right: fog Strong, with Ray traced lighting in both.

![Fog off vs fog Strong in the Tower](docs/images/fog_tower.jpg)

![Colour moods](docs/images/picture_moods.jpg)

- Fog works with any lighting, also Original. It works on Linux too.
- Fog and motion blur cost some graphics card time: on an RTX 4080 SUPER each added about 15 W, and light fog with ray tracing about 35 W. On a slow card, leave them off or use the Low preset.

## Frame generation

Puts one made-up frame between every two real ones (AMD FSR 3), so 60 fps looks like 120. Switch it on under
**Recomp Settings > Graphics > Frame generation**. It is off by default.

- Made for monitors of 120 Hz and up, on Windows. It is not limited to AMD cards, but only an RTX 4080 SUPER was tested so far.
- The game itself still runs at 60 fps. Like all frame generation it adds a little delay to your buttons.
- If it can't start, the game simply runs without it.

## What works

**The whole game can be played from start to finish:** all 8 heroes, every realm and boss, the secret levels, the
final boss and the ending.

| | |
|---|---|
| Windows, Linux, Android | Working |
| 4 players on one screen | Working |
| Online play | Coming |
| Sound, music, movies | Working |
| HD textures, widescreen, 60 fps | Working |
| Ray traced lighting, frame generation (Windows) | Working, new; tested on one graphics card |
| Install, update, uninstall | Working |

Known issues:
- Some textures stay original because the community pack has no file for them (for example the button icons).
- Loading screens are a bit faster at 60 fps. If something runs at the wrong speed, tell us; untick 60 fps to go back.
- The game runs at 60 fps at most, also on 120/144 Hz screens. Frame generation makes it look smoother there.
- With ray tracing and frame generation both on, the Tower can dip to 55 fps for the first seconds.
- Very busy scenes can dip on phones.

## For developers

<details>
<summary><b>How it works</b></summary>

- `recomp/lift.py` translates the x86 code of `Default.xbe` to C: about 228k instructions, with the x87 FPU
  modeled. A differential oracle compares lifted functions with an emulator run on the original bytes.
- `runtime/` holds the Xbox kernel, file system and threads, DirectSound mixed in software, and a Direct3D 11
  translation of the NV2A push buffer.
- Ray tracing and frame generation (Windows) use a Vulkan device next to Direct3D 11 on the same graphics card, with
  shared textures: `rt_vk.c` (ray queries), `vk_present.c` (swap chain), `mvec.c` (motion vectors) and `vk_fg.c` (FSR 3).
- `runtime/src/hdtex.c` matches textures against PCSX2 packs. It rebuilds the PS2 TEX0 hash by laying the indices
  out as 256-byte GS memory blocks, and the CLUT hash from the palette. When a pack has several palette variants of
  one texture, it picks the closest by image comparison. Loaded HD textures stay within a VRAM budget.
- `installer/` holds the setup and launcher (one Win32 exe), and `tools/gt_build.py` runs the on-PC build.
- Linux and Android use the same runtime and renderer through a small Win32 compatibility layer
  (`runtime/src/linux/`), DXVK Native (Direct3D 11 on Vulkan), vkd3d-shader and SDL3. `tools/gt_android.py` builds
  the APK on the player's PC.
- `tools/hdtex/` holds the HD pack tools: texture extraction, AI upscaling, redraws, HD movies.

See [docs/design.md](docs/design.md) and [docs/installer.md](docs/installer.md) for the details.

</details>

<details>
<summary><b>Building from source</b></summary>

Requirements: Python 3 with `capstone` and your disc image. The compiler (llvm-mingw) is downloaded into the build
folder.

```bat
python -I tools\gt_build.py --root <build folder> --iso "<path to your disc image>"
<build folder>\gauntlet.exe
```

This is the same build the installer runs. `python -I installer\build.py` packages
`dist\ProjectGauntlet-Setup-<version>.exe` and the portable zip. Visual Studio is not needed.

</details>

## Credits

- **Frame generation:** [AMD FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) 1.1.4 (FSR 3), copyright
  Advanced Micro Devices, MIT license. The Windows package includes AMD's signed `amd_fidelityfx_vk.dll`.
- **Controllers:** [SDL 3](https://libsdl.org) and [SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB) (zlib license).
- **Linux and Android graphics:** [DXVK Native](https://github.com/doitsujin/dxvk) and [vkd3d-shader](https://gitlab.winehq.org/wine/vkd3d).
- **Disassembly:** [Capstone](https://www.capstone-engine.org) (BSD license).

The license texts are in the `licenses` folder of each package.

## Legal

This is an unofficial fan project. It isn't made, approved or supported by the owners of *Gauntlet* or by Microsoft.
*Gauntlet*, *Gauntlet: Dark Legacy* and everything related belong to their respective owners. Xbox is a trademark
of Microsoft.

- **No game files are included.** This repository and the installer only have original source code, build scripts
  and settings. They contain no game program, translated game code, graphics, sound, video or text. The translated
  code is made on your own PC and is never published.
- **You need to own the game.** The installer only works with your own Xbox disc image of *Gauntlet: Dark Legacy*.
  It checks the image and builds the game on your own PC. Please don't ask for or share game files or disc images
  here. Those issues will be closed.
- **No piracy.** This project doesn't help anyone get the game. To read the game's code, the tools unpack the program
  from your own disc on your own PC, the same way other Xbox recompilation projects do.
- **Android:** the APK is built on your own PC and holds your own game files. Please don't share it.
- **HD texture packs**: the community pack is third-party work and not part of this project; the link above points
  to a community upload.
- **Screenshots** in `docs/images/` were taken with this project running the author's own copy of the game. They're
  only here to show progress.
- **Rights holders:** if you have a concern, please open an issue or contact the maintainer, and it will be handled
  quickly.
