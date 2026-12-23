/* Hosts the port's C# add-on in the game's Mono.
 *
 * mod/EcdsMod.cs is compiled ahead of time (scripts/build_mod.sh) and its
 * DLL is embedded in the eboot (mod_blob.S). It is loaded from memory once
 * Assembly-CSharp is up; ECD.Mod.Frame then runs on the game thread before
 * every nativeRender. What it needs from the Vita are the internal calls
 * of its ECD.Native class, below. */
#include "game/mod.h"
#include "game/pad.h"
#include "android/input.h"
#include "platform/log.h"
#include "platform/platform.h"

#include <psp2/appmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/photoexport.h>
#include <psp2/sysmodule.h>
#include <kubridge.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const char ecd_mod_dll[], ecd_mod_dll_end[];

static struct {
    void *(*image_open_from_data)(char *data, uint32_t len, int need_copy, int *status);
    void *(*assembly_load_from)(void *image, const char *name, int *status);
    void (*add_internal_call)(const char *name, const void *fn);
    void *(*class_from_name)(void *image, const char *ns, const char *name);
    void *(*method_from_name)(void *klass, const char *name, int nparams);
    void *(*runtime_invoke)(void *method, void *obj, void **args, void **exc);
    char *(*string_to_utf8)(void *s);
    void (*free)(void *p);
    void *(*compile_method)(void *method);
} M;

static void *s_frame;
static int s_mode;

/* ---- ECD.Native ----------------------------------------------------- */

static void n_Log(void *s)
{
    char *u = s ? M.string_to_utf8(s) : NULL;
    if (u) { LOGI("MOD: %s", u); M.free(u); }
}
static void n_Tap(int x, int y) { ecd_input_tap(x, y); }
static void n_Back(void) { ecd_input_back(); }
static int n_FirstStart(void) { return ecd_first_start(); }
static int n_HudHidden(void) { return ecd_pad_hud_hidden(); }
static void n_SetMode(int mode) { s_mode = mode; }

/* A byte[] on 32-bit Mono: vtable, sync, bounds, max_length, then the data. */
static int n_SavePhoto(void *arr)
{
    const uint32_t len = *(uint32_t *)((char *)arr + 12);
    const void *data = (char *)arr + 16;
    PhotoExportParam p;
    static const SceWChar32 title[] = { 'E','x','t','r','e','m','e',' ','C','a','r',' ','D','r','i','v','i','n','g',0 };
    char path[1024] = "";
    void *work;
    int rc = sceSysmoduleLoadModule(SCE_SYSMODULE_PHOTO_EXPORT);
    if (rc < 0) { LOGW("MOD: photo export module: %#x", (unsigned)rc); return rc; }
    memset(&p, 0, sizeof(p));
    p.photoTitle = p.gameTitle = title;
    p.gameComment = title;
    work = memalign(64, 64 * 1024);
    rc = work ? scePhotoExportFromData(data, len, &p, work, NULL, NULL, path, sizeof(path)) : -1;
    free(work);
    LOGI("MOD: photo of %u bytes exported: %#x \"%s\"", (unsigned)len, (unsigned)rc, path);
    return rc < 0 ? rc : 0;
}

static void n_OpenUrl(void *s)
{
    char *u = s ? M.string_to_utf8(s) : NULL;
    if (!u) return;
    char uri[256];
    snprintf(uri, sizeof(uri), "%s", u);
    M.free(u);
    int rc = sceAppMgrLaunchAppByUri(0x20000, uri);
    LOGI("MOD: %s -> %#x", uri, (unsigned)rc);
}

/* The compiled code of `from` starts with a jump to that of `to`. */
static int n_Detour(void *from, void *to)
{
    uint32_t *a = M.compile_method ? M.compile_method(from) : NULL;
    uint32_t b = a ? (uint32_t)M.compile_method(to) : 0;
    if (!a || !b || ((uint32_t)a & 3)) { LOGW("MOD: detour %p -> %#x refused", (void *)a, (unsigned)b); return -1; }
    a[0] = 0xe51ff004;                /* ldr pc, [pc, #-4] */
    a[1] = b;
    kuKernelFlushCaches(a, 8);
    return 0;
}

void ecd_mod_bind(void *(*sym)(const char *name))
{
    M.image_open_from_data = (void *)sym("mono_image_open_from_data");
    M.assembly_load_from = (void *)sym("mono_assembly_load_from");
    M.add_internal_call = (void *)sym("mono_add_internal_call");
    M.class_from_name = (void *)sym("mono_class_from_name");
    M.method_from_name = (void *)sym("mono_class_get_method_from_name");
    M.runtime_invoke = (void *)sym("mono_runtime_invoke");
    M.string_to_utf8 = (void *)sym("mono_string_to_utf8");
    M.compile_method = (void *)sym("mono_compile_method");
    M.free = (void *)sym("g_free");
    if (!M.free) M.free = free;
}

void ecd_mod_load(void)
{
    int status = 0;
    void *img, *klass;
    if (!M.image_open_from_data || !M.assembly_load_from || !M.add_internal_call || !M.class_from_name ||
        !M.method_from_name || !M.runtime_invoke || !M.string_to_utf8) {
        LOGW("MOD: libmono API missing");
        return;
    }
    M.add_internal_call("ECD.Native::Log", n_Log);
    M.add_internal_call("ECD.Native::Tap", n_Tap);
    M.add_internal_call("ECD.Native::Back", n_Back);
    M.add_internal_call("ECD.Native::SetMode", n_SetMode);
    M.add_internal_call("ECD.Native::SavePhoto", n_SavePhoto);
    M.add_internal_call("ECD.Native::OpenUrl", n_OpenUrl);
    M.add_internal_call("ECD.Native::Detour", n_Detour);
    M.add_internal_call("ECD.Native::HudHidden", n_HudHidden);
    M.add_internal_call("ECD.Native::FirstStart", n_FirstStart);
    img = M.image_open_from_data((char *)ecd_mod_dll, (uint32_t)(ecd_mod_dll_end - ecd_mod_dll), 1, &status);
    if (!img || !M.assembly_load_from(img, "ecds_mod", &status)) {
        LOGW("MOD: the add-on did not load (status %d)", status);
        return;
    }
    klass = M.class_from_name(img, "ECD", "Mod");
    s_frame = klass ? M.method_from_name(klass, "Frame", 6) : NULL;
    LOGI("MOD: add-on loaded, Frame %p", s_frame);
}

int ecd_mod_frame(uint32_t buttons, int lx, int ly, int rx, int ry, int touching)
{
    int b = (int)buttons;
    void *args[6] = { &b, &lx, &ly, &rx, &ry, &touching }, *exc = NULL;
    if (!s_frame) return 0;
    M.runtime_invoke(s_frame, NULL, args, &exc);
    if (exc) { LOGW("MOD: Frame threw; add-on switched off"); s_frame = NULL; s_mode = 0; }
    return s_mode;
}

int ecd_mod_mode(void) { return s_mode; }
