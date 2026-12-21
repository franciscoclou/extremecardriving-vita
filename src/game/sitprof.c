/* Call-site profiler (development builds only): where libunity's frame
 * goes, below the script level.
 *
 * ux0:data/ecds/sitprof.txt lists call instructions in the libraries'
 * ARM code, one per line: "<lib letter> <hex offset>" (u = libunity,
 * m = libmono), e.g. from scripts/ghidra_lib.sh unity calls <function>.
 * Each listed BL, BLX <imm> or BLX <reg> (any condition) is rewritten as
 * a BL to a trampoline in the library's patch area (the 64 KB in front
 * of its image, in BL range), which calls enter(), the original target,
 * then leave(). On the game thread we add up, per site, the time in the
 * call and the time since the previous event at the same depth (the
 * "gap": inline code and unlisted calls before this one). Every 300
 * frames the sites are logged in address order.
 *
 * A line "i <lib letter> <symbol>" times that library's calls to an
 * imported function instead: its GOT slot is pointed at a trampoline.
 *
 * "v <lib letter> <hex offset>" also logs each call over 5 ms.
 * "allthreads" times calls on every thread, not only the game thread
 * (call totals then mix threads; gaps stay game-thread only).
 * "first <n>" makes the first report come after n frames instead of
 * 300; "after <n>" gives instead one report, in total ms, from install
 * to the end of nativeRender #n (start-up), then the usual ones.
 *
 * Only ARM-mode sites are handled; Thumb sites are refused. Lines that
 * are not one of the three call forms are refused too, so a wrong
 * offset cannot corrupt code or a literal pool by accident. */
#ifndef ECD_RELEASE

#include "game/sitprof.h"
#include "platform/log.h"
#include "platform/platform.h"

#include <kubridge.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SITES 600
#define TRAMP_SZ  0x50
#define MAX_DEPTH 64

typedef struct {
    char lib;
    uint32_t off;              /* site offset in its library */
    uint32_t tgt_off;          /* direct target offset, or 0 */
    const char *import;        /* "i" lines: the imported symbol */
    uintptr_t last_target;     /* indirect: last target seen */
    int varies;                /* indirect: more than one target */
    uint64_t call_us, gap_us;
    uint32_t calls;
    int verbose;               /* "v" lines: log each call over 5 ms */
} site;

static site s_sites[MAX_SITES];
static int s_n;
static SceUID s_game_thread;
static uintptr_t s_base[2], s_size[2];    /* u, m image ranges for naming */

typedef struct { uintptr_t lr; int idx; uint64_t t0; } frame;
static __thread frame t_stack[MAX_DEPTH];
static __thread int t_depth;
static uint64_t s_last[MAX_DEPTH + 1];    /* game thread: last event per depth */
static int s_all_threads;                 /* "allthreads": time calls on every thread */

static inline uint64_t now_us(void) { return sceKernelGetProcessTimeWide(); }

static uintptr_t enter(int idx, uintptr_t lr, uintptr_t target)
{
    int d = t_depth;
    if (d < MAX_DEPTH) {
        uint64_t t = 0;
        site *s = &s_sites[idx];
        int game = sceKernelGetThreadId() == s_game_thread;
        if (game || s_all_threads) {
            t = now_us();
            if (!game) goto timed;
            if (s_last[d]) s->gap_us += t - s_last[d];
            s_last[d + 1] = t;
            if (!s->tgt_off) {
                if (s->last_target && s->last_target != target) s->varies = 1;
                s->last_target = target;
            }
        }
    timed:
        t_stack[d].lr = lr;
        t_stack[d].idx = idx;
        t_stack[d].t0 = t;
    }
    t_depth = d + 1;
    return target;
}

