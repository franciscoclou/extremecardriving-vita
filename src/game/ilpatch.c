/* C# methods replaced before they run: online-only ones emptied, and the
 * Google Play receipt check of the free shop.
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
 *   Admob_Universal.Init, Heyzap_Controller.Init (from Ads.Awake): the
 *     ad SDKs, through Java plugins we do not have.
 *
 * How: each method's MethodDef row gets the RVA of an existing body in
 * the same assembly ("ret", or "ldc.i4.1; ret" for a bool that must be
 * true), so Mono compiles that instead. Nothing is written to files: the
 * rows are patched in Mono's in-memory copy of the DLL, located from the
 * IL address of that stock method. Every value is checked against
 * the 4.17.6 assembly (make_game_data.py checks its SHA-256) before
 * anything is written; a mismatch skips the patch. Must run before the
 * methods are first compiled (Mono caches a method's header).
 *
 * One body is rewritten in place instead (s_bodies): the coroutine that
 * asks NTP servers for the time (InternetTimeUtility.GetNetworkTime)
 * now just stores DateTime.UtcNow, the Vita's clock. Without a time from
 * "the internet" the store showed CONNECTION FAIL, daily and hourly
 * rewards never unlocked, and each round of failed DNS lookups cost the
 * game thread time, forever (it retries). */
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

/* Each assembly is located from one stock method whose body we know
 * (tiny header + code); that method's body is also the replacement. */
typedef struct {
    const char *image, *ns, *klass, *method;
    uint32_t token, rva, code_off;    /* code_off: file offset of the code byte */
    uint8_t hdr, op;                  /* tiny header and first opcode */
} il_anchor;

enum { A_EMPTY, A_TRUE };
static const il_anchor s_anchors[] = {
    /* Assembly-CSharp.dll of 4.17.6 (2654720 bytes): "ret" */
    [A_EMPTY] = { "Assembly-CSharp", "Amazon.Runtime", "AmazonServiceClient", "Initialize",
                  0x060000c2u, 0x00004450u, 0x00002651u, 0x06, 0x2a },
    /* Assembly-CSharp-firstpass.dll of 4.17.6 (599040 bytes): "ldc.i4.1; ret" */
    [A_TRUE]  = { "Assembly-CSharp-firstpass", "Crosstales.BadWord", "CapitalizationFilter", "Ready",
                  0x0600026fu, 0x0000ba4cu, 0x00009c4du, 0x0a, 0x17 },
};

typedef struct {
    int anchor;                       /* whose assembly, and whose body to use */
    const char *ns, *klass, *method;
    int nparams;
    uint32_t token;
    uint32_t row_off;                 /* file offset of the MethodDef row (RVA is its first column) */
    uint32_t rva;                     /* original RVA */
    const char *why;
} il_patch;

static const il_patch s_patches[] = {
    { A_EMPTY, "", "RemoteConfiguration", "RequestConfigurationFile", 0,
      0x06003cbfu, 0x0017091au, 0x000e3bc4u, "offline only" },
    { A_EMPTY, "Amazon", "UnityInitializer", "Awake", 0,
      0x060009fdu, 0x00137776u, 0x0001daf4u, "offline only" },
    /* Ads.Init: the AdMob and Heyzap SDKs, through Java we do not have. */
    { A_EMPTY, "", "Admob_Universal", "Init", 0,
      0x06003b17u, 0x0016eb4au, 0x000dc7d4u, "offline only" },
    { A_EMPTY, "", "Heyzap_Controller", "Init", 0,
      0x06002c0bu, 0x0015dc72u, 0x0007d6f8u, "offline only" },
    /* Revenue analytics, the last step of BillingManager.onPurchased
     * (after the credits): throws a NullReferenceException offline. */
    { A_EMPTY, "", "ManagerAnalytics", "FireIAPPurchased", 4,
      0x06003d75u, 0x001715e6u, 0x000e65b0u, "offline only" },
    /* The free shop (jni/unity_jni.c, UniBill): our receipts carry no
     * Google signature, so the RSA check always passes. */
    { A_TRUE, "Unibill.Impl", "GooglePlayBillingService", "verifyReceipt", 1,
      0x060008ceu, 0x0004ff6cu, 0x0002cffcu, "free shop" },
};

/* A method body replaced in place: header and code written over the
 * original (which is longer), after checking its first bytes. */
typedef struct {
    int anchor;
    const char *what;
    uint32_t off;                     /* file offset of the method header */
    uint8_t old[16];                  /* original header + first code bytes */
    uint8_t len;                      /* bytes of new[] */
    uint8_t new_[32];
    const char *why;
} il_body;

