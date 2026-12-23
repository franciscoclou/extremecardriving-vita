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

Boehm GC (libmono's `libgc`, thread stop-the-world over signals 30/24,
which the Vita does not have; `src/android/mono_gc_vita.c` replaces it
cooperatively, as Bladeslinger does):

| address | what | notes |
|---|---|---|
| `0x2d4904` | `GC_suspend_handler(sig)` | checks `sig == 30` (SIGPWR), saves sp in the GC_thread, `sem_post(&GC_suspend_ack_sem)`, loops in `sigsuspend` until the thread's signal field is 24 (restart), posts again. |
| `0x2d3f74` | thread-start helper | registers a GC_thread and posts the creator's semaphore. |
| `0x2d34c8` | `GC_lookup_thread` (exported) | |
| `0x3adc04` | GOT base (as `GC_suspend_handler` computes it) | |
| `0x3adbd0` | GOT slot → `GC_suspend_ack_sem` at `.bss 0x3d204c` | R_ARM_RELATIVE |
| `0x3adbc8` | GOT slot → `GC_stop_count` at `.bss 0x3d2040` | R_ARM_RELATIVE |

GC_thread fields used (same as Bladeslinger's build): `+0x0c` signal
(24 = restart), `+0x10` last_stop_count, `+0x14` saved stack pointer.

## The bionic layer (2026-12-20)

`src/android/` is Bladeslinger's `reimpl/bionic_*.c`, `mono_gc_vita.c`
and `dynlib.c` (MIT), adapted: paths (`com.aim.racing`, `ux0:data/ecds/`),
the libmono addresses above, the GL table and every `vglGetProcAddress`
fallback removed, plus `libc_extra.c` for the 30-odd imports ECDS needs
that Bladeslinger's libs did not. ABI checked by compiling `sizeof`s in
the vitasdk image: `wchar_t`, `wint_t`, `wctype_t`, `time_t` (4),
`timespec`, `timeval` (8) match bionic; `mbstate_t` (newlib 8, bionic 4),
`struct stat` (newlib 40) and `dirent` do not and are converted.

After it, `so_imports.py`: libmono 0 missing; libmain 40 and libunity 42
Android NDK (input queue, looper, sensors, native window), libunity 104
GL/EGL.

### First Vita run (2026-12-20, real PS Vita, fw 3.65, kubridge 0.3.1_hotfix)

From `ux0:data/ecds/debug.log` (times in ms since boot):

- free at boot: user 162 MB, cdram 112 MB, phycont 26 MB (192 MB newlib heap already taken)
- Mono RWX arena: 48 MB tier allocated and made RWX at 0x8db00000
- libmono 3.9 MB @ 0x90c10000, 0 unresolved; patch at +0x113104 applied;
  GC GOT check passed (ack_sem = base+0x3d204c, stop_count = base+0x3d2040)
- libmain 32 KB, 40 unresolved (NDK); libunity 12 MB @ 0x91110000, 144 unresolved
- user memory left after loading: 92 MB
- all constructors (1 + 1 + 237) ran without a fault, in 3 ms
- whole boot to the dialog: 2.2 s, most of it reading libunity (0.9 s)

### Mono on the Vita (2026-12-21, real hardware, `src/mono_smoke.c`)

- `mono_set_dirs` / `mono_set_assemblies_path` must get a path **without
  a colon**: Mono splits MONO_PATH at `:` ("'ux0' in MONO_PATH doesn't
  exist"). `/assets/bin/Data/Managed` works (bionic_io maps a leading `/`
  to `ux0:data/ecds/`).
- Boehm exits with "Mono requires /proc to be mounted." unless
  `/proc/self/stat` exists (it reads the main stack base, field 28):
  `bionic_io_write_proc_self` must run before `mono_jit_init_version`.
- With both: `mono_jit_init_version("ecds", "v2.0.50727")` 1.98 s (most
  of it mscorlib), JIT of `String.Concat` and the call +50 ms,
  Assembly-CSharp + UnityEngine open and `CarController` found +300 ms, a
  full `mono_gc_collect` +31 ms. `mono_gc_max_generation()` is 0 (Boehm).
  The collect stops one other Mono thread by `tkill(sig 30)` and restarts
  it with 24, both handled by mono_gc_vita.c's cooperative path. ~1 MB of
  user memory used. Mono probes `<assembly>.dll.so` (AOT images) through
  dlopen; there are none, everything is JIT-compiled.
- `MONO_DEBUG=explicit-null-checks` is set through bionic_getenv (no
  SIGSEGV-based null checks on the Vita).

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

## Unity 4.7 JNI (libunity, 4.17.6)

Unity 4.7 has none of Unity 3.5's `nativeInit` / `unityAndroidInit` /
`unityAndroidPrepareGameLoop`. The UnityPlayer natives libunity registers
(JNINativeMethod tables in .data from 0xa64ae8; addresses are file VAs):

| native | signature | address |
|---|---|---|
| initJni | (Landroid/content/Context;)V | 0x3df128 |
| nativeFile | (Ljava/lang/String;)V | 0x3e0b18 |
| nativeSetDefaultDisplay | (I)V | 0x3defc8 |
| nativeInitWWW | (Ljava/lang/Class;)V | 0x3e0a3c |
| nativeRecreateGfxState | (Landroid/view/Surface;)V | 0x3df714 |
| nativeResize | (IIII)V | 0x3df268 |
| nativeRender | ()Z | 0x3df824 |
| nativePause | ()Z | 0x3df470 |
| nativeResume | ()V | 0x3df554 |
| nativeFocusChanged | (Z)V | 0x3df62c |
| nativeInjectEvent | (Landroid/view/InputEvent;)Z | 0x3dfa78 |
| nativeDone | ()V | 0x3df394 |
| UnitySendMessage | (export) | 0x3e0ce0 |

FMOD's natives (`fmodProcess (Ljava/nio/ByteBuffer;)I` 0x5e7d88,
`fmodInitJni` 0x5e8158, ...) are in the same tables. Every native wraps
its body in a per-thread setjmp (FUN_003df0a4 returns the thread's
state); a crash inside one is reported by Unity's own signal handler.

- **initJni** (0x3df128): GetJavaVM, then FUN_003d429c(vm, this, context).
- **nativeFile** (0x3e0b18): `stat(path)`; a directory is `chdir()`ed
  into, a regular file is opened as the APK zip (FUN_003ce994, which reads
  its central directory: "apkAddCentralDirectory"). Anything else throws.
  We pass "/" (= ux0:data/ecds/, with assets/ unpacked): the APK deflates
  every assets/bin/Data entry, which Unity would inflate whole into RAM.
