# Reverse-engineering notes: Extreme Car Driving Simulator 4.17.6

Everything here is tied to **com.aim.racing 4.17.6, versionCode 20070,
armeabi-v7a** (APKMirror `com.aim.racing_4.17.6-20070_minAPI16(armeabi-v7a)(nodpi)`,
APK SHA-256 `c51f219368ac82c3d3d9c2eda6651df77ee707249262c179cdc741f8fb024d0a`).
Addresses are **file virtual addresses** of the named library (it links at
0), which is what `ghidra_lib.sh` uses and what the crash log prints as
`libX.so+0x...`.

## The build

| | |
|---|---|
| Engine | Unity **4.7.2f1** (`a7fe7b7f3d1f`), scripting backend **Mono** (JIT) |
| Built | "Build from AXESINMOTION002 On 9/27/2018" (`assets/build_info.txt`) |
| minSdk | 16 (Android 4.1) |
| ABI | armeabi-v7a only, softfp |
| Data | no OBB: everything is in the APK, `assets/bin/Data/` (~119 MB, 536 entries) |

### Libraries (`lib/armeabi-v7a/`)

| file | bytes | SHA-256 | role |
|---|---|---|---|
| `libunity.so` | 11 088 180 | `24707020…0205f` | the Unity player |
| `libmono.so` | 3 873 272 | `e5bcfc77…8edb` | Mono runtime (Unity's 2.x fork) |
| `libmain.so` | 27 108 | `fe070c56…0321e` | NativeLoader JNI glue: `JNI_OnLoad`, dlopens libmono/libunity |
| `libgpg.so`, `libjs.so`, `libadcolony.so` | | | Google Play Games, AdColony: not loaded |

Full hashes are in `scripts/make_game_data.py`. All three are dated
2016-05-25 (Unity's prebuilt player), only the data is from 2018.

`libunity.so` NEEDED: libmono, libmain, libc, libm, libandroid, libdl,
liblog, libGLESv1_CM, libGLESv2, libstdc++, libz, libEGL.
`libmono.so` NEEDED: liblog, libstdc++, libm, libc, libdl.

### Imports (2026-12-20, `scripts/so_imports.py`)

| lib | imports | from earlier libs | still to write |
|---|---|---|---|
| libmono | 259 | 0 | ~245: libc 197, pthread/sem 39, unwinder 7, liblog 2 |
| libmain | 78 | 0 | ~77: Android NDK 40 (ANativeActivity/AInputQueue/ALooper), libc 15, pthread 13 |
| libunity | 589 | ~188 (mono_*) | ~401: GLES/EGL 104, libc 204, pthread 36, NDK 42 (AAsset, ASensor, AConfiguration, AMotionEvent…), unwinder 11 |

## Same shape as Bladeslinger (Unity 3.5.7)

The [Bladeslinger Vita port](https://github.com/dtwnkhung/bladeslinger-vita-port)
(MIT, Vita3K-tested only as of 2026-12-10) loads the same kind of
`libunity.so` + `libmono.so`. `scripts/setup.sh` clones it into
`tools/ref/bladeslinger` (gitignored) for reference.

Shared with ECDS:
- the JNI natives libunity registers on `com/unity3d/player/UnityPlayer`:
  `initJni nativeInit nativeFile nativeInitWWW nativeResize nativeRender
  nativeResume nativePause nativeFocusChanged nativeDone nativeInjectEvent
  nativeSetInputString nativeSoftInputClosed nativeDeviceOrientation
  nativeSetLocation nativeRecreateGfxState nativeVideoFrameCallback …`
  plus `unityAndroidInit` / `unityAndroidPrepareGameLoop`;
- audio through **FMOD** inside libunity, driven from Java by
  `org.fmod.FMODAudioDevice` (`Java_org_fmod_FMODAudioDevice_fmodProcess`
  etc. are exported by libunity): Bladeslinger's `fmod_vita.c` pulls PCM
  with `fmodProcess` into `sceAudioOut`;
- Mono needs RWX memory for its JIT (kubridge `kuKernelMemProtect`, so
  kubridge >= 0.3.1) and a working icache flush.

Different from Bladeslinger:
- **No Linux kuser helpers** in any of the three libraries (no
  `0xffff0fc0`/`0xffff0fa0`/`0xffff0fe0` literals), and **no ARMv6
  CP15DMB** `mcr` in libmono. Bladeslinger had to patch 47 + 14 of those.
- Unity 4 ships a **NativeActivity** path (`libmain.so` imports
  ANativeActivity/AInputQueue/ALooper, libunity imports AInputEvent/
  AMotionEvent/ASensor). Which path 4.7 uses on Android with
  `UnityPlayerNativeActivity` is the first thing to settle (PLAN.md).

## Addresses

### libmono.so

| address | what | notes |
|---|---|---|
| `0x113104` | `mono_arch_flush_icache` (static, unnamed) | `push {r4,r7,fp}` (`0xe92d0890`, same preimage as Bladeslinger's at its `0x117980`), then `svc #0` at `0x113148` with r7 = `0xf0002` (`__ARM_NR_cacheflush`), r0 = start, r1 = end. A raw Linux syscall: on the Vita it must be hooked to `kuKernelFlushCaches(start, end - start)`. |

## Game side (C#)

`assets/bin/Data/Managed/`: Assembly-CSharp (+firstpass), UnityScript,
Boo, Photon3Unity3D (multiplayer), unibill (IAP), GameAnalytics, Vungle,
IFacebook, Mono.Data.Sqlite, poly2tri, SharpZipLib. The game's own code is
in Assembly-CSharp.dll (SHA-256 `949fe6d7…0d5e`); it decompiles with any
.NET decompiler (ILSpy/dnSpy) and needs no native RE.

Interesting classes: `CarController`, `CarMain`, `CarSettings`,
`CarDamage`, `AICar`, `TrafficCar`, `NetworkCarInstantiater`,
`CarPacksShowcase`. Several strings are Spanish ("Destruyendo panel de
carga"). Car names are not plain strings in the assets; whether the
Lamborghini-style car is in this build is still to be checked in game.

## GL

libunity probes extensions it can use: `GL_IMG_texture_compression_pvrtc`,
`GL_EXT_texture_compression_s3tc/dxt1`, `GL_OES_compressed_ETC1_RGB8_texture`,
`GL_OES_depth_texture`, `GL_OES_packed_depth_stencil`,
`GL_EXT_texture_format_BGRA8888`, `GL_EXT_discard_framebuffer`… and
special-cases PowerVR ("GL_EXT_shader_texture_lod extension is buggy on
PowerVR drivers"). The Vita's SGX543 is PowerVR. Which texture format the
game's assets use (Unity Android default: ETC1) is still unchecked.