static uintptr_t leave(void)
{
    int d = --t_depth;
    if (d >= MAX_DEPTH) abort();          /* cannot recover the return address */
    frame *f = &t_stack[d];
    if (f->t0) {
        uint64_t t = now_us();
        site *s = &s_sites[f->idx];
        s->call_us += t - f->t0;
        s->calls++;
        if (s->verbose && t - f->t0 > 5000)
            LOGI("SITPROF: %c+%06x call #%u took %.1f ms", s->lib, s->off, s->calls,
                 (t - f->t0) / 1000.0);
        if (sceKernelGetThreadId() == s_game_thread) s_last[d] = t;
    }
    return f->lr;
}

/* Trampoline words; see the layout in make_tramp. */
static void make_tramp(uint32_t *w, int idx, int reg, uintptr_t target)
{
    w[0]  = 0xe92d000f;                                  /* push {r0-r3}       */
    w[1]  = reg >= 0 ? 0xe1a02000 | (uint32_t)reg        /* mov r2, rM         */
                     : 0xe59f203c;                       /* ldr r2, [pc, #0x3c] -> target */
    w[2]  = 0xe1a0100e;                                  /* mov r1, lr         */
    w[3]  = 0xe59f0028;                                  /* ldr r0, [pc, #0x28] -> idx */
    w[4]  = 0xe59fc028;                                  /* ldr r12, [pc, #0x28] -> enter */
    w[5]  = 0xe12fff3c;                                  /* blx r12            */
    w[6]  = 0xe1a0c000;                                  /* mov r12, r0        */
    w[7]  = 0xe8bd000f;                                  /* pop {r0-r3}        */
    w[8]  = 0xe12fff3c;                                  /* blx r12 (the call) */
    w[9]  = 0xe92d000f;                                  /* push {r0-r3}       */
    w[10] = 0xe59fc014;                                  /* ldr r12, [pc, #0x14] -> leave */
    w[11] = 0xe12fff3c;                                  /* blx r12            */
    w[12] = 0xe1a0e000;                                  /* mov lr, r0         */
    w[13] = 0xe8bd000f;                                  /* pop {r0-r3}        */
    w[14] = 0xe12fff1e;                                  /* bx lr              */
    w[15] = (uint32_t)idx;
    w[16] = (uint32_t)(uintptr_t)&enter;
    w[17] = (uint32_t)(uintptr_t)&leave;
    w[18] = (uint32_t)target;
    w[19] = 0;
}

static int patch_import(so_module *mod, char lib, const char *name, uintptr_t *head)
{
    for (uint32_t i = 0; i < mod->num_relplt; i++) {
        const Elf32_Rel *rel = &mod->relplt[i];
        const Elf32_Sym *sym = &mod->dynsym[ELF32_R_SYM(rel->r_info)];
        if (ELF32_R_TYPE(rel->r_info) != R_ARM_JUMP_SLOT || strcmp(mod->dynstr + sym->st_name, name)) continue;
        if (s_n >= MAX_SITES || *head + TRAMP_SZ > mod->patch_base + mod->patch_size) return -4;
        uintptr_t *slot = (uintptr_t *)(mod->load_addr + rel->r_offset);
        site *s = &s_sites[s_n];
        s->lib = lib;
        s->off = rel->r_offset;
        s->import = mod->dynstr + sym->st_name;
        s->tgt_off = 1;   /* not an indirect call site */
        make_tramp((uint32_t *)*head, s_n, -1, *slot);
        kuKernelFlushCaches((void *)*head, TRAMP_SZ);
        *slot = *head;
        *head += TRAMP_SZ;
        s_n++;
        return 0;
    }
    return -6;
}