static const il_body s_bodies[] = {
    /* <GetNetworkTime>c__Iterator51.MoveNext (0x0600449f, RVA 0x100148):
     * fat header, 901 bytes of code with a try/catch. New body (tiny
     * header; Mono rejected the same code under a fat one):
     *   ldarg.0; ldc.i4.m1; stfld $PC                  (0x04002a39)
     *   ldarg.0; ldfld <>f__this                       (0x04002a3c)
     *   call DateTime.get_UtcNow                       (0x0a00001e)
     *   newobj Nullable<DateTime>::.ctor(DateTime)     (0x0a000351)
     *   stfld InternetTimeUtility.dateStatic           (0x0400243d)
     *   ldc.i4.0; ret                                  (no more steps)
     * UpdateTimeFromInternet then finds dateStatic set, adopts it and
     * fires OnInternetTimeIsReady, as after a real NTP answer. */
    { A_EMPTY, "InternetTimeUtility.<GetNetworkTime>c__Iterator51.MoveNext", 0x000fe348u,
      { 0x1b, 0x30, 0x1b, 0x00, 0x85, 0x03, 0x00, 0x00, 0x34, 0x08, 0x00, 0x11,
        0x02, 0x7b, 0x39, 0x2a },
      1 + 30,
      { (30 << 2) | 0x02,                                   /* tiny header: 30 bytes of code */
        0x02, 0x15, 0x7d, 0x39, 0x2a, 0x00, 0x04,
        0x02, 0x7b, 0x3c, 0x2a, 0x00, 0x04,
        0x28, 0x1e, 0x00, 0x00, 0x0a,
        0x73, 0x51, 0x03, 0x00, 0x0a,
        0x7d, 0x3d, 0x24, 0x00, 0x04,
        0x16, 0x2a },
      "the Vita's clock instead of NTP" },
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

static void *find_method(void *image, const char *ns, const char *klass, const char *name,
                         int nparams, uint32_t token)
{
    void *k = s_class_from_name(image, ns, klass);
    void *m = k ? s_method_from_name(k, name, nparams) : NULL;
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

/* The raw image of an anchor's assembly, from its method's IL address,
 * or NULL. */
static uint8_t *anchor_base(const il_anchor *an, void **image_out)
{
    void *image = s_image_loaded(an->image);
    *image_out = image;
    if (!image) return NULL;
    void *m = find_method(image, an->ns, an->klass, an->method, 0, an->token);
    if (!m) return NULL;
    void *hdr = s_method_header(m);
    uint32_t size = 0, max_stack = 0;
    const uint8_t *code = hdr ? s_header_code(hdr, &size, &max_stack) : NULL;
    if (!code || code[0] != an->op || code[-1] != an->hdr || size != (uint32_t)(an->hdr >> 2)) {
        LOGW("ILPATCH: %s.%s body not as expected (%p, size %u)", an->klass, an->method,
             (const void *)code, (unsigned)size);
        return NULL;
    }
    uint8_t *base = (uint8_t *)(code - an->code_off);
    if (base[0] != 'M' || base[1] != 'Z') {
        LOGW("ILPATCH: %s image base %p is not the DLL's start", an->image, (void *)base);
        return NULL;
    }
    return base;
}

int ecd_ilpatch_apply(void)
{
    static int tries;
    if (!s_image_loaded || !s_class_from_name || !s_method_from_name || !s_method_token ||
        !s_method_header || !s_header_code) {
        LOGW("ILPATCH: libmono API missing");
        return 1;
    }
    enum { N_ANCHORS = sizeof(s_anchors) / sizeof(s_anchors[0]) };
    static int done[N_ANCHORS];
    void *image[N_ANCHORS];
    uint8_t *base[N_ANCHORS];
    int pending = 0;
    tries++;
    /* Each assembly as soon as it is loaded: its patches must be in before
     * its methods are first compiled. */
    for (int i = 0; i < N_ANCHORS; i++) {
        base[i] = NULL;
        if (done[i]) continue;
        if (!s_image_loaded(s_anchors[i].image)) {
            if (tries < 10) { pending = 1; continue; }
            LOGW("ILPATCH: %s not loaded after %d frames; not patched", s_anchors[i].image, tries);
            done[i] = 1;
            continue;
        }
        base[i] = anchor_base(&s_anchors[i], &image[i]);
        done[i] = 1;
    }

    for (size_t i = 0; i < sizeof(s_patches) / sizeof(s_patches[0]); i++) {
        const il_patch *p = &s_patches[i];
        uint8_t *b = base[p->anchor];
        uint32_t rva;
        if (!b) continue;
        if (!find_method(image[p->anchor], p->ns, p->klass, p->method, p->nparams, p->token)) continue;
        memcpy(&rva, b + p->row_off, 4);
        if (rva != p->rva) {
            LOGW("ILPATCH: %s.%s RVA is %#x, expected %#x; skipped", p->klass, p->method,
                 (unsigned)rva, (unsigned)p->rva);
            continue;
        }
        rva = s_anchors[p->anchor].rva;
        memcpy(b + p->row_off, &rva, 4);
        LOGI("ILPATCH: %s.%s replaced by %s.%s (%s)", p->klass, p->method,
             s_anchors[p->anchor].klass, s_anchors[p->anchor].method, p->why);
    }

    for (size_t i = 0; i < sizeof(s_bodies) / sizeof(s_bodies[0]); i++) {
        const il_body *bd = &s_bodies[i];
        uint8_t *b = base[bd->anchor];
        if (!b) continue;
        if (memcmp(b + bd->off, bd->old, sizeof(bd->old)) != 0) {
            LOGW("ILPATCH: %s body not as expected; skipped", bd->what);
            continue;
        }
        memcpy(b + bd->off, bd->new_, bd->len);
        LOGI("ILPATCH: %s rewritten (%s)", bd->what, bd->why);
    }
    return !pending;
}
