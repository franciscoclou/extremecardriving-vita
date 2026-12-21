/* C# methods that only talk to online services, emptied before they run.
 *
 * The Vita build has no sockets (socket() fails with EAFNOSUPPORT), so
 * these always fail, after costing start-up time, mostly in the JIT:
 *
 *   RemoteConfiguration.RequestConfigurationFile  (Start, and a retry
 *     coroutine ~1 s later): builds an AWS S3 client to download a
 *     config JSON; on failure the defaults stay. 2.0 s at boot, 0.7 s
 *     stall later (measured on the Vita, 2026-12-21).
 *   Amazon.UnityInitializer.Awake: sets up the AWS SDK (trace
 *     listeners, a per-frame request dispatcher). Only the download
 *     above uses AWS. 1.5 s at boot.
 *
 * How: each method's MethodDef row gets the RVA of an existing empty
 * body in the same assembly (tiny header + ret, "06 2a"), so Mono
 * compiles an empty method. Nothing is written to files: the rows are
 * patched in Mono's in-memory copy of Assembly-CSharp.dll, located from
 * the IL address of that empty method. Every value is checked against
 * the 4.17.6 assembly (make_game_data.py checks its SHA-256) before
 * anything is written; a mismatch skips the patch. Must run before the
 * methods are first compiled (Mono caches a method's header). */
#include "game/ilpatch.h"
#include "platform/log.h"

#include <stdint.h>
#include <string.h>

typedef void *(*image_loaded_fn)(const char *name);
typedef void *(*class_from_name_fn)(void *image, const char *ns, const char *name);
typedef void *(*method_from_name_fn)(void *klass, const char *name, int nparams);
typedef uint32_t (*method_token_fn)(void *method);
typedef void *(*method_header_fn)(void *method);
typedef const uint8_t *(*header_code_fn)(void *header, uint32_t *code_size, uint32_t *max_stack);

static image_loaded_fn s_image_loaded;
static class_from_name_fn s_class_from_name;
static method_from_name_fn s_method_from_name;
static method_token_fn s_method_token;
static method_header_fn s_method_header;
static header_code_fn s_header_code;

/* Assembly-CSharp.dll of 4.17.6 (2654720 bytes). */
#define EMPTY_TOKEN     0x060000c2u   /* Amazon.Runtime.AmazonServiceClient.Initialize() */
#define EMPTY_RVA       0x00004450u
#define EMPTY_CODE_OFF  0x00002651u   /* file offset of its "ret" (tiny header at 0x2650) */

typedef struct {
    const char *ns, *klass, *method;
    uint32_t token;
    uint32_t row_off;                 /* file offset of the MethodDef row (RVA is its first column) */
    uint32_t rva;                     /* original RVA */
} il_patch;

static const il_patch s_patches[] = {
    { "", "RemoteConfiguration", "RequestConfigurationFile", 0x06003cbfu, 0x0017091au, 0x000e3bc4u },
    { "Amazon", "UnityInitializer", "Awake", 0x060009fdu, 0x00137776u, 0x0001daf4u },
};

void ecd_ilpatch_bind(void *(*sym)(const char *name))
{
    s_image_loaded = (image_loaded_fn)sym("mono_image_loaded");
    s_class_from_name = (class_from_name_fn)sym("mono_class_from_name");
    s_method_from_name = (method_from_name_fn)sym("mono_class_get_method_from_name");
    s_method_token = (method_token_fn)sym("mono_method_get_token");
    s_method_header = (method_header_fn)sym("mono_method_get_header");
    s_header_code = (header_code_fn)sym("mono_method_header_get_code");
}

static void *find_method(void *image, const char *ns, const char *klass, const char *name, uint32_t token)
{
    void *k = s_class_from_name(image, ns, klass);
    void *m = k ? s_method_from_name(k, name, 0) : NULL;
    if (!m) {
        LOGW("ILPATCH: %s%s%s.%s not found", ns, *ns ? "." : "", klass, name);
        return NULL;
    }
    if (s_method_token(m) != token) {
        LOGW("ILPATCH: %s.%s has token %#x, not %#x", klass, name, (unsigned)s_method_token(m), (unsigned)token);
        return NULL;
    }
    return m;
}

int ecd_ilpatch_apply(void)
{
    static int tries;
    if (!s_image_loaded || !s_class_from_name || !s_method_from_name || !s_method_token ||
        !s_method_header || !s_header_code) {
        LOGW("ILPATCH: libmono API missing");
        return 1;
    }
    void *image = s_image_loaded("Assembly-CSharp");
    if (!image) {
        if (++tries < 10) return 0;
        LOGW("ILPATCH: Assembly-CSharp not loaded after %d frames; not patched", tries);
        return 1;
    }

    /* The image's raw bytes, from the IL address of the empty method. */
    void *empty = find_method(image, "Amazon.Runtime", "AmazonServiceClient", "Initialize", EMPTY_TOKEN);
    if (!empty) return 1;
    void *hdr = s_method_header(empty);
    uint32_t size = 0, max_stack = 0;
    const uint8_t *code = hdr ? s_header_code(hdr, &size, &max_stack) : NULL;
    if (!code || size != 1 || code[0] != 0x2a || code[-1] != 0x06) {
        LOGW("ILPATCH: empty method body not as expected (%p, size %u)", (const void *)code, (unsigned)size);
        return 1;
    }
    uint8_t *base = (uint8_t *)(code - EMPTY_CODE_OFF);
    if (base[0] != 'M' || base[1] != 'Z') {
        LOGW("ILPATCH: image base %p is not the DLL's start", (void *)base);
        return 1;
    }

    for (size_t i = 0; i < sizeof(s_patches) / sizeof(s_patches[0]); i++) {
        const il_patch *p = &s_patches[i];
        uint32_t rva;
        if (!find_method(image, p->ns, p->klass, p->method, p->token)) continue;
        memcpy(&rva, base + p->row_off, 4);
        if (rva != p->rva) {
            LOGW("ILPATCH: %s.%s RVA is %#x, expected %#x; skipped", p->klass, p->method,
                 (unsigned)rva, (unsigned)p->rva);
            continue;
        }
        rva = EMPTY_RVA;
        memcpy(base + p->row_off, &rva, 4);
        LOGI("ILPATCH: %s.%s emptied (offline only)", p->klass, p->method);
    }
    return 1;
}