static int patch_site(so_module *mod, char lib, uint32_t off, uintptr_t *head)
{
    uintptr_t text = mod->text_base, pc = mod->load_addr + off;
    if (pc < text || pc + 4 > text + mod->text_size || (off & 3)) return -1;
    uint32_t ins = *(volatile uint32_t *)pc, cond = ins >> 28;
    uintptr_t target = 0;
    int reg = -1;
    if (cond != 0xf && (ins & 0x0f000000) == 0x0b000000) {           /* BL<c> imm */
        int32_t imm = (int32_t)(ins << 8) >> 6;
        target = pc + 8 + imm;
    } else if (cond == 0xf && (ins & 0x0e000000) == 0x0a000000) {    /* BLX imm -> Thumb */
        int32_t imm = (int32_t)(ins << 8) >> 6;
        target = (pc + 8 + imm + ((ins >> 23) & 2)) | 1;
        cond = 0xe;
    } else if (cond != 0xf && (ins & 0x0ffffff0) == 0x012fff30) {    /* BLX<c> reg */
        reg = ins & 0xf;
        if (reg >= 13) return -2;
    } else {
        return -3;
    }
    if (s_n >= MAX_SITES || *head + TRAMP_SZ > mod->patch_base + mod->patch_size) return -4;
    uintptr_t tr = *head;
    int32_t rel = (int32_t)(tr - (pc + 8));
    if (rel >= (1 << 25) || rel < -(1 << 25)) return -5;
    site *s = &s_sites[s_n];
    s->lib = lib;
    s->off = off;
    s->tgt_off = target ? (uint32_t)((target & ~1u) - mod->load_addr) : 0;
    make_tramp((uint32_t *)tr, s_n, reg, target);
    kuKernelFlushCaches((void *)tr, TRAMP_SZ);
    *(volatile uint32_t *)pc = (cond << 28) | 0x0b000000 | (((uint32_t)rel >> 2) & 0x00ffffff);
    kuKernelFlushCaches((void *)pc, 4);
    *head += TRAMP_SZ;
    s_n++;
    return 0;
}

static uint32_t s_first = 300;
static int s_after = -1;
static uint64_t s_boot;

void ecd_sitprof_install(so_module *unity, so_module *mono)
{
    FILE *f = fopen(DATA_PATH "sitprof.txt", "r");
    char line[128];
    uintptr_t head[2] = { unity->patch_base, mono->patch_base };
    int bad = 0;
    s_game_thread = sceKernelGetThreadId();
    s_boot = now_us();
    s_base[0] = unity->load_addr; s_size[0] = unity->text_size;
    s_base[1] = mono->load_addr;  s_size[1] = mono->text_size;
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char lib;
        unsigned off;
        char name[96];
        if (!strncmp(line, "allthreads", 10)) {
            s_all_threads = 1;
            continue;
        }
        if (sscanf(line, "after %u", &off) == 1) {    /* one report after nativeRender #n */
            s_after = (int)off;
            continue;
        }
        if (sscanf(line, "first %u", &off) == 1) {   /* first report after this many frames */
            s_first = off;
            continue;
        }
        if (line[0] == 'i' && sscanf(line, "i %c %95s", &lib, name) == 2) {
            so_module *m = lib == 'u' ? unity : lib == 'm' ? mono : NULL;
            int rc = m ? patch_import(m, lib, strdup(name), &head[lib == 'm']) : -7;
            if (rc < 0 && bad++ < 20) LOGW("SITPROF: import %c %s not hooked (%d)", lib, name, rc);
            continue;
        }
        int verbose = 0;
        if (line[0] == 'v' && line[1] == ' ') {          /* "v <lib> <off>": per-call log */
            verbose = 1;
            memmove(line, line + 2, strlen(line + 2) + 1);
        }
        if (line[0] == '#' || sscanf(line, " %c %x", &lib, &off) != 2) continue;
        so_module *m = lib == 'u' ? unity : lib == 'm' ? mono : NULL;
        if (!m) continue;
        int rc = patch_site(m, lib, off, &head[lib == 'm']);
        if (rc >= 0) s_sites[s_n - 1].verbose = verbose;
        if (rc < 0 && bad++ < 20) LOGW("SITPROF: %c+%x not patched (%d)", lib, off, rc);
    }
    fclose(f);
    LOGI("SITPROF: %d call sites hooked, %d refused", s_n, bad);
}

static int by_site(const void *a, const void *b)
{
    const site *x = a, *y = b;
    if (x->lib != y->lib) return x->lib - y->lib;
    if (!x->import != !y->import) return x->import ? 1 : -1;
    return x->off < y->off ? -1 : x->off > y->off;
}

