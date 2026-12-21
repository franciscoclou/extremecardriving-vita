/* Mono JIT settings.
 *
 * libunity calls mono_set_defaults(verbose, opts) before the JIT starts;
 * opts is a bit set of Mono 2.x optimizations, in this libmono's order:
 *   0 peephole  1 branch   2 inline  3 cfold    4 consprop  5 copyprop
 *   6 deadce    7 linears  8 cmov    9 shared  10 sched    11 intrins
 *  12 tailc    13 loop    14 fcmov  15 leaf    16 aot      17 precomp
 *  18 abcrem   19 ssapre  20 exception 21 ssa  22 treeprop 23 sse2
 *  24 gshared  25 simd
 * Our import table wins over libmono's exports, so this sits between.
 * Development builds read "or <hex> andnot <hex>" from
 * ux0:data/ecds/mono_opts.txt to try other sets. */
#include "android/mono_tune.h"
#include "game/jitwarm.h"
#include "platform/log.h"
#include "platform/platform.h"
#ifndef ECD_RELEASE
#include "game/monoprof.h"
#endif

#include <stdint.h>
#include <stdio.h>

typedef void (*set_defaults_fn)(int verbose, uint32_t opts);
static set_defaults_fn s_real;
static void *(*s_sym)(const char *name);

void ecd_mono_tune_bind(void *(*sym)(const char *name))
{
    s_sym = sym;
    s_real = (set_defaults_fn)sym("mono_set_defaults");
}

void ecd_mono_set_defaults(int verbose, uint32_t opts)
{
    uint32_t in = opts;
#ifndef ECD_RELEASE
    FILE *f = fopen(DATA_PATH "mono_opts.txt", "r");
    if (f) {
        unsigned or_ = 0, andnot = 0;
        if (fscanf(f, " or %x andnot %x", &or_, &andnot) == 2)
            opts = (opts | or_) & ~andnot;
        fclose(f);
    }
    if (s_sym) ecd_monoprof_install(s_sym);   /* before the runtime starts */
#endif
    ecd_jitwarm_install();                        /* before the runtime starts */
    LOGI("mono_set_defaults(verbose %d, opts %#x) -> opts %#x", verbose, (unsigned)in, (unsigned)opts);
    if (s_real) s_real(verbose, opts);
}