- **Player init** (FUN_003d2fe0, runs later on the render thread): builds
  "assets/bin/" + "Data" (+ "/Managed"), `mono_register_machine_config`,
  starts Mono with those paths and `exit(1)`s on failure.
- Streaming assets path (FUN_00326430): "jar:file://" + apk path + "!/assets".

### Java start-up order (classes.dex, scripts/dex_calls.py)

The launcher is `com.unity3d.player.UnityPlayerNativeActivity` (a
NativeActivity; `FBUnityPlayerNativeActivity` extends it). onCreate:
requestWindowFeature, NativeActivity.onCreate (loads libmain: its
`ANativeActivity_onCreate` dlsyms libunity entry points and starts an
input thread on the AInputQueue), getWindow().takeSurface(null), then
`new UnityPlayer(this)`:

1. reads `assets/bin/Data/settings.xml` into a Bundle (Java only)
2. `nativeFile(getPackageCodePath())`
3. creates the SurfaceView, `initJni(context)`, `nativeInitWWW(WWW.class)`
4. sensor/window services, `nativeSetDefaultDisplay(displayId)`
5. starts thread "UnityMain" (UnityPlayer$b.run): loops
   executeGLThreadJobs + nativeRender.

Surface callbacks: surfaceCreated -> nativeRecreateGfxState(surface);
surfaceChanged -> nativeResize(w, h, w, h); resume -> nativeResume;
focus -> nativeFocusChanged; pause -> nativePause.

libmain's own JNI_OnLoad (0x3298) registers 2 natives on one class.

### What libunity asks of Java

From the signature strings: Unity 4.7 keeps **PlayerPrefs in
SharedPreferences** (getSharedPreferences, getInt/getFloat/getString/
contains, edit/putInt/putFloat/putString/remove/apply/commit), reads
Build/Build$VERSION fields, DisplayMetrics (getMetrics + fields),
Settings$Secure ANDROID_ID, TelephonyManager.getDeviceId, Locale,
PowerManager wake locks, Vibrator, KeyCharacterMap, InputDevice/
MotionRange, MimeTypeMap, and on UnityPlayer: getSplashMode,
executeGLThreadJobs, triggerResizeCall, kill, show/hideSoftInput,
setSoftInputStr, getInternetReachability, showVideoPlayer,
start/stopActivityIndicator, restartFMODAudioDevice. src/jni/unity_jni.c
implements these; anything else is logged as "(missing)".

FalsoJNI's own Call*MethodA hands its handlers a va_list built from a
dead stack frame (`_AtoV`), and matches methods by name only, so
unity_jni.c replaces its method/field/object layer entirely.

### First JNI start-up on the Vita (2026-12-21, milestone 3)

libmain JNI_OnLoad -> 0x10006 (registers `com/unity3d/player/NativeLoader`,
2 natives); libunity JNI_OnLoad -> 0x10006 in 150 ms (UnityPlayer 25,
org/fmod/FMODAudioDevice 6, ReflectionHelper 2 natives); nativeInitWWW
registers com/unity3d/player/WWW's 5 natives. initJni reads
UnityPlayer.currentActivity, calls getPackageName,
ApplicationErrorReport.getErrorReportReceiver, takes a FULL_WAKE_LOCK,
checks a permission, opens SharedPreferences named after the package
(MODE_PRIVATE) and calls edit(), then looks up (without calling) the
UnityPlayer methods listed in PLAN.md milestone 3. nativeFile("/")
stat()s the data root as a directory and returns without a throw. No
fault anywhere; 0.19 s for the whole sequence.

## First nativeRender on the Vita (2026-12-21, milestone 4)

### Unity overrides Mono's file I/O with an APK-only reader

libunity FUN_003e2ed8 calls `mono_file_map_override` with its own
callbacks: open 0x3e2dd0 (-> FUN_003ced78, which only searches the APK
zip through FUN_003cee7c), size 0x3e2ddc, fd 0x3e2e04, close 0x3e2e08,
map 0x3e2e18, unmap 0x3e2eac. With `nativeFile("/")` (unpacked data, no
zip) Mono then finds nothing and Unity exits: "mscorlib.dll was not found
... /assets/bin/Data/Managed/mono/2.0/mscorlib.dll". Mono never calls
open/stat for it, so path remapping cannot help. Fix (9de928f): the
import resolves to a logging no-op, Mono keeps its own file I/O through
bionic_io, whose Managed rule maps `Managed/mono/2.0/x.dll` to
`Managed/x.dll`.

### glBindAttribLocation before glAttachShader

FUN_00395d20 (attribute-binding loop, call at libunity+0x395e3c) binds
attribute locations on a program with no shaders attached yet. vitaGL
dereferences the program's vertex shader there and faults (r0=0,
far=7). Same as Bladeslinger's Unity 3.5. Fix (be7f864): gles.c records
the binds per program and applies them in glLinkProgram.

### What Unity does with EGL/GL

- vitaGL init 1.9 s; GL_RENDERER reports "SGX543MP4+".
- `eglChooseConfig` with every attribute 0; Unity picks config 2 of our
  4 (RGB888 without alpha, D24S8) and calls
  `ANativeWindow_setBuffersGeometry(win, 0, 0, 2)`.
- It probes many `eglGetProcAddress` names that we answer NULL (timer
  queries, debug markers, glMapBufferRange, program binary) and falls
  back without complaint.
- Missing Java seen during player init: PackageManager.GET_META_DATA,
  PackageItemInfo.metaData, Bundle.getString (defaults used).

### The "data abort ~2 s after eglMakeCurrent" was Unity's OOM report (solved)

`pc=0x810cc6a4 lr=0x810d0c21 far=0x10` looked like `.rodata`, but the
**eboot does not always load at its link address**: that run it sat
0x24000 higher (the patch log's runtime address of bs_mono_flush_icache
gave it away), so pc was newlib's `strlen` called from `_svfprintf_r`.
The handler now logs `eboot+off` from the module's real base.

- libunity FUN_000b8264 is Unity's `Format(fmt, ...) -> std::string`
  (vsnprintf through FUN_0031fec8, 0x2800-byte buffer).
- FUN_000b7968 prints the allocator failure, "Trying to allocate: %zuB
  with %d alignment. MemoryLabel: %s" (string at 0x971638).
