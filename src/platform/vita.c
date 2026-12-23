#include "platform/platform.h"
#include "platform/log.h"

#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <stdint.h>
#include <stdio.h>

#include <psp2/common_dialog.h>
#include <psp2/message_dialog.h>
#include <string.h>
#include <vitaGL.h>

static int s_gl_inited;

/* vitaGL's RAM pool (GPU-mapped main memory, beyond the CDRAM it takes
 * whole). Main memory is shared with the 192 MB newlib heap, Mono's 48 MB
 * JIT arena and the libraries; ~93 MB is free when EGL starts. */
#define ECD_GL_RAM_POOL   (32 * 1024 * 1024)
/* phycont left for later users (sceAvPlayer for videos needs its own). */
#define ECD_GL_PHYCONT_FREE (8 * 1024 * 1024)
/* vitaGL's own (utils/mem_utils.h, not installed), as in the Vector port:
 * passed as the threshold, vitaGL takes no common-dialog memory. */
#define SCE_KERNEL_MAX_MAIN_CDIALOG_MEM_SIZE 0x8C6000

/* vitaGL's boot splash runs on its own thread until the first scene,
 * then fades out for a fixed second while that first glClear waits
 * (1006 ms on the Vita, 2026-12-21). With a frame callback of our own it
 * ends on the next frame instead: black until Unity's splash. Only the
 * frame callback: custom init/term callbacks hung frame 1 on the Vita.
 * The cost is vitaGL's unused logo model (~340 KB of its pool), loaded
 * and never freed when only the frame callback is set. */
static GLboolean splash_frame(const vglSplashDetails *d) { return d->must_stop; }

/* Shaders compiled by earlier starts: shader_cache/<version>/f. The menu
 * alone needs over 60, and compiling them takes minutes. */
static int s_first_start;

int ecd_first_start(void) { return s_first_start; }

static int cached_shaders(void)
{
    SceIoDirent d, e;
    char path[320];
    int n = 0;
    SceUID top = sceIoDopen(ECD_DATA_DIR "/shader_cache"), dir;
    if (top < 0) return 0;
    memset(&d, 0, sizeof(d));
    while (sceIoDread(top, &d) > 0) {
        snprintf(path, sizeof(path), ECD_DATA_DIR "/shader_cache/%s/f", d.d_name);
        if ((dir = sceIoDopen(path)) < 0) continue;
        memset(&e, 0, sizeof(e));
        while (sceIoDread(dir, &e) > 0) n++;
        sceIoDclose(dir);
    }
    sceIoDclose(top);
    return n;
}

static void gl_init_now(void)
{
    SceKernelFreeMemorySizeInfo info;
    int ram_threshold = 0x1000000;
    uint64_t t0;

    if (s_gl_inited) return;
    t0 = sceKernelGetProcessTimeWide();
    sceIoMkdir(ECD_DATA_DIR "/shader_cache", 0777);
    s_first_start = cached_shaders() < 60;
    vglSetShaderCachePath(ECD_DATA_DIR "/shader_cache/");
    vglSetupRuntimeShaderCompiler(SHARK_OPT_UNSAFE, SHARK_ENABLE, SHARK_ENABLE, SHARK_ENABLE);
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (sceKernelGetFreeMemorySize(&info) >= 0 && info.size_user - ECD_GL_RAM_POOL > ram_threshold)
        ram_threshold = info.size_user - ECD_GL_RAM_POOL;
    vglSetupCustomSplashscreen(NULL, NULL, splash_frame, GL_TRUE);
    vglInitWithCustomThreshold(0x100000, 960, 544, ram_threshold, 0, ECD_GL_PHYCONT_FREE,
                               SCE_KERNEL_MAX_MAIN_CDIALOG_MEM_SIZE, SCE_GXM_MULTISAMPLE_NONE);
    vglWaitVblankStart(GL_TRUE);
    s_gl_inited = 1;
    LOGI("vitaGL up in %u ms (RAM pool %d MB)", (unsigned)((sceKernelGetProcessTimeWide() - t0) / 1000),
         ECD_GL_RAM_POOL >> 20);
}

/* vitaGL's start-up (1.1 s on the Vita, mostly loading the shader
 * compiler) runs on its own thread from boot, overlapping the library
 * loading and Mono's start; eglInitialize then only waits for it. */
static SceUID s_gl_thread = -1;

static int gl_init_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    gl_init_now();
    return 0;
}

void ecd_gl_init_async(void)
{
    if (s_gl_inited || s_gl_thread >= 0) return;
    s_gl_thread = sceKernelCreateThread("ecd_gl_init", gl_init_thread, 0x10000100, 256 * 1024, 0,
                                        SCE_KERNEL_CPU_MASK_USER_1, NULL);
    if (s_gl_thread >= 0 && sceKernelStartThread(s_gl_thread, 0, NULL) < 0) {
        sceKernelDeleteThread(s_gl_thread);
        s_gl_thread = -1;
    }
}

void ecd_gl_init(void)
{
    if (s_gl_thread >= 0) {
        uint64_t t0 = sceKernelGetProcessTimeWide();
        sceKernelWaitThreadEnd(s_gl_thread, NULL, NULL);
        sceKernelDeleteThread(s_gl_thread);
        s_gl_thread = -1;
        LOGI("waited %u ms for vitaGL", (unsigned)((sceKernelGetProcessTimeWide() - t0) / 1000));
    }
    gl_init_now();
}

void ecd_vita_show_error(const char *msg)
{
    SceMsgDialogUserMessageParam user;
    SceMsgDialogParam param;

    ecd_gl_init();
    memset(&user, 0, sizeof(user));
    user.buttonType = SCE_MSG_DIALOG_BUTTON_TYPE_OK;
    user.msg = (const SceChar8 *)msg;
    sceMsgDialogParamInit(&param);
    param.mode = SCE_MSG_DIALOG_MODE_USER_MSG;
    param.userMsgParam = &user;
    if (sceMsgDialogInit(&param) < 0)
        return;
    while (sceMsgDialogGetStatus() != SCE_COMMON_DIALOG_STATUS_FINISHED) {
        glClear(GL_COLOR_BUFFER_BIT);
        vglSwapBuffers(GL_TRUE);
    }
    sceMsgDialogTerm();
}
