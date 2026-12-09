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
[![60 fps](https://img.shields.io/badge/60_fps-default-success)](#features)
[![Multiplayer](https://img.shields.io/badge/multiplayer-local_4_players-blue)](#features)
[![Netplay](https://img.shields.io/badge/online_netplay-coming_soon-lightgrey)](#features)

This project is free, and it stays free. I work on it in my free time. If you'd like to support that, you can leave a tip on Ko-fi. Donations are completely optional and don't unlock anything.

[![Support me on Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/8gram_labs)

A static recompilation by 8gram Labs: the original x86 game code is translated to C and compiled natively for
64-bit Windows (Direct3D 11), Linux (Vulkan through DXVK) and Android phones (arm64, Vulkan), with HD texture packs,
widescreen, a locked 60 fps, MSAA, support for almost any controller, an HD item wheel, an HD shop, an optional
gore mode and a launcher.

<p>
<a href="docs/images/item_wheel.jpg"><img src="docs/images/item_wheel.jpg" width="49%" alt="The HD item wheel in a fight"></a>
<a href="docs/images/shop_stats.jpg"><img src="docs/images/shop_stats.jpg" width="49%" alt="The HD shop: Stats tab"></a>
</p>
<p>
<a href="docs/images/gore.jpg"><img src="docs/images/gore.jpg" width="49%" alt="Gore option: blood stains on the floor"></a>
<a href="docs/images/widescreen.jpg"><img src="docs/images/widescreen.jpg" width="49%" alt="Widescreen with HD textures"></a>
</p>

![Launcher](docs/images/launcher.jpg)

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
>   code is right here, so you're always welcome to check what it does or [build it yourself](#building-from-source-developers).

## Contents

- [Features](#features)
- [HD textures: before and after](#hd-textures-before-and-after)
- [Widescreen](#widescreen)
- [Install](#install)
- [Controls](#controls)
- [Item wheel (new)](#item-wheel-new)
- [Shop (new)](#shop-new)
- [Status](#status)
- [How it works](#how-it-works)
- [Building from source (developers)](#building-from-source-developers)
- [Legal](#legal)

## Features

- **Native builds, no emulator.** Every function of `Default.xbe` is lifted to C and compiled for the machine it
  runs on: 64-bit Windows, Linux (x86-64) and Android (arm64).
- **Linux.** A native build with the same renderer on Vulkan (DXVK), SDL3 for window, sound and controllers, and a
  `setup.sh` installer with menu entry, updates and uninstall.
- **Android.** Your PC turns your installed game into an APK for your phone or tablet. It has on-screen touch
  controls and supports Bluetooth and USB controllers. See [Android](#android).
- **High resolution.** The game renders at a multiple of 640x480, sized to your monitor by default (up to 6x,
  3840x2880).
- **Widescreen (hor+).** It fills 16:9, 21:9 and wider screens with more of the level. The HUD stays centered and
  the menus are pillarboxed.
- **HD texture packs (optional).** It loads PCSX2-format replacement packs made for the PS2 version, such as the
  community *Gauntlet Dark Legacy HD 2.0* pack ([download](https://drive.google.com/file/d/1QN0gNCpc3p0pgFx2zmSlYOAePSD4DEMY/view?usp=drive_link)). The PS2 texture hashes are
  rebuilt from the Xbox data, so the pack works unchanged.
- **60 fps.** The Xbox game caps itself at 30 fps but times its game logic from a 60 Hz clock. The port paces
  frames on that clock, so it runs at a locked 60 fps by default without speeding the game up (30 fps is a launcher
  option).
- **Anti-aliasing and filtering.** Up to 8x MSAA, FXAA and 16x anisotropic filtering.
- **Post-processing.** Optional sharpening (good with HD textures) and a CRT scanline look.
- **Softer hit flash.** Characters hit in combat get a translucent white tint instead of a solid white
  silhouette (Soft by default; Full shows the original look, Off removes it).
- **Borderless fullscreen.** Toggle with F11 or Alt+Enter.
- **Local multiplayer for up to 4 players** on almost any controller: Xbox, PlayStation 3/4/5, Switch Pro and
  Joy-Con, Steam Controller, 8BitDo and other USB or Bluetooth pads (SDL3). **Online netplay is coming soon**; for
  now, multiplayer is local (same screen).
- **HD item wheel.** A per-player radial inventory with the game's item icons, timers, pages and an
  items-in-use bar. Pick items with the right stick, change page with L1/R1. See [Item wheel](#item-wheel-new).
- **HD shop.** A per-player shop with Shop, Stats and Owned tabs, an icon grid and button prompts for your own
  controller. Sell anything you carry, chest finds included, or everything at once. See [Shop](#shop-new).
- **Gore (optional).** More blood when enemies die, and blood stains that stay on the floor where they fell.
  Tick **Gore** in the launcher (`GT_GORE=3` under `[settings]` in `settings.ini`). Off by default.
- **No cinematic bars.** The black letterbox bars the game draws over some moments (Sumner speaking in the Tower,
  the crystals at the start) are removed, so they no longer float over the picture on a wide screen.
  `GT_LETTERBOX=1` brings them back.
- **New HUD (in progress).** A redrawn HUD bar with a stone panel in your character's colour, a turbo arc and a
  big name, as in the screenshots. It is not in a release yet.
- **Remappable controls.** Rebind keyboard keys and gamepad buttons in the launcher.
- **Launcher.** Play, check for updates, change display and control settings, pick an HD pack, uninstall.
- **Auto-update.** A new release is downloaded and the game is rebuilt from your installed data, without the disc
  (Windows and Linux).

## HD textures: before and after

Left: the original textures. Right: the HD pack. The yellow box on each full view is shown at 1:1 below it.

![Courtyard](docs/images/hd_courtyard.jpg)
![Docks](docs/images/hd_docks.jpg)

<details>
<summary><b>More comparisons</b> (forest, carnival, spire, town, combat, realm map)</summary>

![Forest](docs/images/hd_forest.jpg)
![Carnival](docs/images/hd_carnival.jpg)
![Spire](docs/images/hd_spire.jpg)
![Town](docs/images/hd_town.jpg)
![Combat](docs/images/hd_combat.jpg)
![Castle map](docs/images/hd_castle_map.jpg)

</details>

## Widescreen

![Widescreen 16:9 with HD textures, gore on](docs/images/widescreen.jpg)

## Install

### Windows

1. Download `ProjectGauntlet-Setup-<version>.exe` from the
   [releases](https://git.8gramlabs.com/8gramlabs/Project-Gauntlet/releases) page.
2. Run the setup. Choose your disc image (`.iso` / `.xiso`), an install folder and, optionally, an HD texture pack
   folder.
3. Click **Install**. On first install the setup downloads the compiler (llvm-mingw, about 190 MB) into the install
   folder. No administrator rights are needed. It then extracts, translates and compiles the game. Expect a few minutes
   the first time and about 1 minute for updates.
4. Start the game with the **Project Gauntlet** shortcut. It opens the launcher.

`launcher.exe` in the install folder opens the launcher too. You can move the install folder later, for example to
another drive: start `launcher.exe` from the new place once and it moves the shortcuts and the uninstall entry with
it (0.2.3 and newer). If the setup cannot write to the folder you chose, its error says which step failed and why;
the details are also in `%TEMP%\ProjectGauntlet-setup.log`. Please attach that file to a bug report.

![Installer](docs/images/installer.jpg)

Without an installer: `ProjectGauntlet-<version>-Windows-x64.zip` from the same page.

### Linux

1. Download `ProjectGauntlet-Linux-x64-<version>.tar.gz` from the
   [releases](https://git.8gramlabs.com/8gramlabs/Project-Gauntlet/releases) page and unpack it.
2. You need glibc 2.38 or newer (Ubuntu 24.04, Debian 13, Fedora 39, Linux Mint 22, Arch, SteamOS 3.6 or newer),
   Python 3.9 or newer, clang or gcc, and a Vulkan driver:
   - Ubuntu/Debian: `sudo apt install python3 clang libvulkan1 mesa-vulkan-drivers`
   - Fedora: `sudo dnf install python3 clang vulkan-loader mesa-vulkan-drivers`
   - Arch: `sudo pacman -S python clang vulkan-icd-loader` (plus your GPU's Vulkan driver)
3. Run `./setup.sh --iso "<your disc image>"` (add `--hd <pack folder>` for the HD textures). Double-clicking
   `setup.sh` asks for the image with a dialog. The build takes a few minutes.
4. Start **Project Gauntlet** from your applications menu. Settings live in `settings.ini` in the install folder
   (default `~/.local/share/project-gauntlet`). See `README-Linux.txt` in the package for the details.

### HD texture pack (optional)

The game looks and plays fine without it. To use HD textures, download the community *Gauntlet Dark Legacy HD 2.0*
pack ([Google Drive](https://drive.google.com/file/d/1QN0gNCpc3p0pgFx2zmSlYOAePSD4DEMY/view?usp=drive_link)) or any other PCSX2 replacement pack for the PS2 version (serial
`SLUS-20047`). Unpack it, then pick its folder, for example `...\SLUS-20047\replacements`, in the setup or the
launcher (Linux: `--hd <folder>` or `GT_HDTEX` in `settings.ini`). The pack is used where it is and is not copied.
Uninstalling never touches it.

### Android

![Android: the Tower with the on-screen controls (Galaxy S26 Ultra)](docs/images/android.jpg)

The game also runs on Android phones and tablets (arm64, Android 13 or newer, Vulkan). The APK is built on your PC
from your installed game, so it holds only your own copy:

1. Install the game on your PC first (Windows setup above, or `setup.sh` on Linux).
2. In the launcher, click **Android...** (Linux: `./setup.sh --android`). The first build downloads Google's Android
   NDK (about 700 MB) and takes 10 to 20 minutes. Later builds take a few minutes.
3. Copy `ProjectGauntlet-<version>-Android.apk` (about 1 GB) from the install folder to the phone and open it there.
   Android asks you to allow installs from that app once.
4. The first start unpacks the game files, which takes about a minute.

#### How the Android build works

There is no APK to download, on purpose: an APK of the game would contain the game. Your PC makes it instead,
from the copy you installed:

1. **Your PC already has the game.** The Windows or Linux install translated your disc's game code to C and
   compiled it for your PC.
2. **Android... compiles that same code for phones.** The launcher downloads Google's Android NDK (the official
   compiler for Android) once into the install folder, and compiles the translated game code for arm64 phones.
3. **It fills in an empty app.** Each release ships an Android app "shell" (`android/template.apk`) with the
   runtime pieces only: SDL3, the Vulkan graphics layer (DXVK and vkd3d) and the Java start-up code. It contains no
   game code and no game files. Your PC adds the compiled game and your game files to it.
4. **It signs the app with your own key.** Android only installs signed apps, so your PC makes a signing key the
   first time (`android\signing-key.json`) and signs every build with it.
5. **You install it.** The finished `ProjectGauntlet-<version>-Android.apk` stays in your install folder. Copy it to
   your phone and open it. On the first start the app unpacks the game files into its own storage.

Nothing leaves your PC except the APK you copy to your own phone. Rebuild the APK after updating the PC install to
get the new version on your phone.

On-screen controls show until a controller is connected: a stick that appears where your left thumb lands,
A/B/X/Y, White/Black, the triggers in the top corners and BACK/START at the top. The game runs at 60 fps on recent
phones (tested on a Galaxy S26 Ultra); very busy scenes can dip, and `GT_SCALE=2` in `settings.ini` in the app's
folder (`Android/data/com.eightgramlabs.gauntlet/files`) lowers the load. Each PC signs its APKs with its own key, stored in
`android\signing-key.json` in the install folder. Keep that file: a new build only installs over the old one when it
is signed with the same key.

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

Controllers work too: Xbox, PlayStation, Switch Pro, 8BitDo and most other pads (buttons go by position, so the bottom face button is A). A pad that is not recognised gets a generic layout; its SDL mapping line can go in `controllers.txt` in the game folder. Set the number of players and remap keys and buttons in the launcher (**Controls**).

![Launcher controls page](docs/images/launcher_controls.jpg)

## Item wheel (new)

An HD item wheel replaces the game's small text inventory. Each player gets their own wheel, sized to fit above
their own HUD box, so it works with 4 players on one screen. It shows the game's own item icons, read from your
game files (nothing is shipped).

**How to use it in a level or in the Tower:**

| Action | Controller | Keyboard |
|---|---|---|
| Open the wheel | D-pad up | Up arrow |
| Select an item | Right stick: point at the item | Left / Right arrows |
| Next / previous page | R1 / L1 (RB / LB) | |
| Turn the selected item on or off | D-pad up | Up arrow |
| Close the wheel | D-pad down | Down arrow |

- The center shows the item's name, **ON** or **OFF**, and its time left. A ring around each icon shows the time
  left too.
- The wheel holds 8 items per page. With more items, the dots between **L1** and **R1** show which page you are
  on. The hints above the wheel show these controls in the game.
- While the wheel is open, the d-pad left/right and the right stick do not reach the game.
- An item only uses up its time while it is **ON**.

When the wheel is closed, every item that is **ON** shows as a small icon above your HUD box with its seconds left.
Under 10 seconds the number turns red and the icon blinks.

The wheel is on by default. To go back to the game's original text inventory, tick **Classic inventory** in the
launcher (or set `GT_INVUI=0` under `[settings]` in `settings.ini`). On Android the on-screen controls have no right
stick, so there the d-pad left/right still step through items. Your own icons can
replace the game's: put PNG files in an `invui` folder in the game folder, named after the item (for example
`fire_shield.png`) or after the game's icon (for example `SHP_FIRE_SHIELD.png`).

## Shop (new)

An HD shop replaces the game's scroll menu in the Tower. Each player gets their own shop in their own column, so
up to 4 players can shop at the same time.

- **Shop** tab: everything for sale, with the price and how many you own. Items you cannot afford, or have the
  most of already, show the Buy button greyed out.
- **Stats** tab: buy +10 Strength, Speed, Armor or Magic for 1000 gold each (the game sells these too, on its
  last shop page).
- **Owned** tab: everything you carry, with an **xN** count and its sell price. You can sell anything, chest finds
  included: items the original game would not buy back sell for 3/4 of their shop price.
- **Sell All** sells everything on the Owned tab at once; the button shows the total first.
- Buying and selling run the game's own shop code, so gold, limits, sounds and saves work as before.
- The button prompts match each player's controller: Xbox, PlayStation, Nintendo or keyboard, remapped buttons
  included.

| Action | Xbox | PlayStation | Keyboard |
|---|---|---|---|
| Move between items | D-pad or left stick | D-pad or left stick | Arrows |
| Switch tab | LB / RB or LT / RT | L1 / R1 or L2 / R2 | Q / E |
| Buy (Shop tab) | A | Cross | Z |
| Sell (Owned tab) | X | Square | C |
| Sell All (Owned tab) | Y | Triangle | V |
| Leave the shop | B | Circle | X |

On a Nintendo controller the buttons are in the same places as on an Xbox pad, with Nintendo's own labels.
The **Classic inventory** setting in the launcher (`GT_INVUI=0`) also brings back the original shop.

## Status

**The game is playable from start to finish.** Every realm, boss and secret level has been played through on the
recompiled build. Most of these runs used scripted input with test cheats (invincibility, low boss health) to get
through quickly.

| Area | State |
|---|---|
| Boot, intro movies, title, character select | Working (all 8 starting heroes) |
| Tower hub, saves, loading, level progression | Working |
| All eight realms and their bosses | Working (including the Lich, the Yeti and the Plague Fiend) |
| Locked worlds and the final boss | Working: Skorne, Garm and the ending movie |
| Secret levels S1 to S9 | All load and return to their parent level |
| Local multiplayer (up to 4 pads) | Working |
| Online netplay | Coming soon |
| Linux | Working: install, update, uninstall, play (Ubuntu 24.04, Debian 13) |
| Android | Working: built from your PC install, touch controls, controllers, 60 fps on a Galaxy S26 Ultra |
| Sound, music, movies | Working |
| HD textures, widescreen, MSAA, post-processing | Working |
| 60 fps (default) | Locked 60.0 fps on PC and phone; enemy attack timing, effects and walk speed match 30 fps |
| Installer, launcher, updates, uninstall | Fresh install, update and uninstall tested on Windows and Linux |

Known gaps:
- About 8% of the textures seen in a level stay original: the pack has no file for them (Xbox-only art such as
  the A/B button icons, and some effect animations).
- At 60 fps loading screens finish sooner (the loader works per frame). Report anything that runs at the wrong
  speed; the launcher's 60 fps box (settings.ini `GT_FPS=30`) switches back to the original 30.
- High refresh rates (120/144 Hz) are not supported: much of the game logic counts whole 60 Hz ticks.
- Android: very busy scenes can drop below 60 fps on phones (many small draw calls); only tested on a Snapdragon
  (Adreno) phone so far.
- Real PlayStation and Xbox controllers have only been tested through simulated pads so far.
- Not yet tested on a clean PC (Windows Sandbox).

## How it works

- `recomp/lift.py` translates the x86 code of `Default.xbe` to C: about 228k instructions, with the x87 FPU
  modeled. A differential oracle compares lifted functions with an emulator run on the original bytes.
- `runtime/` holds the Xbox kernel, file system and threads, DirectSound mixed in software, and a Direct3D 11
  translation of the NV2A push buffer.
- `runtime/src/hdtex.c` matches textures against PCSX2 packs. It rebuilds the PS2 TEX0 hash by laying the indices
  out as 256-byte GS memory blocks, and the CLUT hash from the palette. When a pack has several palette variants of
  one texture, it picks the closest by image comparison. Loaded HD textures stay within a VRAM budget.
- `installer/` holds the setup and launcher (one Win32 exe), and `tools/gt_build.py` runs the on-PC build.
- Linux and Android use the same runtime and renderer through a small Win32 compatibility layer
  (`runtime/src/linux/`), DXVK Native (Direct3D 11 on Vulkan), vkd3d-shader and SDL3. `tools/gt_android.py` builds
  the APK on the player's PC: it compiles the translated code with the Android NDK, adds it and the player's game
  files to a template APK that holds no game code, and signs it with a key made on that PC.

See [docs/design.md](docs/design.md) and [docs/installer.md](docs/installer.md) for the details.

## Building from source (developers)

Requirements: Python 3 with `capstone` and your disc image. The compiler (llvm-mingw) is downloaded into the build
folder.

```bat
python -I tools\gt_build.py --root <build folder> --iso "<path to your disc image>"
<build folder>\gauntlet.exe
```

This is the same build the installer runs: extract, check the disc, translate, compile and link.
`python -I installer\build.py` packages `dist\ProjectGauntlet-Setup-<version>.exe` and the portable zip with the same
compiler. Visual Studio is not needed anywhere.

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
- **HD texture packs** are third-party community work and are not part of this project; the link above points to a
  community upload.
- **Screenshots** in `docs/images/` were taken with this project running the author's own copy of the game. They're
  only here to show progress.
- **Rights holders:** if you have a concern, please open an issue or contact the maintainer, and it will be handled
  quickly.