- **vitasdk's newlib has no C99 length modifiers**: `_svfprintf_r`'s
  switch (`tbh` on ch-32, max 88) stops at 'x', so `%zu` consumes
  nothing and the alignment (16) landed in `%s`: far=0x10.
  `src/android/bionic_printf.c` rewrites z/t (dropped) and j ("ll") for
  every printf/scanf import and `__android_log_vprint`.
- The failed allocation: `memalign(16, 0xE2001AA3)`, label "Shader",
  from FUN_00390f9c (allocator FUN_000b5d44, line 0x28). It sizes a
  per-program table as `(max uniform location + 1) * 16`, the max taken
  over the uniform records filled after link (FUN_00394200 -> FUN_003947ac).
  vitaGL (non-`SAFE_UNIFORMS` build) returns `-(address of its uniform
  record)` as the location, ~0x0E2001A8. With `SAFE_UNIFORMS` it packs
  the program index into bits 12-21, still large. `gles.c` hands Unity
  per-program indices 0..n-1 and maps them back in every glUniform*.

### Unity reads its data only through its APK/OBB zip layer

With both fixes the first nativeRender completes (4.6 s on the Vita:
Mono, all assemblies, GL setup, sensor/input queries), and frame 1
crashed at libunity+0x3d3d50 on a NULL file object:

- FUN_003d39b4 (first level load, called from FUN_003df824 under a
  setjmp) decodes an XOR-obfuscated name (27 bytes at 0xa26f36, rolling
  XOR from 0x61; first byte as is) = `assets/bin/Data/splash.png`, then
  opens it with **FUN_003ced78**, which only searches registered zip
  archives (FUN_003cee7c: the path is matched against each archive's
  prefix; nativeFile registers the APK/OBB through FUN_003ce994).
  The object it returns has vtable +0x14 seek, +0xc read.
- `nativeFile` on a directory registers no archive, so nothing under
  assets/ can be read that way. The 536 hash-named files in bin/Data are
  read the same way.
- Fix: `make_game_data.py` writes `game.obb`, the APK's assets/ as a
  STORED zip with every entry's data 16-byte aligned (zipalign-style
  0xd935 extra field), and `nativeFile("/game.obb")`. bionic_io (from
  Bladeslinger, whose data was an OBB) serves `.obb` opens as virtual fds
  over one backing file. Mono still reads the loose Managed/ files
  (mono_file_map_override stays ignored).

### Unity's screen size waits for Java (triggerResizeCall, setScreenSize)

At the end of frame 0 Unity calls `UnityPlayer.triggerResizeCall()`, and
later `setScreenSize(-1, -1, low=1)`. On Android both end in
surfaceChanged -> `nativeResize`; until that arrives Unity renders at
0x0, then 128x128 (`glViewport(0,0,128,128)`). The fake Java marks a
resize pending and the render loop calls `nativeResize(960,544,960,544)`
before the next frame (Unity then recreates its EGL surface).

### Boehm and exited threads (libmono)

`GC_suspend_all` (0x2d4d34) walks `GC_threads[128]` (.bss 0x3d18bc, GOT
slot 0x3adbb0) and tkills each thread's kernel tid with signal 30; ESRCH
only skips it. `GC_push_all_stacks` (0x2d4ad4) then scans
[stack_ptr, stack_end) of every thread whose FINISHED flag is clear.
GC_thread layout: +0 next, +4 pthread id, +8 kernel tid, +0x10
last_stop_count, +0x14 stack_ptr, +0x18 flags (bit 0 FINISHED), +0x1a
thread_blocked, +0x1c stack_end. Threads that exit without Boehm being
told (seen for a thread with stack top 0x92c01000, never created through
our pthread_create) faulted in `GC_push_all_stack` (0x2c94d4). On an
unknown tid whose kernel thread is gone or dormant, `mono_gc_vita.c` sets
FINISHED on its record. `bionic_pthread_exit` also runs the bionic
cleanup handlers now.

### NullReferenceException through kubridge (works on the Vita)

libunity installs its crash handler (0x3e4888) for signals 4 6 7 8 11
13 16, then Mono replaces 3 4 6 7 8 11 with its own (libmono 0x2d5751,
Thumb, SA_SIGINFO) and uses 30/24 for the GC. With MONO_DEBUG=
explicit-null-checks some JIT code still relies on SIGSEGV (first seen:
`LocalizedPriceForElement.LocalizeLabel`, no IAP product). The kubridge
data-abort handler in main.c builds a Linux ARM siginfo (si_addr = FAR)
and ucontext (sigcontext at +20: trap_no, error_code, oldmask, r0-r10,
fp, ip, sp, lr, pc, cpsr, fault_address) and calls the handler; Mono
rewrites pc/sp to its throw path, the registers go back into kubridge's
context, and **kubridge resumes with the modified context** (verified
2026-12-21). Unity logs the exception and the frame continues.
`mono_jit_info_table_find` + `mono_method_full_name` name the C# method
for crash logs.

## Input (2026-12-21, milestone 6, tested on the Vita)

### Touch and keys: libunity polls an AInputQueue itself

