# Super Mario 64 DS in VR on the Steam Frame

Play [Tango's PC port of Super Mario 64 DS](https://tangos.dev/port) inside the Steam Frame, with the levels all around you. It runs on the headset
itself: no PC and no streaming.

This is an early version. It has been tested on a real headset, but by scripts: hardly anyone has worn it while playing. Please report what feels wrong.

**Nothing of the game is in here.** You need your own cartridge dump (European version, `.nds`). The installer does the rest:

1. It fetches Tango's official PC release from tangos.dev and checks its checksum.
2. The headset translates the **game** in it, `walk_window.exe`, from a Windows program into one for its own ARM processor. The VR drawing is built in.
3. Tango's launcher is not translated. It runs on the headset as it is, with small stand-ins for the parts of Windows it asks for, and starts the VR game.

This is not a project of Tango's or Nintendo's. Please report problems with the VR version here and not to Tango.

## What works

- Every level in 3D around you, cutscenes on a big screen with depth, menus and minigames on a screen in front of you
- Everything the PC version has: its launcher with settings and mods, co-op, VS and Adventure Online together with PC players, voice and text chat,
  photo mode, save states, speedrun timer, HD textures, and what you are playing on your Discord profile (off in the launcher: Discord Rich Presence)
- 120 pictures a second
- Uses the headset's eye tracking: the picture is sharpest where you look, sharper than the display itself can show, and less sharp towards the edges.
  In busy places the edges get coarser instead of the picture stuttering. The headset does this itself; the game never gets to see where you look
- The controllers shake with ground pounds, hard landings, big enemies and blows
- Views: with the game's camera, as a small level on a table in your own room, or out of Mario's eyes

## Install

1. In desktop mode on the headset, download `SM64DS-VR-aarch64.AppImage` from the [releases](https://github.com/mitch030504/sm64ds-frame-vr/releases).
2. Right-click it, Properties, Permissions, and allow it to be executed. Then open it.
3. Say where your `.nds` file is. It then installs everything in `~/sm64ds-vr`: 800 MB, and about five minutes plus the download from tangos.dev (100 MB).
4. Let it put the game in your Steam library, and start it there: **SM64DS_PORT_VR**, or **Super Mario 64 DS VR** if developer mode is off.

After that the AppImage opens Tango's launcher straight away, as `SM64DSLauncher.exe` does on a PC. A newer AppImage brings the newer VR part; saves and
settings stay. In the launcher's settings, "make shortcuts" puts it in the menu and on the desktop, and lets it open mods (`.tang` files).

<details><summary>Without the AppImage, in a terminal or over SSH</summary>

```
curl -L https://github.com/mitch030504/sm64ds-frame-vr/archive/refs/tags/v0.3.0.tar.gz | tar xz
cd sm64ds-frame-vr-0.3.0
port/x86/launcher/install.sh ~/Downloads/your-game.nds
~/sm64ds-vr/src/port/x86/launcher/add-to-steam.sh
```

`port/x86/launcher/make-appimage.sh OUT.AppImage` makes the AppImage from this repository.
</details>

On the first start the launcher asks if it may send reports to Tango. Please choose **Don't send**: a fault in this version is most likely ours.

The launcher also fetches updates of the game. The headset then translates the new game (about four minutes). An update of Tango's can break the
VR part until this repository has been adapted to it. To update the VR part, open the AppImage of a newer version.

To remove it, run `~/sm64ds-vr/src/port/x86/launcher/add-to-menu.sh remove` if you made shortcuts, then delete `~/sm64ds-vr` and the entry in Steam. Your saves are in `~/sm64ds-vr/kit/save`.

## Meta Quest 3 and 3S: not tried on one yet

There is an app for the Quest too, `SM64DS-VR-quest.apk` in the [releases](https://github.com/mitch030504/sm64ds-frame-vr/releases). **Nobody has run it on a
real Quest.** It was made and tested in the Android that is built into the Steam Frame, set to behave like a Quest where that is possible. It may not start,
or run too slowly. If you have a Quest 3, please say in an [issue](https://github.com/mitch030504/sm64ds-frame-vr/issues) what happens, with the `.log` files from the folder below.

It is the same game with the same launcher, online play and mods, and it also makes everything on the headset itself.

1. Switch on [developer mode](https://developers.meta.com/vr/documentation/android-apps/enable-developer-mode/) and connect the headset to a computer.
2. Install the app with SideQuest, or with `adb install SM64DS-VR-quest.apk`.
3. Start it once: it is under "Unknown sources". It fetches Tango's release (100 MB) and then says that it wants your `.nds` file.
4. Copy the file to the headset's folder `Android/data/io.github.mitch030504.sm64dsvr/files`, or use
   `adb push YOUR.nds /sdcard/Android/data/io.github.mitch030504.sm64dsvr/files/`. The app sees it by itself.
5. Wait while it makes the game: about eight minutes, once, and again after an update of the game. Keep the headset awake. It needs 1.5 GB of room.

Reports (F6) end up in that folder too. For your own mods: copy the file there, press "Add a mod file" and go to `home`, then `from the PC`. There is no eye tracking on these headsets, so the picture is always sharpest in
the middle. It cannot be in Meta's store: the store asks for an Android level at which an app may not run programs it made itself. Removing the app removes your saves with it.
It does not run in Venture, which cannot start other programs for an app. On a Steam Frame use the AppImage.

## Controls

**Menus, the launcher and flat screens** are worked by pointing. A beam comes out of your hand; the other hand takes over when you pull its trigger.

**In a level** the buttons are those of a gamepad: left stick walks, right stick turns the camera, A jumps, B attacks. The launcher's Controls page changes them:
click a button there, point away from the screen and press the new one.

| | |
|---|---|
| Trigger | clicks where the hand points: the launcher, the pause menu, minigames, the keyboard |
| Right stick up/down | scrolls where the hand points |
| Left grip | shows and hides the keyboard: typing in the launcher, chat, photo mode, map, save states, party and more |
| Right grip | touches the screen in a level, where the trigger belongs to the game |
| Hold View | looks straight ahead again, at the right height |
| Hold View + right stick up/down | sets the height |

The bottom row of the keyboard changes how a level looks:

- **View**: game (the game's camera), table (small, in your room) or Mario (out of his eyes)
- **Turn**: smooth, or in steps of 30 or 45 degrees
- **Edges**: clear, or darker while things move fast. Helps if VR makes you ill
- **World**: how large everything is

The launcher stands on a screen of its own in the headset. A real keyboard and mouse work there too. Links, and the page to sign in, open in
the Frame's own browser with its own keyboard; close it to be back in the launcher. For a window as on a PC instead, set the launch options
of the Steam entry to `SM64DS_VR_FLAT=1 %command%`.

## Known limits

- Not tried yet: voice chat with the headset's own microphone. Signing in was tried with a made-up account server, not with a real Tango account
- The launcher's **Render scale** counts for the flat 2D parts only, and in VR nothing above 4 is used, because more only costs pictures
- In very full places the roundest shapes far away are drawn with fewer triangles for a moment, to stay at 120 pictures a second
- When a level closes, a few pictures are shown twice
- F6 (**Report** on the keyboard in the headset) saves its report in `~/sm64ds-vr/reports` and does not send it to Tango. Add the file to an
  [issue](https://github.com/mitch030504/sm64ds-frame-vr/issues) here if you like
- Mods that are Windows programs are translated too. The six tried so far load and run; one made for another version of the game does not, just as on Windows

## How it works

This is a fork of [tangosdev/sm64ds-pc-port](https://github.com/tangosdev/sm64ds-pc-port). The VR version is in `port/x86` and `port/wasm`; everything else
is Tango's source, unchanged ([its README](README-PC.md)). The VR version does not build from that source, because the public source has no online play or
launcher. It starts from the finished PC release instead.

`port/x86/x86c.py` turns the machine code of `walk_window.exe` into C, function by function, and clang makes an ARM64 program of that on the headset.
`win*.c` answers the Windows functions it calls. `hooks.txt` names the few functions that are replaced to get the 3D scene, and `vr_game.c` and
`port/wasm/host_frame/` draw that scene for both eyes with Vulkan and OpenXR. `port/x86/launcher/` runs Tango's launcher, a .NET program, on ARM Linux.

Tests: `port/x86/difftest.py` compares the translation with the original machine code in an emulator. `port/wasm/host_frame/vr_test.c`,
`bleed.h`, `keys.c` and `port/x86/clip.c` have small tests of their own; the first line of each says how to run them.

## Credits and licence

MIT, see [LICENSE](LICENSE). The game's port is by [Tango](https://github.com/tangosdev/sm64ds-pc-port) and everyone in its credits. Parts of the Linux
host come from [h2ug's PS3 version](https://github.com/h2ug/sm64ds-ps3). [stb_image](https://github.com/nothings/stb) is by Sean Barrett (public domain
or MIT), the [OpenXR headers](https://github.com/KhronosGroup/OpenXR-SDK) are by the Khronos Group (Apache 2.0 or MIT). Written with Claude, Anthropic's
coding assistant. What the Quest app brings along, and its licences, is listed in `assets/LICENSES.txt` inside it; `port/x86/quest/build/all.sh` makes it.

Super Mario 64 DS belongs to Nintendo. This project is not connected with Nintendo.
