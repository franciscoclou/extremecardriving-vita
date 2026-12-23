# Extreme Car Driving Simulator for PS Vita

![Extreme Car Driving Simulator](art/livearea.png)

An unofficial port of *Extreme Car Driving Simulator* 4.17.6 (AxesInMotion, 2018)
to the PlayStation Vita.

![Driving through the city, on a Vita](docs/shots/drive.jpg)

The game's original ARM code runs unmodified on the Vita. This project supplies
what sits underneath it: a loader for the game's three Unity libraries and a
replacement for the Android system they expect. The game itself comes from your
own copy of the APK, and nothing here runs without it.

- Free, checkpoint and traffic modes, with the garage and the workshop.
- Close to 60 fps in free mode, and 52 to 60 fps in traffic.
- Buttons and sticks for driving and for every menu. The touchscreen works too.
- A camera on the right stick, which the Android game doesn't have.
- Everything in the shop is free, and one tile unlocks all the cars.
- Photo mode saves to the Vita's Photos app.
- No ads. Offline only.

| | |
|---|---|
| ![The main menu](docs/shots/menu.jpg) | ![The garage](docs/shots/garage.jpg) |
| ![The view from the cockpit](docs/shots/cockpit.jpg) | ![Traffic mode](docs/shots/traffic.jpg) |

## Controls

| Button | Driving | Menus |
|---|---|---|
| Left stick / D-pad left and right | Steer | Move (all four directions) |
| Right stick | Look around | |
| R / Cross | Gas | Cross selects |
| L / Square | Brake and reverse | |
| Triangle | Handbrake | |
| Circle | Reset the car (in time trials, back to the last checkpoint) | Back |
| D-pad up | Lights | |
| D-pad down | Horn | |
| Select | Next camera | |
| Select (hold) | Show or hide the on-screen buttons (hidden at first) | |
| Start | Pause | Continue |

The CONTROLS tile in the main menu and the pause menu shows the same list:

![The controls page](docs/shots/controls.jpg)

The pause menu also has the game's own choice of steering: arrows, wheel or tilt.
The left stick works in all three, and tilt uses the Vita's motion sensor.

The on-screen driving buttons start hidden. To drive by touch, hold Select to show
them. The game remembers your choice.

### The camera

![Looking at the car from the side with the right stick](docs/shots/look.jpg)

The right stick turns the view around the car. About a second after you let go,
it swings back behind the car. If the car is standing still, the view stays where
you left it until you drive off. In the other cameras, such as the cockpit, the
stick looks around from where the camera is.

## Installing

You'll need:

- A Vita with HENkaku or Ensō, and [VitaShell](https://github.com/TheOfficialFloW/VitaShell).
- About 200 MB free on `ux0:`.
- The Android APK of Extreme Car Driving Simulator **4.17.6** (`com.aim.racing`,
  versionCode 20070, armeabi-v7a). No other version will work, because the port
  patches fixed addresses in the game's code. This project doesn't link to APKs,
  so you'll have to supply it.
- A PC with [Python 3](https://www.python.org/downloads/) and about 150 MB of free
  space, to prepare the game data.

### 1. Set up the Vita

These only need doing once.

1. Download `kubridge.skprx`, **v0.3.1 or newer**, from the
   [kubridge releases](https://github.com/bythos14/kubridge/releases) and copy it
   to `ur0:tai/`.
2. Add it under `*KERNEL` in your taiHEN config, then reboot. That's
   `ur0:tai/config.txt`, unless you have a `ux0:tai/config.txt`, which is used
   instead.
   ```
   *KERNEL
   ur0:tai/kubridge.skprx
   ```
3. Install and run [ShaRKBR33D](https://github.com/Rinnegatamante/ShaRKBR33D). It
   extracts `ur0:data/libshacccg.suprx`, the shader compiler the game needs.

### 2. Install the VPK

Get `ECDS.vpk` from the [Releases](../../releases) page, copy it to the Vita and
install it with VitaShell. Install the whole VPK, even when updating: replacing
only `eboot.bin` can leave the game without the memory it needs.

### 3. Prepare the game data

Get `make_game_data.py` from the [Releases](../../releases) page (it's also in
[scripts/](scripts/make_game_data.py)). Run it with your APK and the name of the
folder to make:

```sh
python make_game_data.py path/to/your.apk ecds
```

Some systems call it `python3` instead. It checks that the APK is the right
version and writes the files the Vita needs. Nothing is downloaded.

### 4. Copy it to the Vita

Copy the `ecds` folder to `ux0:data/`, over USB or FTP with VitaShell. You should
end up with `ux0:data/ecds/game.obb` and the `lib`, `assets` and `files` folders
beside it.

Then start the game from the LiveArea. **The first start takes two to three
minutes** on the LOADING screen, because the game's shaders are compiled then. The
bar can stand still for up to 30 seconds at a time, so leave it running. The shaders are kept on
the memory card, and later starts reach the menu in about 15 seconds.

## If it doesn't start

The game explains most setup problems on screen:

| Message | Fix |
|---|---|
| `libshacccg.suprx is missing` | Run ShaRKBR33D (step 1.3) |
| `kubridge.skprx is not loaded` | Check the taiHEN config and reboot (step 1.2) |
| `kubridge v0.3.1 or newer is needed` | Update kubridge (step 1.1) |
| `game.obb is missing`, or one of the `.so` files | Copy the game data to the right folder (step 4) |
| `does not match version 4.17.6` | Run `make_game_data.py` again on the right APK (step 3) |
| `Could not reserve the ... MB game heap` | Reinstall the full VPK (step 2) |

For anything else, open an issue and attach `ux0:data/ecds/debug.log`. The log is
rewritten on every launch, so copy it before starting the game again. If the game
crashed, include the newest `ux0:data/psp2core-*.psp2dmp` as well.

Your save is in `ux0:data/ecds/files/prefs/`. Copy that folder if you want a
backup. Reinstalling the VPK doesn't touch it.

## What's different from Android

- **Shop:** there's no store to pay through, so every item costs nothing and is
  yours straight away.
- **Cars:** UNLOCK ALL CARS in the main menu unlocks every car. The tile then turns
  into LOCK CARS AGAIN, which locks only the ones it unlocked. You can also ignore
  it and earn the cars by playing.
- **Rewards:** the daily and hourly rewards go by the Vita's clock. The present that
  announces them is in the menus only, not on the screen while you drive.
- **Menu tiles:** RATE US and LEADERBOARDS became the CONTROLS page. MORE GAMES and
  the banner in the pause menu link to my GitHub page.
- **Photo mode:** SUBMIT saves the picture to the Vita instead of posting it to
  Facebook.

Anything that needs a server doesn't work, such as video ads. The
release build doesn't use the network at all.

Nobody has tried it on a PlayStation TV yet.

## Legal

**This repository and its releases contain no APK, no game code and no game data.**
You have to own the game and supply it yourself.

Two things here do come from the game's artwork:

- `sce_sys/icon0.png`: the game's icon, which is in the VPK because the LiveArea
  needs one.
- `docs/shots/`: screenshots of the game running on a Vita. They're only in this
  repository.

This project isn't affiliated with, endorsed by, or connected to AxesInMotion.
*Extreme Car Driving Simulator* and its artwork and code belong to AxesInMotion. If
you represent AxesInMotion and have a concern about this project, please open an
issue.

## Building

Docker is the only requirement, because the toolchain runs inside it. The first
build also builds the image, which takes a while.

```sh
./scripts/build.sh          # -> build/ECDS.vpk
./scripts/build.sh clean    # from scratch
./scripts/build.sh verbose  # with per-frame logging
./scripts/build.sh release  # the public build -> build-release/ECDS.vpk
```

A normal build also sends its log over UDP to your network, on port 18194. Set
`PC_IP` in `scripts/env.local.sh` (copy it from `env.local.sh.example`) to send it
to one PC as well as broadcasting it. A release build skips the network and writes
only `ux0:data/ecds/debug.log`.

`ecds` in the build folder is the unstripped ELF. Keep the one that matches your
build, because crash dumps can't be read without it.

To test on a device, unzip your APK into `apk/` and run `./scripts/prepare_game.sh`.
It fills `game_out/` using `make_game_data.py`, and the contents of that folder go
to `ux0:data/ecds/`. `./scripts/package_release.sh v1.0` makes the files for a
release in `release/`.

The port's own C# code in `mod/` is committed already compiled. If you change it,
run `./scripts/build_mod.sh`, which needs the unzipped APK in `apk/`, before
building.

### How it works

The game is made with Unity 4.7.2, so its logic is C# that Unity's Mono runtime
compiles to ARM code while it runs. The port loads `libmono.so`, `libmain.so` and
`libunity.so` from the APK and gives them what Android would.

- `src/loader/` loads the libraries with kubridge and fills in their imports.
- `src/android/` stands in for Android's C library, threads, input and sensors, and
  for EGL and OpenGL ES 2, on top of vitaGL. It also keeps Mono's garbage collector
  working on the Vita.
- `src/jni/` plays the Java side: the Unity activity, saved settings and the shop.
- `src/game/` has the driving controls, the changes made to the game's C# in memory
  and the faster culling.
- `mod/` is C# that runs inside the game: menu navigation, the CONTROLS page, the
  right-stick camera, and the faster traffic and car repair.
- `src/platform/` holds the Vita-specific code (audio, graphics setup, logging).

[docs/RE_NOTES.md](docs/RE_NOTES.md) records the addresses and game behaviour found
so far, all for this one build.

This is the third game ported this way, after
[Shadow Fight 2](https://github.com/franciscoclou/shadowfight2-vita) and
[Vector](https://github.com/franciscoclou/vector-vita), and the first one made with
Unity.

## Credits

- [AxesInMotion](https://www.axesinmotion.com/), for the original game.
- [dtwnkhung](https://github.com/dtwnkhung/bladeslinger-vita-port), for the
  Bladeslinger Vita port. The loader and much of the Android layer started from it.
- [TheOfficialFloW](https://github.com/TheOfficialFloW), for kubridge, VitaShell,
  `so_util` and the `.so` loader approach this port follows.
- [Rinnegatamante](https://github.com/Rinnegatamante), for vitaGL, vitaShaRK,
  ShaRKBR33D and math-neon.
- [bythos14](https://github.com/bythos14), for the kubridge version used here and
  SceShaccCgExt.
- Volodymyr Atamanenko, for [FalsoJNI](https://github.com/v-atamanenko/FalsoJNI).
- [VitaSDK](https://vitasdk.org/), the toolchain.

## Licence

The port's source code is [MIT licensed](LICENSE). That covers this project only,
not *Extreme Car Driving Simulator* or anything extracted from it.

The VPK also contains this code, under its own licences. The licence texts are in
[licenses/](licenses/) and [third_party/](third_party/), and the VPK installs a copy
of them with the game.

| Library | Licence |
|---|---|
| [vitaGL](https://github.com/Rinnegatamante/vitaGL) | LGPL-3.0 |
| [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) | LGPL-3.0 |
| [SceShaccCgExt](https://github.com/bythos14/SceShaccCgExt) | LGPL-2.1 |
| [math-neon](https://github.com/Rinnegatamante/math-neon) | MIT |
| [so_util and the Android layer, from the Bladeslinger port](https://github.com/dtwnkhung/bladeslinger-vita-port) | MIT |
| [FalsoJNI](https://github.com/v-atamanenko/FalsoJNI) | MIT |
| [zlib](https://zlib.net/) | zlib |

To use a modified copy of an LGPL library, change it in
[docker/Dockerfile](docker/Dockerfile), which pins the exact vitaGL and vitaShaRK
commits, and rebuild.