libunity 4.7 reads input from the NDK queue, not from Java
(`nativeInjectEvent` is never needed). Each frame inside nativeRender,
FUN_003e32bc(1) (called from FUN_003dd4f8) takes the queue from
`ANativeActivity_getInputQueue()` (a libmain export, overridden in
`src/android/input.c`), calls `ALooper_pollAll(0)` (must return the ident
from `AInputQueue_attachLooper` while events wait, and time out after),
then `AInputQueue_getEvent` until it fails. Handlers: keys FUN_003de8cc,
joystick FUN_003e23bc (source & 0x10), touch FUN_003ebe00 (source
0x1002, pointer index in action bits 8-15, event times in ns on the same
clock as Unity's), mouse/stylus FUN_003e2f88 (0x2002/0x4002). FUN_003cacac
filters sources by `(source & mask) == mask` unless a dlsym'd getToolType
exists. FUN_003eaf34 scales touches by two floats at libunity+0xa64c20
(1.0, 1.0) and flips y as `H - y`.

On the first key press Unity calls `KeyCharacterMap.load/get`,
`new String()` and `InputDevice.getDevice`: `NewObject` on
`java/lang/String` must return a FalsoJNI string, or GetStringUTFChars
crashes.

### AndroidJavaObject needs ReflectionHelper

`AndroidJNIHelper.GetMethodID/GetFieldID/GetConstructorID` call the
static Java methods `com/unity3d/player/ReflectionHelper.getMethodID
(Class, String name, String sig, boolean static)`, `getFieldID(...)`,
`getConstructorID(Class, String sig)` and pass the result to
`FromReflectedMethod/Field`. Without them every AndroidJavaObject call got
a null method ("JNI: Init'd AndroidJavaObject with null ptr!"); the
privacy dialog's ACCEPT then stored its choice but never closed, and taps
fell through to the UI beneath. `unity_jni.c` returns fake
`java/lang/reflect/*` objects carrying our slot. `newProxyInstance`
(AndroidJavaProxy) is still unimplemented and returns a dummy object.

### How the car reads its controls (Assembly-CSharp)

NGUI drives the menus and the HUD; IMGUI is not involved. Driving goes
`CarControl.Update` -> `CarMain.SendInput(..., GameLogic logic)`
(`CarControl.logic`), which reads `Manager.controls` (0 steering wheel:
`GameLogic.steer.wheelAngleScaledToOne`; 1 tilt: `Input.acceleration.x`;
2 arrows: `dirLeft + dirRight`) and the floats `GameLogic.gas`,
`brakes`, `handbreak`. `dirLeft` is -1..0, `dirRight` 0..1, `gas` and
`handbreak` 0..1, and **`brakes` 0..-1**: `IncrementBrake` subtracts and
clamps at -1, SendInput uses `-brakes`, while the brake lights
(`CarControl.Update`) use `Mathf.Abs(brakes)`, so +1 lights them without
braking. The HUD buttons call `GameLogic.Gas(bool)`/`Brake`/`Handbrake`/
`DirLeft`/`DirRight` through NGUI event bindings in the scene; those
start `InvokeRepeating("IncrementGas", ...)` etc., which ramp the field
by 0.075 (handbrake 0.085) per 0.1 s. Nothing in code calls them.
`CarController.FixedUpdate` (`GetAxis("Horizontal")`, `"Vertical"`,
`GetButton("Jump")`) belongs to another car class and does not move this
one. `CarMain.Update` has PC debug keys only (GetKeyDown 'p', 'r', F1-F6,
...). Other GameLogic methods used by the pad: `NextCamera()`,
`SwitchCarLights()`, `PlayHorn(bool)`, `Reset()` (the HUD's reset
button: `GUIGameLogic.Reset` -> `GameLogic.Reset`, lifts the car 3 units
and straightens it).

So `src/game/pad.c` finds the live GameLogic with
`UnityEngine.Object.FindObjectOfType(Type)` through Mono's embedding API
(`mono_image_loaded("Assembly-CSharp")`, `mono_class_from_name`,
`mono_runtime_invoke`; looked up again at most once a second, held by a
gchandle) and writes the fields with `mono_field_set_value` before each
nativeRender. It writes only while a pad control is in use, so touch
still works. The arrows layout (`controls == 2`) is the default.

### Vita buttons must not reach Unity as joystick keys

NGUI's `UICamera` (.ctor) has `submitKey0 = Return (13)`, `submitKey1 =
JoystickButton0 (330)`, `cancelKey0 = Escape (27)`, `cancelKey1 =
JoystickButton1 (331)`. Sending Cross as Android BUTTON_A (=
JoystickButton0) made every release of the gas "click" the selected
widget, i.e. the last-touched HUD button (the reset button, say). Only
Start is sent as a key now (BACK = Escape); everything else goes through
`src/game/pad.c`.

## Audio (2026-12-21, milestone 7, running on the Vita)

libunity's FMOD outputs through Java's `org.fmod.FMODAudioDevice`
(classes.dex): UnityPlayer's resume path (`UnityPlayer.g()`) creates it
and calls `start()` -> `fmodInitJni()` on the caller, then a thread that
waits for `isInitialized()`, builds an AudioTrack from `fmodGetInfo` and
loops `fmodProcess(direct ByteBuffer)` -> `AudioTrack.write`.

- `fmodGetInfo(i)` (0x5e7cf8): -1 until FMOD's output object exists
  (global at the literal 0x5e7d18), then via 0x5e7c84: 0 = sample rate
  (system+0x55c), 1 = DSP buffer length in frames, 2 = number of DSP
  buffers, 3 = 1. On the Vita: 24000 Hz, 512 frames x 4, about 2 s
  after start.
- `fmodProcess(bb)` (0x5e7d88): only `GetDirectBufferAddress` (env slot
  0x398), never the capacity; mixes one DSP buffer, 16-bit stereo.
- FMOD calls back `FMODAudioDevice.audioTrackInitialized()V` once (a
  notify on Android; nothing to do here).

`src/platform/audio.c` does the same with a fake device object, a fake
direct ByteBuffer (`ecd_jni_direct_buffer`, unity_jni.c) and an
sceAudioOut BGM port (grain 512) on its own thread.

## Performance (2026-12-21, milestone 8, measured on the Vita)

Clocks are already at the maximum (ARM 444, bus 222, GPU 222, xbar 166).
In free mode the game is CPU-bound on the game thread: eglSwapBuffers
waits ~0.2 ms, so the GPU is idle most of the frame.

### Where a driving frame goes (~18.5 ms, ~53 fps, after the fixes below)

- C# scripts ~6 ms in ~120-140 mono_runtime_invoke calls a frame
  (dev-build profiler, src/game/prof.c). Top: UIPanel.LateUpdate
  ~1.4 ms, CarVisuals.Update ~1 ms, GUIGameLogic.LateUpdate 0.2-1.8 ms,
  UIRect.Update 0.3 ms (44 calls), WindmillRotator.Update 0.26 ms (28).
- GL ~3.5 ms: ~55-80 draws ~1 ms, buffer uploads 1.5-2.5 ms for
  ~100 KB a frame.
- ~6,800 import calls a frame, under 2 ms in all: pthread_getspecific
  ~2,400 (2,000 from libmono, 0.22 us each), __aeabi_memset/memcpy
  ~1,000, mutex lock/unlock ~800, memcmp 260, gettimeofday ~200.
- The rest (~7 ms) is inside libunity (physics, culling, batching,
  skinning); not broken down yet.
- Quality: one level, "Fastest". fixedDeltaTime 0.02, maximumDeltaTime
  0.333, targetFrameRate -1, vSyncCount 0, pixelLightCount 0,
  shadowDistance 15, AA 0. No game-side quality lever.

Import costs on the Vita (us a call, impcount bench): pthread_getspecific
0.22, gettimeofday 5.6 (before the fix), clock_gettime 0.87, mutex
lock+unlock 0.54, memset 64 B 0.08, memcpy 64 B 0.05, 256 B 0.36,
malloc+free 32 B 1.3.

### __thread was one global for every thread (fixed)

vitasdk's GCC emulates TLS: each access calls __emutls_get_address.
libgcc's version keeps per-thread copies only if __gthread_active_p()
is true, which tests a weak reference to pthread_cancel; nothing links
pthread_cancel, so every __thread variable (bionic errno, FalsoJNI's
fjni_cur_this, the pthread cleanup stack, readdir's dirent, the GC
slot cache) was shared by all threads. Linking pthread_cancel in makes
libgcc take its pthread path, but its static mutex then faults in
pthread_mutex_unlock (pthread-embedded) on the first access.
src/android/emutls.c now defines __emutls_get_address (libgcc's
emutls.o drops out of the link): per-thread copies in a table keyed by
sceKernelGetThreadId(). Dev builds check it at boot ("TLS: __thread is
per thread").

Effect on Boehm: bs_gc_register_thread and ensure_slot cached the
thread's GcThreadSlot in a __thread pointer, so threads wrote their
saved_sp/blocked/parked into other threads' slots. The stop handler
then found sp outside the thread's stack and scanned the whole stack
(~1 MB each for several Mono threads): world-stopped marking took
365-470 ms (once 1.4 s) every ~10 s while driving. Now 29 ms.

### PlayerPrefs saves every 2 s while driving (moved off the game thread)

GUIGameLogic.CheckForNewCarAvailable (every ~2 s) changes one encrypted
PlayerPrefs counter and saves. Writing the prefs file to ux0 took
30-45 ms on the game thread. src/jni/prefs.c now snapshots the text and
a writer thread does the I/O.

### Other stalls seen

- RemoteConfiguration.RequestConfigurationFile -> ServerClientS3.LoadJson
  (Amazon S3 gameconfig_ANDROID.json) blocks ~0.7 s; on failure it
  retries once 60 s later (<WaitAndCheckOneMoreTime>c__Iterator4E).
- Internet-time lookups (<UpdateTimeFromInternet>c__Iterator50) throw
  and stall 100-550 ms early on.
- First run compiles ~250 shaders; later runs load them from vitaGL's
  cache.

### libunity PlayerLoop

FUN_002a05e0 (libunity 4.7.2f1, this build) is PlayerLoop: it logs
"PlayerLoop called recursively!" (string at 0x97e700). Release build:
no profiler labels, so its phases have to be timed by hooking its
callees.

## Performance, second pass (2026-12-21, measured on the Vita)

Result: free mode 58-60 fps while driving (was ~53-57), a GC pause about
every 90 s instead of every ~10 s, menu at ~15.0 s after launch (was
~22.3 s at the start of the pass).

### Multithreaded rendering (on)

libunity+0x1fa814 creates the GfxDevice. Its device flags: bit 0 =
threaded client, bit 2 = direct device. Threaded is chosen when
PlayerSettings m_MobileMTRendering (+0x75, read by the getter at
0x2a4498, its only caller) is set, android_getCpuCount() > 1 and not
batch mode; global 0xa64250 overrides (1 force threaded, 2 force
direct). The game ships with it off. src/patches.c makes the getter
return 1 (`ldrb r0,[r0,#0x75]` -> `mov r0,#1`): the GLES2 device runs
on Unity's UnityGfxDeviceWorker thread. Driving: 58-60 fps, frames over
16 ms per 5 s 111-249 -> 4-41; the render thread is busy 6-10 ms a
frame. Consequence: eglSwapBuffers and every GL call run on that thread,
which Mono does not know; per-frame hooks that call Mono belong in the
game loop (main.c), not in eglSwapBuffers.

GL itself was ~3 ms a frame before this (sitprof on every GL import):
glDrawElements ~1 ms for ~70 draws, glBufferSubData 0.4-0.55 ms,
glUniformMatrix4fv 0.22 ms (~90), glBindBuffer 0.2 ms (~140). The rest of
the render time is Unity's C++.

### Boehm GC frequency (libmono)

min_bytes_allocd (libmono+0x2bcb30): a collection starts once
(stack + root size + live) / GC_free_space_divisor bytes were
allocated. GC_free_space_divisor is .data at 0x3b22e0 (= 3), followed by
GC_time_limit at 0x3b22e4 (= 50); GOT base for that function 0x3adc04.
Roots include libunity's whole RW segment (1.7 MB), which is most of the
25 ms of marking. Divisor 1: one 35 ms collection in ~95 s of driving
instead of eight of 28 ms; heap 3.6 -> 8.9 MB.

Boehm reads GC_INITIAL_HEAP_SIZE, GC_MAXIMUM_HEAP_SIZE, GC_PRINT_STATS
and the like from the environment, but not GC_FREE_SPACE_DIVISOR.

### Start-up structure (libunity)

- nativeRender 0x3df824 (setjmp) -> 0x3d39b4.
- Frame 0, FUN_003d2fe0: 0x208ba4 (mono_jit_init_version, 0.4 s),
  0x3cf304 (eglInitialize), 0x29f388 -> 0xc5de4 loads the 17 global
  managers through 0xbd460 (#6 MonoManager 1.3 s, #13 ResourceManager
  0.4 s), 0x1fa814 (GfxDevice, above).
- Frame 1: 0x3ea920 shows Unity's splash (0x3eaa1c draws it, 0x22109c
  loads its texture); 0x29f9b0 -> 0x29f5c0 -> 0x29f910 is the level-load
  wait loop: 0x2a2030 integrates, 0x2f6424 is "has objects to integrate"
  (lock +0x8c, list +0xf4); when that is 0 it nanosleeps 0.02 s
  (DAT_0029f9a8) through 0x319b80. 0x319a38/0x319a78/0x319a68 are mutex
  trylock/lock/unlock wrappers. *0x2a2cbc is scene activation
  (Awake/Start, ~2 s). The loading thread is the critical path (~3.9 s
  CPU, mostly Mono metadata work, plus reads).
- Frame 2 onward: PlayerLoop 0x2a05e0.
- Per frame: render 0x2a02dc -> camera loop 0x10c1fc: cull 0xee11c
  (~2.2 ms), render 0xef7e4. GfxDevice present 0x1fcc28. DrawVBO
  0x3a5f80 -> draw 0x3a444c, which called gettimeofday at 0x3a4750 and
  0x3a4780 around glDrawElements for an unused statistic (now NOPs).

Fixes in this pass, all in src/: OBB read cache across boots
(bionic_io.c, `game.obb.rcache`: start-up OBB I/O 1752 -> 72 ms);
0x2f6424 hooked to sleep 200 us when it has work (main thread CPU in the
wait loop 7.7 -> 2.8 s); vitaGL's boot splash ended without its 1 s
fade (custom splash callback; giving vitaGL init/term callbacks too hung
frame 1); vitaGL initialised on a thread from boot (frame 0 3.7 ->
2.7 s); pthread keys cached in kernel TLS slot 0x8A (checked free at
boot; newlib uses 0x89; slot n is at TPIDRURO + 4n): getspecific 0.21 ->
0.15 us.

### IL patches (src/game/ilpatch.c)

MethodDef rows of Mono's in-memory Assembly-CSharp are pointed at the
empty body at RVA 0x4450 (AmazonServiceClient.Initialize, token
0x060000c2): RemoteConfiguration.RequestConfigurationFile (0x06003cbf,
row at 0x17091a, RVA 0xe3bc4) and Amazon.UnityInitializer.Awake
(0x060009fd, 0x137776, RVA 0x1daf4). Methods compiled at boot 3362 ->
2080.

### JIT (libmono) and the warm-up thread

Start-up compiles ~2900 methods, ~2 ms each, 5.5 s on the game thread by
the first drive. Spread over hundreds of classes: DateTime 172 ms,
NGUIText 160, GooglePlayGames NativeClient 138, CarVisuals 117, String
116, SimpleCollator 110, UIPanel 99, ... (monoprof class report).
Removing optimisation flags saved only ~15%.

- mono_jit_compile_method_inner = FUN_000215c4; it calls
  mini_method_compile (0x1edf0) at 0x21a40 with run_cctors = 1
  (`mov r3,#1` at 0x21a3c). With run_cctors the JIT runs the static
  constructors of beforefieldinit classes a method touches at compile
  time, on the compiling thread.
- mono_profiler_install keeps a list: several profilers can coexist.
- src/game/jitwarm.c records compiled methods (image + MethodDef token,
  kept only if mono_get_method gives back the same MonoMethod) and
  compiles the base-library ones ahead next boot on core 0 below the
  game thread's priority. Menu ~16.3 -> ~15.0 s.
- Tried: compiling the whole list ahead. On cores 1-2 it slowed Unity's
  loader (menu unchanged). On core 0 it gave 14.2 s, but runs game and
  UnityEngine static constructors on our thread (unsafe). Patching
  run_cctors to 0 for our thread (as AOT code does) crashed: recursive
  faults on that thread through our SIGSEGV delivery.
- A spinlock between threads of different priority can livelock on the
  Vita (strict priority per core): yield in the loop or go lock-free.

### Checked, nothing to gain

- Mono's /proc/cpuinfo parse (libmono FUN_00112b04): "Processor" line
  with "(v7" sets ARMv7, "Features" with "thumb" sets Thumb. Ours passes.
- libunity's android_getCpuFeatures (FUN_000b47a8, state at
  0xa929f0): family 2 (ARM), 3 cores, features 0x3f (ARMv7, VFPv3, NEON,
  ...). Unity's NEON vertex paths are in use.
