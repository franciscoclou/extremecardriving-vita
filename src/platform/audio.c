/* Sound (milestone 7): FMOD (inside libunity) mixes into a buffer we pull,
 * as Java's org.fmod.FMODAudioDevice does on Android, and sceAudioOut
 * plays it.
 *
 * On Android, UnityPlayer's resume path makes an FMODAudioDevice and calls
 * start(): fmodInitJni() on the caller's thread, then a thread that waits
 * for isInitialized(), sizes an AudioTrack from fmodGetInfo() and loops
 * fmodProcess(direct ByteBuffer) -> AudioTrack.write. libunity 4.17.6:
 * fmodGetInfo (0x5e7cf8) returns -1 until FMOD's output exists, then
 * index 0 = sample rate, 1 = DSP buffer length (frames), 2 = number of DSP
 * buffers, 3 = 1. fmodProcess (0x5e7d88) only asks GetDirectBufferAddress
 * and writes one DSP buffer of 16-bit stereo.
 *
 * The Vita's BGM port takes a fixed grain (multiple of 64 frames), so
 * FMOD's blocks go through a small FIFO.
 */
#include "platform/audio.h"
#include "jni/unity_jni.h"
#include "platform/log.h"

#include <psp2/audioout.h>
#include <psp2/kernel/threadmgr.h>
#include <malloc.h>
#include <stdint.h>
#include <string.h>

#define GRAIN 512                /* frames per sceAudioOutOutput */

typedef jint (*init_fn)(JNIEnv *, jobject);
typedef jint (*info_fn)(JNIEnv *, jobject, jint);
typedef jint (*process_fn)(JNIEnv *, jobject, jobject);

static jobject s_dev;
static info_fn s_info;
static process_fn s_process;

static int rate_ok(int hz)
{
    switch (hz) {
    case 8000: case 11025: case 12000: case 16000: case 22050:
    case 24000: case 32000: case 44100: case 48000: return 1;
    default: return 0;
    }
}

static int audio_thread(SceSize args, void *argp)
{
    JNIEnv *env = ecd_jni_env();
    int rate, block, port, fill = 0;
    int16_t *fmod_buf, *out[2];
    jobject bb;
    int cur = 0;
    unsigned waited = 0;
    (void)args; (void)argp;

    /* FMOD's output appears during the player's start-up (first frames). */
    while ((rate = s_info(env, s_dev, 0)) <= 0) {
        if (++waited % 200 == 0) LOGI("AUDIO: still waiting for FMOD (%u s)", waited / 20);
        sceKernelDelayThread(50 * 1000);
    }
    block = s_info(env, s_dev, 1);
    LOGI("AUDIO: FMOD up: rate %d, DSP buffer %d frames x %d", rate, block, (int)s_info(env, s_dev, 2));
    if (!rate_ok(rate) || block <= 0 || block > 16384) {
        LOGE("AUDIO: unusable FMOD format (rate %d, block %d); no sound", rate, block);
        return 0;
    }

    fmod_buf = memalign(64, (size_t)block * 4 * 2);   /* one block, with slack */
    out[0] = memalign(64, GRAIN * 4);
    out[1] = memalign(64, GRAIN * 4);
    if (!fmod_buf || !out[0] || !out[1]) { LOGE("AUDIO: out of memory"); return 0; }
    bb = ecd_jni_direct_buffer(fmod_buf, block * 4);

    port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, GRAIN, rate, SCE_AUDIO_OUT_MODE_STEREO);
    if (port < 0) { LOGE("AUDIO: sceAudioOutOpenPort(%d Hz) failed: %#x", rate, port); return 0; }
    {
        int vol[2] = { SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB };
        sceAudioOutSetVolume(port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);
    }
    LOGI("AUDIO: playing on port %d (%d Hz, grain %d)", port, rate, GRAIN);

    /* fill: frames of fmod_buf not yet copied out; pos: where they start. */
    int pos = 0;
    for (;;) {
        int got = 0;
        while (got < GRAIN) {
            if (fill == 0) {
                s_process(env, s_dev, bb);
                fill = block;
                pos = 0;
            }
            int n = GRAIN - got < fill ? GRAIN - got : fill;
            memcpy(out[cur] + got * 2, fmod_buf + pos * 2, (size_t)n * 4);
            got += n; pos += n; fill -= n;
        }
        sceAudioOutOutput(port, out[cur]);   /* blocks until the previous one played */
        cur ^= 1;
    }
    return 0;
}

void ecd_audio_start(void)
{
    JNIEnv *env = ecd_jni_env();
    init_fn init = (init_fn)ecd_jni_native("org/fmod/FMODAudioDevice", "fmodInitJni");
    SceUID th;

    s_info = (info_fn)ecd_jni_native("org/fmod/FMODAudioDevice", "fmodGetInfo");
    s_process = (process_fn)ecd_jni_native("org/fmod/FMODAudioDevice", "fmodProcess");
    if (!init || !s_info || !s_process) {
        LOGE("AUDIO: FMODAudioDevice natives not registered; no sound");
        return;
    }
    s_dev = ecd_jni_new_object("org/fmod/FMODAudioDevice");
    LOGI("AUDIO: fmodInitJni() -> %d", (int)init(env, s_dev));

    /* High priority, off the game thread's core. */
    th = sceKernelCreateThread("ecd_audio", audio_thread, 0x10000100 - 0x20, 0x10000, 0,
                               SCE_KERNEL_CPU_MASK_USER_1, NULL);
    if (th < 0 || sceKernelStartThread(th, 0, NULL) < 0)
        LOGE("AUDIO: could not start the audio thread (%#x)", th);
}
