<div align="center">

<img src="docs/images/icon.png" width="160" alt="Project Gauntlet icon">

# Project Gauntlet

**Gauntlet: Dark Legacy (Xbox) rebuilt as a native game for Windows, Linux and Android.**

[![Download the latest release](https://img.shields.io/badge/Download-latest%20release-2ea44f?style=for-the-badge&logo=data:image/svg%2bxml;base64,PHN2ZyB4bWxucz0iaHR0cDovL3d3dy53My5vcmcvMjAwMC9zdmciIHZpZXdCb3g9IjAgMCAyNCAyNCI%2BPGRlZnM%2BPGNsaXBQYXRoIGlkPSJsIj48cmVjdCB3aWR0aD0iMTIiIGhlaWdodD0iMjQiLz48L2NsaXBQYXRoPjxjbGlwUGF0aCBpZD0iciI%2BPHJlY3QgeD0iMTIiIHdpZHRoPSIxMiIgaGVpZ2h0PSIyNCIvPjwvY2xpcFBhdGg%2BPC9kZWZzPjxwYXRoIGQ9Ik03IDUgMi41IDEyIDcgMTkiIGZpbGw9Im5vbmUiIHN0cm9rZT0iI2Y1ZjdmYSIgc3Ryb2tlLXdpZHRoPSIyLjYiIHN0cm9rZS1saW5lam9pbj0ibWl0ZXIiLz48cGF0aCBkPSJNMTcgNSAyMS41IDEyIDE3IDE5IiBmaWxsPSJub25lIiBzdHJva2U9IiNmYjYxMTYiIHN0cm9rZS13aWR0aD0iMi42IiBzdHJva2UtbGluZWpvaW49Im1pdGVyIi8%2BPGcgZmlsbD0ibm9uZSIgc3Ryb2tlLXdpZHRoPSIyLjMiPjxnIGNsaXAtcGF0aD0idXJsKCNsKSIgc3Ryb2tlPSIjZjVmN2ZhIj48Y2lyY2xlIGN4PSIxMiIgY3k9IjgiIHI9IjMuMyIvPjxjaXJjbGUgY3g9IjEyIiBjeT0iMTYiIHI9IjMuNiIvPjwvZz48ZyBjbGlwLXBhdGg9InVybCgjcikiIHN0cm9rZT0iI2ZiNjExNiI%2BPGNpcmNsZSBjeD0iMTIiIGN5PSI4IiByPSIzLjMiLz48Y2lyY2xlIGN4PSIxMiIgY3k9IjE2IiByPSIzLjYiLz48L2c%2BPC9nPjwvc3ZnPgo=)](https://git.8gramlabs.com/8gramlabs/Project-Gauntlet/releases/latest)
<a href="https://git.8gramlabs.com/8gramlabs/Project-Gauntlet/releases/latest"><img src="https://git.8gramlabs.com/badge/8gramlabs/Project-Gauntlet/downloads.svg" alt="Downloads"></a>

[![HD textures (optional)](https://img.shields.io/badge/HD%20textures-optional%20pack-1e88e5?style=for-the-badge&logo=googledrive&logoColor=white)](#hd-textures-optional)

[![Windows](https://img.shields.io/badge/Windows-supported-0078D6?logo=windows&logoColor=white)](#install)
[![Linux](https://img.shields.io/badge/Linux-supported-FCC624?logo=linux&logoColor=black)](#linux)
[![Android](https://img.shields.io/badge/Android-supported-3DDC84?logo=android&logoColor=white)](#android)
[![Latest release](https://img.shields.io/gitea/v/release/8gramlabs/Project-Gauntlet?gitea_url=https%3A%2F%2Fgit.8gramlabs.com&color=8A2BE2&label=latest)](https://git.8gramlabs.com/8gramlabs/Project-Gauntlet/releases/latest)
[![60 fps](https://img.shields.io/badge/60_fps-default-success)](#whats-new)
[![Multiplayer](https://img.shields.io/badge/multiplayer-local_4_players-blue)](#whats-new)
[![Netplay](https://img.shields.io/badge/online_netplay-beta-orange)](#online-play-beta)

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
- [Online play (beta)](#online-play-beta)
- [Settings](#settings)
- [Lighting](#lighting)
- [Fog, motion blur and colour](#fog-motion-blur-and-colour)
- [HUD](#hud)
- [Achievements](#achievements)
- [Frame generation](#frame-generation)
- [HDR](#hdr)
- [What works](#what-works)
- [Reporting a bug](#reporting-a-bug)
- [For developers](#for-developers)
- [Credits](#credits)
- [Legal](#legal)

## What's new

Everything here is optional or can be switched off in the launcher.

- **Runs on Windows, Linux and Android.** A real PC game, not an emulator.
- **HD and widescreen.** Sharp picture at your monitor's resolution, and widescreen shows more of the level.
- **Smooth 60 fps.** The game speed stays the same.
- **Up to 4 players** on one screen, with almost any controller.
- **Bug report key.** Press F12 when something looks wrong: the game saves one zip on your Desktop to attach to an issue. [More](#reporting-a-bug)
- **Achievements.** 23 to unlock, with a pop-up and a chime. [More](#achievements)
- **Online play (beta).** Up to 4 players on different PCs, Windows and Linux together. Share a join code, no account and no server. [More](#online-play-beta)
- **New lighting (optional).** Torches and spells light the rooms, with real ray-traced shadows on RTX-class cards. [More](#lighting)
- **Materials (optional).** Stone floors get a wet sheen and metal catches the light of torches. [More](#materials)
- **Water reflections (optional).** Water, ice water, slime and lava mirror what stands at their edge and glint under torches and crystals. [More](#water-reflections)
- **Smooth characters (optional).** Heroes and monsters get round shading instead of flat faces. [More](#smooth-characters)
- **Fog and light beams, motion blur, colour moods (optional).** Mist on the floor, glowing air around torches, and brightness, contrast and colour controls. [More](#fog-motion-blur-and-colour)
- **Upscaling and quality presets.** AMD FSR 1 or NVIDIA Image Scaling (NIS) for slower cards, on any brand of card; AMD FSR 3, or NVIDIA DLSS and DLAA on RTX cards, for the smoothest edges on Windows; Low to Ultra presets, or let the launcher pick one for your card.
- **Frame generation (optional).** Smoother motion on a fast monitor: AMD FSR 3 or NVIDIA DLSS Frame Generation (60 looks like 120), or our own, which draws the game's 3D scene again for every refresh of your screen (144 a second on a 144 Hz monitor). [More](#frame-generation)
- **NVIDIA Reflex (optional).** Shorter delay between your buttons and the picture on NVIDIA cards, when the card is the limit. Windows.
- **HDR (optional).** On a screen with Windows HDR on, fire, magic and lights shine brighter than white. [More](#hdr)
- **Item wheel.** Pick your items with the right stick. [More](#item-wheel)
- **Shop.** Clear icons and prices, a Stats tab, and sell anything you carry. [More](#shop)
- **Gore (optional).** Drops of blood fly when an enemy is hit or killed, and the pools spread, dry and stay on the floor
  until the level ends. They follow stairs and slopes. Insects bleed green; skeletons, ghosts and other bloodless enemies do not bleed.
- **Cheats (optional).** God mode, max level, all characters, and normal item timers in boss fights (the game runs them 2 to 3 times faster there). See [Settings](#settings).
- **HD texture pack (optional).** Our own free pack: 21,959 textures, 4 times sharper. The launcher downloads it for you. [More](#hd-textures-optional)
- **HD movies (optional).** 36 of the game's movies, 4 times sharper. They come with our HD pack. [More](#hd-textures-optional)
- **HD audio (optional).** New in 0.2.21: the game's sounds and music, remastered. It comes with our HD pack. [More](#hd-textures-optional)
- **Volume sliders for each kind of sound.** New in 0.2.21: hero voices, enemies, weapons, magic, ambience, menus and the announcer, with or without HD audio.
- **No black bars.** The bars the game puts over some scenes are gone. Their captions now show above the HUD.
- **New Diablo-style HUD.** Each player gets a small panel in their own corner of the screen: a red health orb with your health as a number, a turbo orb that goes from green to yellow to red as it fills, your name, level, gold, an XP bar, and your potions and keys. The liquid in the orbs moves, the orb pulses and the skull's eyes light up when your health is low. It comes with the game, no texture pack needed, and can be switched off. [More](#hud)
- **Updates itself.** The launcher downloads new versions for you.

## Before and after

Left: the original. Right: our HD pack. Yellow boxes show the spot that is zoomed in, and what changed. The HD textures and
HD movies in these pictures are our own pack: see [HD textures](#hd-textures-optional) for how to get it.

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

The game looks fine without them.

Our own HD pack (21,959 textures, 36 HD movies and the HD audio, 6.6 GB together) is free and ready to download: **Recomp
Settings > HD Content > No pack yet? Download it** in the launcher fetches it from the project's
[Google Drive folder](https://drive.google.com/drive/folders/1q3f0pVic4VZOTImO_WFyXlvV0hsxBvI6), checks it and unpacks it into the `textures` and `movies` folders and the file `hdaudio.pak` next to the game. A
download that breaks off goes on when you press the button again. Google Drive limits how often a file can be
downloaded in a day; when the button says so, get the two zips from the folder in a browser and unpack them into the
game's folder, and put `hdaudio.pak` there too. **Use the HD movies** on the same page (and **HD movies** in the game's Recomp Settings) turns the
movies off and on. **HD audio** in the game's Recomp Settings > Audio does the same for the sounds and the music.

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
| | F12: save a [bug report](#reporting-a-bug) |

Xbox, PlayStation, Switch Pro, 8BitDo and most other controllers work. Every connected controller is found
automatically, so more players can join. Remap buttons in the launcher under **Recomp Settings > Controls**, or in
game (pause, **Recomp Settings > Controls**).

![Launcher controls page](docs/images/launcher_controls.jpg)

The game's own control styles are still there: pause, then **Settings > Controls > Style**, and press left or right:
Default, Arcade, **Robotron** (the right stick aims and attacks the way you push it) and One Handed.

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

<a id="online-play-beta"></a>
## Online play (beta)

> [!WARNING]
> Online play is **new and in beta**. It works in our tests, but it has not been tried on many home networks yet. If
> it fails, please open an issue and attach `out\gauntlet.log` from both PCs.

Up to 4 players, each on their own PC. Windows and Linux players can play together. No account, and no server of
ours: the PCs talk to each other directly. Every PC runs the game, and only the controller presses travel, so it
needs very little bandwidth.

**Host** (Windows launcher: **PLAY ONLINE**):
1. Pick the number of players and click **Host**.
2. Send your friends the **join code** (`XXXXX-XXXXX`). The **Copy** button puts it on the clipboard.
3. The game starts when everyone is in.

**Join:** paste the host's code (or their IP address) under **Join a game** and click **Join**.

**Code doesn't work?** Many home routers only let a player in after the host has sent to them. The player who can't
get in sees **Your code** in their launcher: they send it to the host, who pastes it under **Let in**. If that fails
too, the host forwards UDP port **27450** to their PC in the router, or everyone uses a free VPN like
[Tailscale](https://tailscale.com) or [ZeroTier](https://www.zerotier.com) and joins with the host's VPN address.
Players on the same network join with the host's local address (shown in the launcher).

**Linux:** `./gauntlet.sh --online` asks with dialogs (needs zenity). Or `./gauntlet.sh --host 2`,
`./gauntlet.sh --join <code>`, and on the host `./gauntlet.sh --letin <code>`. Right click the game in your
applications menu for **Play Online**.

Good to know:
- Everyone needs the **same version** of Project Gauntlet.
- Everyone joins **before** the game starts. Joining a game that is running is not possible yet.
- The host's saves and gameplay settings (60 fps, cheats, item wheel, gore and so on) are used by everyone. Your own
  saves are not touched. Graphics settings stay your own.
- Movies are skipped online. The in-game RECOMP SETTINGS page is closed while playing online.
- The input delay adjusts to the distance between players (about 33 ms on a home network).
- Not on Android yet.

## Settings

Open the launcher and choose **Recomp Settings** (Display, Graphics, Effects, Gameplay, HD Textures, Controls, Cheats, Tools).
The same settings are in the game too: pause, then **Recomp Settings** (or press F1, or click both sticks: L3 + R3),
and use your controller, keyboard or mouse. Most change at once; window and renderer settings (resolution, widescreen, 60 fps, anti-aliasing and
similar) say "next start": after changing one, press Y (**Restart now**) to restart the game with it (save your
character in the Tower first). Everything is saved in `settings.ini` in the game folder. The launcher window can be resized.

| Setting | What it does |
|---|---|
| Resolution / scale | How sharp the picture is |
| Widescreen | Fills 16:9 and wider screens |
| 60 fps | On by default; untick for the original 30 fps |
| Anti-aliasing (MSAA, FXAA) | Smoother edges |
| Upscaling | AMD FSR 1 and NVIDIA Image Scaling (NIS) draw fewer pixels for slower cards; both work on any card. FSR 3 (Windows, any card) and NVIDIA DLSS / DLAA (Windows, NVIDIA RTX cards) give the smoothest edges, in place of MSAA. DLSS uses NVIDIA's own files: the launcher downloads them from NVIDIA (about 36 MB) when you first pick it. Without them, or without an RTX card, FSR 3 is used; elsewhere FSR 3 falls back to FSR 1 |
| Aspect ratio | Auto follows your monitor, also 21:9 and 32:9 ultra wide. Pick 16:9, 16:10, 21:9 or 32:9 for a window of that shape, or to play 16:9 on an ultra wide monitor |
| Camera zoom out | Shows more of the level around you, up to 150%, like a wider field of view. Only in levels |
| Live camera | In a level, hold the left stick down (L3): the right stick moves the picture, LT zooms out, RT zooms in. L3 + both triggers goes back. Keyboard: PageUp / PageDown zoom, numpad 4 6 8 2 move, Home goes back. Off under Recomp Settings > Controls > Live camera on the pad, and off by itself while Controls puts a game button on L3 |
| Quality | Low, Medium, High or Ultra set the settings above, lighting and fog at once. In the launcher, **Auto-detect now** picks one for your graphics card |
| Sharpen, CRT look | Picture filters |
| Lighting | Original, Enhanced, Ray traced or Path traced. See [Lighting](#lighting) |
| Materials | Shiny floors and metal under Enhanced or Ray traced lighting. See [Materials](#materials) |
| Smooth characters | Round shading on heroes and monsters under Enhanced or Ray traced lighting. See [Smooth characters](#smooth-characters) |
| Hero light | A cool light on the edges of heroes and monsters, so they stand out from dark floors: Off, Soft, Normal, Strong. Needs Smooth characters |
| Water reflections | Water, ice water, slime and lava mirror their surroundings under Enhanced or Ray traced lighting. See [Water reflections](#water-reflections) |
| Fog, motion blur, colour mood, brightness, contrast, colour strength | See [Fog, motion blur and colour](#fog-motion-blur-and-colour) |
| Frame generation | Smoother motion on monitors faster than 60 Hz: AMD FSR 3, Recomp, or NVIDIA DLSS Frame Generation (RTX 40 and newer, Windows hardware-accelerated GPU scheduling on; new and still being tested; it works only while the game is the active window and uses NVIDIA's own files, which the launcher downloads). See [Frame generation](#frame-generation) |
| NVIDIA Reflex | Less input delay on NVIDIA cards (GTX 900 and newer) when the card cannot hold 60 fps, for example with path traced lighting. On, or On + Boost. Windows; uses NVIDIA's own files, which the launcher downloads from NVIDIA when you first pick it |
| HDR, HDR paper white, HDR highlights | Brighter highlights on an HDR screen. See [HDR](#hdr) |
| Hit flash | How bright characters flash when hit (Soft, Full, Off) |
| Gore | Blood drops from hits and kills, pools on the floor |
| HD Content | Textures, movies and audio: checks the files, shows green (on and good) or red (why not), and what the last play really showed and played in HD |
| Radar | A small radar in the middle of the HUD bar (off by default) |
| HUD in your colour | Your HUD panel takes your hero's colour |
| HUD style, size, opacity | Gothic corner panels or the Classic bar, and more. See [HUD](#hud) |
| Graphics card, Graphics API | In the game's Recomp Settings > Display: which graphics card draws the game, and Direct3D 11 or Vulkan. Next start |
| Cheats | God mode, max level, max gold, open all Tower gates, all shards and runes, unlock all characters (the eight secret characters on the select screen), normal item timers in boss fights (the game runs them down three times as fast there) |
| Classic inventory | The game's original inventory and shop |
| HD textures | Pick a texture pack folder, or download our HD pack |
| HD movies | Use the HD movies of our pack, when they are in the `movies` folder |
| Controls | Remap controller buttons (keyboard keys in the launcher). Every connected controller is found automatically |

Camera zoom out. Left: Off. Right: 150%.

![Camera zoom off vs 150%](docs/images/camera_zoom.jpg)

![Launcher](docs/images/launcher.jpg)

![Launcher Recomp Settings](docs/images/launcher_settings.jpg)

![Launcher Effects page](docs/images/launcher_effects.jpg)

## Lighting

Four looks, under **Recomp Settings > Effects > Lighting**. In game it changes at once.

| Choice | What you get |
|---|---|
| Original (default) | The Xbox lighting |
| Enhanced | Torches, fire and spells light the rooms, with soft shading in corners and a glow on bright things |
| Ray traced | The same, with real shadows from lights and from the sun |
| Path traced | Ray traced, and the light bounces: lava lights the rock around it, a wall under a lamp lights what stands near it, a coloured floor tints the wall beside it |

Left: Original. Right: Ray traced, both with our HD pack.

![Original lighting vs ray traced lighting in the Tower](docs/images/lighting_tower.jpg)

- **Ray traced** and **Path traced** need Windows and a graphics card with ray tracing (NVIDIA RTX, AMD RX 6000 or
  newer). Other cards, Linux and Android get Enhanced instead.
- **Path traced** is new and a first version: rays of light visit two surfaces, lava is the only surface that shines by
  itself so far, and the change is small in most rooms. On our RTX 4080 SUPER the rays took 2.4 to 3.6 ms a frame in the lava
  world with and without it (one run differs from the next by more than it costs); we have not measured it in watts yet. On a slower card it drops to one surface first.
- On a slower card it lowers its own quality to keep the game smooth.
- Only tested on an RTX 4080 SUPER so far. Tell us how it runs on yours.

### Materials

**Recomp Settings > Effects > Materials** (off by default) works with Enhanced and Ray traced lighting. Every torch, fire
and spell then also puts a highlight on the surfaces it lights, the way real light does on stone, wood and metal: polished
floors get a wet sheen and smooth flat parts shine more than rough ones. Ice should be glossy and metal should reflect the
light in its own colour, but we have not seen either in a picture yet. With ray traced lighting the highlights have shadows too. This is a first version; we have not looked at it on
every level yet. Tell us where it looks wrong.

- How rough a surface is comes from its texture. Whether it is metal cannot be told from the colours (gold trims here are
  grey textures tinted by the level, as torch-lit stone is, and wood has the colour of gold), so metal comes from a list of
  textures. So far only one is in it: the gold chain of the Courtyard gate.
- Costs about 6 W more with Enhanced lighting and 9 W with Ray traced on our RTX 4080 SUPER. Tested with FSR 3 upscaling
  and both kinds of frame generation (AMD FSR 3 and Recomp).
- For modders: a file `pbr_materials.txt` next to the game adds textures, one a line: `<texture hash> <metal 0-1> <smoothness 0-1>`.
  Start the game with `GT_PBRPICK=1` (and `GT_FXLIGHT=0 GT_FXAO=0 GT_FXBLOOM=0`) to draw each texture in a colour of its own,
  take a picture with `GT_SHOT`, then `python tools/pbr_pick.py <log> <picture> x,y` tells the hash of the texture at a point.

### Smooth characters

**Recomp Settings > Effects > Smooth characters** (off by default) works with Enhanced and Ray traced lighting. The game's
heroes and monsters are made of few, flat triangles and the game lights them evenly, so they look flat next to the lit rooms.
With this on, each of them is shaded as a round shape: lighter toward a soft light from the upper left, darker on the side
facing away, and torches and spells light them along their curves and catch their edges. Crystals, barrels and other things
that move get the same. The models themselves stay as they are: outlines are still angular. This is a first version, seen
on two levels only. Tell us where it looks wrong.

- The game sends no surface directions, so we work them out every frame from the triangles it draws: corners that meet at one
  place share a direction, unless the faces meet at a sharp angle.
- Costs about 5 W more on our RTX 4080 SUPER. Tested with ray traced lighting, materials, FSR 3 upscaling and both kinds of
  frame generation.

### Water reflections

**Recomp Settings > Effects > Water reflections** (off by default) works with Enhanced and Ray traced lighting. Water, the ice
realm's sea, slime pools and lava get slow ripples, mirror the banks, posts, bridges and characters at their edge, and glint
where a torch, a crystal or a spell is near. The camera looks down steeply, so a mirror image is only as long as the thing is
tall: expect a rim of reflection along the shore, not a mirrored landscape. This is a first version, seen on three levels
(Swamp, Docks, Gates). Tell us where a floor mirrors that should not.

- The game does not say what is water. We take the big flat surfaces that are see-through, or that play a texture animation.
- The mirror image comes from what is on screen (the reflected ray is followed through the picture's depth). What is off
  screen, and fire and magic effects, are not mirrored yet. Ray traced reflections are the next step.
- Costs about 2 W more on our RTX 4080 SUPER. Tested with ray traced lighting, fog, materials, smooth characters, FSR 3
  upscaling and both kinds of frame generation, and on Linux.
- For modders: a fourth number on a line of `pbr_materials.txt` sets how much that texture mirrors (0 = never, up to 1).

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

## HUD

<a id="hud"></a>

The new HUD is on by default. Each player who has joined gets a panel in a fixed corner: player 1 top left, player 2
top right, player 3 bottom left, player 4 bottom right. The middle of the screen stays free.

![Gothic HUD panel](docs/images/hud_gothic_panel.jpg)

| Part | What it shows |
|---|---|
| Red orb | Your health, as liquid and as a number. Under a quarter it pulses and the skull's eyes glow |
| Small orb (MP) | Turbo: green, yellow from 40%, red when full |
| Top plate | Player number in your colour, your name, level, gold, XP in percent and a gold XP bar |
| Lower plate | Potions and keys. An icon is dim at zero and flashes when the number changes |
| Box at the bottom | Level name, runestones and shards of your group; a boss's health in boss fights |

- **Item wheel:** opens under your panel in the top corners and over it in the bottom corners. Size 80 to 130%
  (Gameplay > Item wheel size). Click the right stick (R3) on an item to make it a favourite: favourites (up to 8,
  gold pin) always come first on the wheel. Amulets show their own names and icons.
- **Settings** (in the game: pause, Recomp Settings > Gameplay): HUD style (Gothic or Classic), HUD size 70 to 130%,
  HUD opacity 50 to 100%, HUD on or off (off: no panels and no centre box; story lines still show), Item wheel
  background (off: only the items, less of the level is covered), Centre box (off: no box at the bottom; it still
  comes back for a boss's health), and what the box shows: the level name on top, and two numbers picked from Runes,
  Shards, Kills (this level), Time (this level, pauses not counted) and Gold. Also Animated liquid, Low health effects.
- **Music:** near a tune that plays in a level (the Tower's realm entrances, the Temple organ) the level music fades
  down, and comes back when you walk away (Audio > Fade music for tunes).
  The launcher's Graphics page has the Gothic HUD checkbox.
- **Shop, character select and menus** do not use the corner panels.
- **Classic style** is a bar along the bottom in your hero's colour. Its art comes with our HD pack (see
  [HD textures](#hd-textures-optional)); without the pack, Classic and the screens above show the game's original HUD.
- New in 0.2.13 and tested with one player so far.

## Achievements

<a id="achievements"></a>

New in 0.2.20. The game has 23 achievements of our own. When you unlock one, a gold pop-up drops in at the top of
the screen with a chime.

![Achievement pop-up](docs/images/achievement_popup.jpg)

| Group | Achievements |
|---|---|
| Levels finished | 1, 10, 25 (with one hero) |
| Hero level | 10, 25, 50, 75, 99 |
| Gold carried | 10,000 and 99,999 |
| Enemies defeated | 100, 1,000, 5,000 (all your play added up) |
| Shards | 1, 4, the eight realm shards, every shard |
| Runestones | 1, 7, all 13 |
| Co-op | a level with 2 heroes, a level with 4 |
| Ending | see the victory ending |

- **The list:** pause, Recomp Settings > Achievements. Press A on a row to see its pop-up again.
- **Heroes you already have** unlock what they have earned the first time you play them in a level.
- **Cheats:** with any cheat on, nothing unlocks until you start the game again.
- **Switches:** Recomp Settings > Gameplay > Achievements (on or off) and Achievement sound (on or off).
- Your achievements are kept in `achievements.ini` next to `settings.ini`. The game's own saves are not changed.

## Frame generation

Puts extra frames between the game's own 60, so motion looks smoother on a fast monitor. Choose it under
**Recomp Settings > Graphics > Frame generation**. It is off by default. There are three kinds:

- **AMD FSR 3** guesses one frame in between from the two pictures and their motion, so 60 fps looks like 120.
- **NVIDIA DLSS Frame Generation** does the same with NVIDIA's own model, and switches NVIDIA Reflex on with it. It
  is new and still being tested. It needs an RTX 40 card or newer, Windows with hardware-accelerated GPU scheduling
  on, and NVIDIA's own files, which the launcher downloads when you pick it (about 36 MB). It starts with the next
  game start, makes frames only while the game is the active window, and uses FSR 3 for upscaling instead of DLSS.
  On other cards the choice is not shown.
- **Recomp** draws the game's own 3D scene again for every refresh of your screen: on a 144 Hz monitor 2 or 3 frames
  between two real ones (144 pictures a second), on 240 Hz 3. Characters, the camera and the level are put where they
  are at that moment, between the two real frames. Edges and the HUD stay sharp; lighting, fog and the HUD come from the
  newer frame, and sparks and smoke move with the camera only. In our test of the frame half way (every second frame
  held back and compared with what was shown in its place) it was closer to the real frame than AMD's: 0.9% different
  against 1.0 to 1.4%.

What you should know:

- For monitors faster than 60 Hz, on Windows. On a monitor of 72 Hz or less Recomp stays off. It is not limited to one
  brand of graphics card, but only an RTX 4080 SUPER was tested so far.
- The game itself still runs at 60 fps. Like all frame generation it adds a little delay to your buttons.
- Recomp works with every lighting setting and fog. With motion blur or FSR 3 upscaling on, AMD's frame generation
  takes its place. Menus and camera cuts show the real frame until the next one.
- Recomp waits for each refresh of the screen the window is on and hands Windows one new picture for it. On our 144 Hz
  test screen it did that for every refresh while playing (none skipped, none thrown away); loading screens are less
  even. Only 144 Hz (and 72 Hz, simulated) was tried so far.
- Cost on an RTX 4080 SUPER, 144 Hz, on our test route: about 40 W with Recomp (30 W without it). With Enhanced
  lighting and fog: about 155 W.
- If it can't start, the game simply runs without it.

## HDR

On a screen with Windows HDR turned on, the brightest colours of a level (fire, braziers, crystals, bright magic, torch-lit
stone) go above white, toward what the screen can show. Everything else keeps about the brightness you know. Choose it under
**Recomp Settings > Graphics > HDR**. It is off by default. Not yet looked at on a real HDR screen by us: tell us how it looks.

- **HDR paper white** is how bright white is. Auto uses the SDR brightness you set in Windows for that screen. Dark parts can look a
  little deeper than with HDR off, because the game's picture is read with a plain 2.2 curve.
- **HDR highlights**: Medium goes half way from white to the screen's peak, Strong all the way, Off keeps everything at white.
- Menus, movies and loading screens stay at paper white; only level frames get brighter highlights. The HUD is part of the picture, so
  its brightest letters (your hero's name, the realm) get brighter too.
- On a screen without Windows HDR it stays off by itself, also when you move the window there.
- Windows only for now. While AMD FSR 3 frame generation shows the picture (chosen, or standing in for Recomp with motion blur or FSR 3
  upscaling on), the picture stays normal. Recomp frame generation and FSR 3 upscaling work with HDR.
- The game itself is drawn as before; HDR is one last step that turns the picture into a 16-bit one for the screen. On our test route
  it cost 0 to 2 W more on an RTX 4080 SUPER.

## What works

**The whole game can be played from start to finish:** all 8 heroes, every realm and boss, the secret levels, the
final boss and the ending.

| | |
|---|---|
| Windows, Linux, Android | Working |
| 4 players on one screen | Working |
| Online play (Windows + Linux together) | Beta |
| Sound, music, movies | Working |
| HD textures, widescreen, 60 fps | Working |
| Ray traced lighting, frame generation (Windows) | Working, new; tested on one graphics card |
| Install, update, uninstall | Working |

Known issues:
- Loading screens are a bit faster at 60 fps. If something runs at the wrong speed, tell us; untick 60 fps to go back.
- The game runs at 60 fps at most, also on 120/144 Hz screens. Frame generation makes it look smoother there.
- With ray tracing and frame generation both on, the Tower can dip to 55 fps for the first seconds.
- Very busy scenes can dip on phones.

## Reporting a bug

Press **F12** in the game at the moment you see the problem. The game saves one file, `bug_<date>_<time>.zip`,
**on your Desktop** and says so on screen. Drag that file into an issue and say in a sentence what went wrong.

Can't find it? The launcher's **BUG REPORTS** button (Windows) shows your newest report in its folder. Where there is
no Desktop folder (Android, some Linux setups) the file is in `out/bugreports` in the game's folder. **LOGS** on the
launcher's front page shows the game's log file.

The file holds:
- `screenshot.png`: the picture on screen.
- `report.txt`: the game version, the level, the exact position of every player, your graphics card and your settings.
- `gauntlet.log`: the game's log of this run.

Your PC user name is replaced by `user` in the texts. Look at the screenshot before you upload it: it shows what was
on screen, with your in-game player name.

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
  `materials.py` sorts the textures into materials with an image model (CLIP) and writes the table of metal and
  smooth textures that the Materials effect uses (`runtime/src/pbr_builtin.h`).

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
- **NVIDIA upscaling:** [NVIDIA Image Scaling](https://github.com/NVIDIAGameWorks/NVIDIAImageScaling) 1.0.3 and the
  [NVIDIA Streamline](https://github.com/NVIDIA-RTX/Streamline) 2.14.16 headers, copyright NVIDIA Corporation, MIT license.
  DLSS, DLSS Frame Generation and Reflex are NVIDIA's own software under NVIDIA's license: they are not part of this project or its packages, the launcher
  downloads them from NVIDIA's Streamline release if you choose one. NVIDIA, RTX, DLSS and Reflex are trademarks of NVIDIA Corporation.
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
- **Our HD pack** (textures and movies) is a free community pack, made by enlarging the game's own art with the tools
  in `tools/hdtex/`. It holds no original game files and does nothing without your own copy of the game.
- **Screenshots** in `docs/images/` were taken with this project running the author's own copy of the game. They're
  only here to show progress.
- **Rights holders:** if you have a concern, please open an issue or contact the maintainer, and it will be handled
  quickly.