- AutoQualityChooser picks among QualitySettings levels; this game has
  only "Fastest".

## Free shop and offline services (Assembly-CSharp 4.17.6)

### Unibill (Assembly-CSharp-firstpass) and our fake Google Play

- The player's cash *is* Unibill's virtual currency "credits"
  (PlayerPrefs). So BillingManager.Start must keep running: it
  initialises Unibiller. Credit amounts (BillingManager
  ProcessConsumablePurchase): mini 1000, small 5500, medium 11500, big
  24000, mega 62500, exclusive 200000; the starter pack adds a car, 3500
  and no-ads.
- Platform: UnibillConfiguration's ctor maps RuntimePlatform.Android
  (11) to `androidBillingPlatform` from the bundled config
  (`assets/bin/Data/42b7f92f37b554845b0b978e0b7202d5`: "GooglePlay",
  useHostedConfig false), i.e. GooglePlayBillingService.
- That service talks to Java `com.outlinegames.unibill.UniBill`
  (`instance`, `initialise(json)`, `purchaseProduct(json)`,
  `restoreTransactions`, `finishTransaction`, `pollForConsumables`), and
  Java answers with UnitySendMessage("GooglePlayCallbackMonoBehaviour",
  `onProductListReceived` / `onPurchaseSucceeded` /
  `onTransactionsRestored`, json). `src/jni/store.c` plays Java: every
  product at price "FREE", every purchase succeeds with a fake receipt.
  Replies are queued and sent from the game loop before nativeRender.