/* Runtime experiments (ux0:data/ecds/tweaks.txt, one word a line),
 * applied once at frame 60:
 *   batch    turn dynamic batching back on (patches.c turns it off) */
static void apply_tweaks(void)
{
    FILE *f = fopen(DATA_PATH "tweaks.txt", "r");
    char w[64];
    uint8_t *(*settings)(void) = (uint8_t *(*)(void))(s_base[0] + 0x283de8);
    uint8_t *st = settings();
    LOGI("TWEAK: settings %p bytes 0x40..0x47: %02x %02x %02x %02x %02x %02x %02x %02x", st,
         st[0x40], st[0x41], st[0x42], st[0x43], st[0x44], st[0x45], st[0x46], st[0x47]);
    if (!f) return;
    while (fscanf(f, "%63s", w) == 1) {
        if (!strcmp(w, "batch")) {
            st[0x43] = 1;
            LOGI("TWEAK: dynamic batching on");
        } else {
            LOGW("TWEAK: unknown '%s'", w);
        }
    }
    fclose(f);
}

static void report(uint32_t frames, uint64_t t, uint64_t start)
{
    static site *sorted;
    if (!sorted) sorted = malloc(sizeof(site) * MAX_SITES);
    if (!sorted) return;
    memcpy(sorted, s_sites, sizeof(site) * s_n);
    qsort(sorted, s_n, sizeof(site), by_site);
    LOGI("SITPROF: %u frames, %.2f ms/frame", frames, (t - start) / 1000.0 / frames);
    for (int i = 0; i < s_n; i++) {
        site *s = &sorted[i];
        double c = s->call_us / 1000.0 / frames, g = s->gap_us / 1000.0 / frames;
        if (c < 0.05 && g < 0.05) continue;
        char tgt[40];
        if (s->import) snprintf(tgt, sizeof(tgt), "import %s", s->import);
        else if (s->tgt_off) snprintf(tgt, sizeof(tgt), "%x", s->tgt_off);
        else {
            int k = s->lib == 'm';
            uintptr_t a = s->last_target & ~1u;
            if (a >= s_base[k] && a < s_base[k] + s_size[k])
                snprintf(tgt, sizeof(tgt), "*%x%s", (unsigned)(a - s_base[k]), s->varies ? "+" : "");
            else
                snprintf(tgt, sizeof(tgt), "*abs %08x%s", (unsigned)a, s->varies ? "+" : "");
        }
        LOGI("SITPROF: %c+%06x -> %-14s call %6.2f ms/f  gap-before %6.2f  %5.1f calls/f",
             s->lib, s->off, tgt, c, g, (double)s->calls / frames);
    }
    for (int i = 0; i < s_n; i++) {
        s_sites[i].call_us = s_sites[i].gap_us = 0;
        s_sites[i].calls = 0;
        s_sites[i].varies = 0;
    }
}

static uint32_t s_frames;
static uint64_t s_start;

/* Main loop, after each nativeRender: with "after <n>" in sitprof.txt,
 * one report covering boot up to and including nativeRender #n. */
void ecd_sitprof_main_frame(unsigned frame)
{
    if (!s_n || s_after < 0 || frame != (unsigned)s_after) return;
    uint64_t t = now_us();
    report(1, t, s_boot);               /* totals, in ms */
    s_frames = 0;
    s_start = t;
    s_after = -1;
}

void ecd_sitprof_frame(void)
{
    static uint32_t total;
    if (++total == 60 && s_base[0]) apply_tweaks();
    if (!s_n) return;
    uint64_t t = now_us();
    if (!s_start) s_start = t;
    if (s_after >= 0) return;           /* waiting for the main-loop report */
    if (++s_frames < s_first) return;
    s_first = 300;
    report(s_frames, t, s_start);
    s_frames = 0;
    s_start = t;
}

#endif
