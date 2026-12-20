# Extreme Car Driving Simulator for PS Vita (work in progress)

A loader port of the Android version of *Extreme Car Driving Simulator*
4.17.6 (AxesInMotion, Unity 4.7) to the PS Vita. The game's own ARMv7
libraries (`libunity.so`, `libmono.so`, `libmain.so`) are loaded into
memory with kubridge, and the Android, JNI, EGL/GLES and audio APIs they
expect are reimplemented on top of the Vita's (vitaGL, sceAudioOut, …).

**Status:** early bring-up. The libraries load and relocate; the game does
not start yet.

This repository contains no part of the game. To use it you need your own
copy of the Android APK, version 4.17.6 (versionCode 20070, armeabi-v7a):

```sh
python3 scripts/make_game_data.py <the .apk> game_out
```

checks the APK and writes the files to copy to `ux0:data/ecds/`.

## Building

Builds run in Docker (`docker/Dockerfile`):

```sh
./scripts/build.sh     # -> build/ECDS.vpk
```

## Credits

- `so_util` loader: TheFloW, via the Bladeslinger Vita port by dtwnkhung
- FalsoJNI: Volodymyr Atamanenko
- vitaGL, vitaShaRK: Rinnegatamante
- kubridge: TheFloW, bythos14

See `licenses/README.txt` for the libraries' licences.