- AndroidJavaClass finds classes through `java.lang.Class.forName`
  (Unity's _AndroidJNIHelper.FindClass), not JNI FindClass. Until we
  answered it, every AndroidJavaClass resolved to java/lang/Object.
- GooglePlayBillingService.verifyReceipt (0x060008ce) checks Google's RSA
  signature; it gets an `ldc.i4.1; ret` body.
- BillingManager.onPurchased credits first, then calls
  ManagerAnalytics.FireIAPPurchased (0x06003d75) last, which throws a
  NullReferenceException offline (FireRevenueEvent). Emptied.

Vita, 2026-12-22: the starter pack (car, no ads, 3500), the 200000 pack
twice and the daily reward all credited; the totals survive a restart.

### Internet time

InternetTimeUtility.Init (on remote-config load) runs
UpdateTimeFromInternet: for each server (time.google.com,
time.nist.gov, time.windows.com) it starts GetNetworkTime(server) (a
48-byte NTP request over UDP port 123), waits 0.5 s, and adopts
`dateStatic` if that coroutine set it; then it fires
OnInternetTimeIsReady (TimeManager.OnInternetUtilityReady: current
day, played days, rewards). If every server fails it retries, forever.
Without it, GUIStoreLogic.ShowInternetFailedPanel ("CONNECTION FAIL /
CHECK YOUR INTERNET CONNECTION") came up on opening the store
(DailyRewardLogic.UpdateDailyReward), and daily/hourly rewards never
unlocked.

`<GetNetworkTime>c__Iterator51.MoveNext` (0x0600449f, RVA 0x100148,
file offset 0xfe348, fat header, 901 bytes) is rewritten in Mono's
in-memory image to `dateStatic = new DateTime?(DateTime.UtcNow);
return false;` (tokens in ilpatch.c). The game then takes the Vita's
clock as internet time through its normal path. **The same code under a
fat header (no locals, MoreSects cleared) was rejected by Mono**:
"InvalidProgramException: Invalid IL code … IL_001e" (just past the
end). Under a tiny header it works. Cause not found.
Mono's mono_class_from_name skips nested types, so the body is checked
by its bytes, not looked up by name.

## Control modes, tilt and hiding the HUD (Assembly-CSharp 4.17.6)

CarMain.SendInput steers by `Manager.controls`: 0 wheel
(GameLogic.steer, a CarSteeringWheel: `wheelAngleScaledToOne =
-wheelAngle / wheelAngleMax`, max 140, set by doSteeringWidgetRotation;
Update springs it back unless isPressed/isReset), 1 tilt
(clamp(Input.acceleration.x * 1.3, -1, 1)), 2 arrows (dirLeft +
dirRight). Gas, brakes and handbrake are the same fields in every mode.
The touch wheel (NGUI OnPress/OnDrag) works with a steady finger. The
agent's synthetic swipes drop contact now and then, and each re-press
resets wheelOldAngle, so they barely turn it.

Accelerometer (libunity): ASensorManager_createEventQueue(mgr, looper,
ident 2, callback, NULL) at +0x3dd3a4; the callback (+0x3e6d08) drains
the queue with hasEvents/getEvents (ASensorEvent, 104 bytes, data at
+24) and sets Input.acceleration = -data / 9.80665 (constant at
+0x3e759c), remapped by display rotation. Android's looper calls the
callback when the queue fd is readable; ours calls it from
ALooper_pollAll (which then returns ALOOPER_POLL_CALLBACK, -2). SceMotion
reports gravity in g, face up on a table (0, 0.03, -1), which is Unity's
convention already.

Speed limit on steering: CarControl.FixedUpdate sets `m_steerAngleMax` to
`steerMax` (45) at low speed and to asin(sidewaysPeakSlip / (forward speed *
autoSteerLevel)) above it (autoSteerLevel is 0 with ESP off: no limit).
CalculateSteerAngles **clips** steerMax * steerInput to that. Vita,
2026-12-23: the limit fell to 0.30-0.39 of steerMax while accelerating, so
the stick reached full lock a bit past 40% of its travel. game/pad.c scales
the stick by m_steerAngleMax / steerMax (steer_range), dead centre 10%,
dead rim 5%.

HUD (GUIGameLogic): `arrows` and `steeringWheel` are GameObjects that
ReloadSettings switches per mode; `btLights` is a component; the pedals
and the other HUD buttons are GUIGameButton components told apart by
`function` (GameButtonFunction: NextCamera 12, ResetCar 13, Gas 14,
Brake 15, Handbrake 16, DirLeft 22, DirRight 23, PlayHorn 93,
SwitchCarLights 94). game/pad.c hides those with GameObject.SetActive.

Workshop ("Car Paint Workshop"): level 3, entered with
WorkshopDoorLogic.GoToWorkshop -> GameLogic.GoToWorkshop ->
Application.LoadLevel(3); back with LoadLevel(2), the whole city again.
Vita, 2026-12-22, shaders cached: in 1.7 s, out ~6.5 s (a 5.8 s load
frame). It needs 28 + 40 shaders not used elsewhere, compiled on a first
visit (that visit took the user ~30 s).

Unibill keeps every transaction id it has seen and ignores a repeat
("Transaction … already recorded"); the store's spinner then never
closes. The fake ids carry the clock.

### Boehm collect-or-expand, and the allocation cap (libmono, 4.17.6)

Boehm 6.x in libmono counts in words (x4 for bytes).
`GC_collect_or_expand` (0x2bea10) collects only if GC_incremental
(GOT 0x3ad9e0) and GC_dont_gc (GOT 0x3ad908) are 0 and
GC_should_collect (0x2bcdb0) is true: words allocated since the last
collection (0x2bcc44) >= min_words_allocd (0x2bcb30), roughly
(2 x pointer-holding heap + atomic heap / 4 + stacks + roots) /
GC_free_space_divisor. Otherwise it grows the heap by 64 KB..8 MB.

With the divisor patched to 1 (patches.c) that threshold can rise as fast
as the game allocates, or faster. On the Vita (2026-12-22), after a
Workshop round trip, no collection came: the heap went 25 -> 100 MB in
90 s with frames getting slower, then `mmap FAILED (used=47 MB / 48 MB)`,
OutOfMemoryException in Skidmarks.LateUpdate and exit(1), with no dump.
`mono_gc_vita_frame()` (all builds, game thread, each frame) calls
`mono_gc_collect(0)` once 12 MB were allocated since the last collection.
Measured afterwards: heap steady at 16.9 MB through a Workshop round trip
and 6 min of driving, one 58 ms GC frame about every 100 s.

## The C# add-on (mod/, src/game/mod.c)

`mod/*.cs` is compiled against the game's assemblies (scripts/build_mod.sh)
to `mod/ecds_mod.dll`, embedded in the eboot and loaded with
mono_image_open_from_data + mono_assembly_load_from. `ECD.Mod.Frame` runs
once per frame before nativeRender. The game's own methods can be replaced
by static ones of ours: `Native.Detour` takes two MonoMethods, compiles both
(mono_compile_method) and writes `ldr pc, [pc, #-4]; <address>` over the
start of the first; `this` becomes the first argument.

- NGUI buttons use BoxCollider2D (UICamera event type UI_2D).
- GameButtonFunction: PlayHorn 93, SwitchCarLights 94 (63 and 64 are
  BackToGame and RestartCircuit).
- Photo mode's SUBMIT (SubmitScreenshot -> FacebookScreenshotMode
  .FeedScreenshot) waits for a Facebook login that never answers, with
  every panel hidden. GUIFacebookScreenshotMode.SubmitScreenshot (city and
  workshop both call it) is replaced: ours exports the JPEG with
  scePhotoExportFromData and leaves photo mode the way CancelScreenshot does.
- The driven distance is only written in StatsManager.OnDisable and
  OnApplicationPause. The Vita announces neither the PS button nor being
  closed, so the add-on calls SaveDataIntoPlayerPrefs every 10 s of driving.
- GUIMenuLogic.ShowRate (rating prompt after EXIT, NO) and
  HideRemoveRateButtinIfRated (hides that tile) are replaced by nothing.
- Application.Quit makes nativeRender return 0; main.c then exits.
- Two reset buttons: GUIGameLogic.btResetCar (Reset: 3 m up, upright) and
  GUIChallangeMode.btResetCar (RespawnLastCheckpoint: last checkpoint, or the
  start line). OnCircuitEntered swaps them for the challenge keys Trial and
  Crashable, not Radar. Circle does the same (Mod.ResetCar), whether or not
  the buttons are hidden.
- The game switches HUD buttons back on by itself (both resets and btLights
  around a challenge, arrows and steeringWheel in ReloadSettings), so
  mod/Hud.cs hides them again every frame. There is no HUD yet
  (Manager.guiGameLogic null) on the loading screen.
- The present on the HUD (a reward is waiting) is GUIGameLogic
  .btTaskCompleteHUD, shown by UpdateTasksSprites; replaced so that only the
  pause menu's (btTaskCompletePause) appears.
- No videos in the game; the only text field was photo mode's message.
- sceAppMgrLaunchAppByUri needs flags 0x20000 for a web address; the system
  itself asks before closing the game.

## Cameras and the right stick (Assembly-CSharp 4.17.6, mod/Look.cs)

`CarCameras.FixedCameras` of the player's car: [0] MainCamera, the chase
camera (`VehicleCamera` + `SpeedFeedback`), then cameras fixed to the car (by
the wheel, on the bonnet, in the cockpit). `Next()` cycles, `Current()` is
the one in use.

- `VehicleCamera.Update` keeps its state in its own transform: SmoothDampAngle
  of the transform's yaw to the car's heading plus the slip angle (so it turns
  round in reverse), of its pitch to the car's + xAngle. Only at timeScale 1.
- Look.Update replaces it with the same sums on angles kept apart, and adds
  the stick's when writing the transform. 180 degrees/s; back behind the car
  1 s after the stick is let go, only while the car moves (90 degrees in ~0.8 s
  at 25 m/s). Standing still the view stays. GTA VI has the same two settings
  (follow delay, follow speed). Fixed cameras turn in place, 130 degrees each way.
- SpeedFeedback sets the camera's height from the transform's pitch: Look
  works it out from the game's pitch alone.
- If the car changes direction meanwhile, the game's 180 degree turn is taken
  off the stick's angle, or the view would go the long way round.
- The game's camera ignores walls. With the view turned, a ray against layers
  Default, Soils (12) and Building (23) brings it closer. Physics has no
  raycastsHitTriggers in 4.7 (only Physics2D), so triggers are stepped past.
- Layers: 8 Car, 9 RemoteCar, 12 Soils, 15 Traffic, 16 TrafficAI, 19 TriggerZone,
  20 BasicCollider, 21 Wheel, 22 Waypoint, 23 Building, 25 Terrain.

## Traffic mode (measured on the Vita, 2026-12-23)

Cars: CarController (AI and wheels), AIContoller (pool of maxCars = 8, 7 on
the road), InstantiateAICar (respawns on a ring of 80-110 m, 181
TrafficWaypoint/SpawnCarParked points). TSTraffic* classes are unused.

Before: ~43 fps driving, ~22.5 ms a frame. After: 52-59 fps with 7 cars.

- CarController.Update 0.26 -> 0.04 ms a car, FixedUpdate 0.29 -> 0.08 ms a
  car and step (mod/Traffic.cs): GetComponent on the same waypoints,
  friction curves rewritten unchanged, rays with no car near, wheels of
  cars out of sight.
- The spawn points' trigger colliders (layer 15) were only for the
  OverlapSphere in InstantiateAICar.UpdateTrafficInstantiate. PhysX tested
  every car against them (~35 trigger pairs a step): 3.1 -> 2.1 ms of
  physics a frame with them off.
- libunity+0x10fff0 is the culling loop: every renderer (1469 in the city)
  for every camera, 0x1eca8c (AABB against planes, scalar) then 0x11583c
  (layer, distance). 1.6 ms a frame; src/game/cull.c does it with NEON.
- Every enabled camera costs ~1 ms at full traffic even with nothing to
  draw.

Player loop phases (0x2a05e0), call sites: 0x2a09ec FixedUpdate scripts,
0x2a0b54 physics (0x160b5c; simulate at 0x161f3c, trigger/contact reports
0x162234), 0x2a0de4 Update, 0x2a1018 LateUpdate, 0x2a13b8 render
(0x2a02dc; per camera cull 0xee11c, draw 0xef7e4 -> forward loop 0xe41f0).

## Car repair and unlocking (Assembly-CSharp 4.17.6)

The wrench calls `GameLogic.Repair` -> `CarDamage.DoBounce`, which sets
`m_doBounce`; `CarDamage.Update` then calls `Repair(unscaledDeltaTime)` every
frame until each vertex is within `bounceThreshold` of `m_meshData[].permaVerts`
(~2 s). It read, moved and wrote every vertex of every part and ran
`RecalculateNormals` on each: 35-40 ms a frame, 42 fps. `mod/Repair.cs` takes
its place (Native.Detour on `CarDamage.Repair`):

- each part is read once and only its dented vertices move (354 of 9412 in a
  normal crash); parts take turns, so there is about one mesh upload a frame;
- normals blend from the dented to the repaired ones, which are computed while
  the level loads. A hit during the repair makes it read the meshes again;
- the collision meshes the car came with are kept and put back. The game
  built and cooked new ones, and never freed the old.

On the Vita: 2.2 ms a frame, 59.9 fps over the repair, same duration.

A car is unlocked by one flag, `SettingsManager` `"keyCar" + id + "keyCarBought"`
(`InfoCar.isBought`), whatever it asks for: distance, collectables, challenge,
daily reward, credits or pack. `Manager.carsInfoPrefabs` lists the 26 cars, the
first always unlocked. The main menu's UNLOCK ALL CARS tile
(`Mod.ToggleUnlock`) sets it for all of them and keeps the ids it changed in the
PlayerPrefs string `ecdsUnlocked` ("6.5.18"); it then reads LOCK CARS AGAIN and
takes back exactly those. ObscuredPrefs encrypts keys as base64(key XOR
"e806f6"), which tells which car a line of `files/prefs` is about.

### A new save (clean install, tested on the Vita 2026-12-23)

- The first start compiles over 130 shaders (~0.5 s each, kept in
  `shader_cache/`): about 2.5 minutes on LOADING, with the bar still for up to
  30 s at a time. Later starts take the usual ~15 s.
- REMOVE ADS (`GUIMenuLogic.btRemoveAds`) sits where our unlock tile goes until
  it is bought; `Tiles.Apply` hides it.
- The second start shows the starter pack behind a door (`DoorStarterPack`)
  that only a finger could push up; Cross opens it now (`Nav.Open`).
- `Overlay.FirstStartNotice` says so on that screen when the cache holds fewer
  than 60 fragment shaders at boot (`ecd_first_start`). It is a picture
  (`mod/notice.png`): LOADING is a sprite and no font is loaded yet.
  `Application.loadedLevel` is -1 on the first frame.
