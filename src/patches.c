/* Patches to the game's libraries at fixed addresses.
 *
 * Every patch names the library, the address (its own virtual address,
 * as in docs/RE_NOTES.md), the original instruction, and checks that
 * preimage before writing. All of them are for com.aim.racing 4.17.6
 * (versionCode 20070, armeabi-v7a); make_game_data.py's SHA-256 check is
 * what keeps them valid.
 */

#include "patches.h"
#include "game/cull.h"

#include "android/mono_gc_vita.h"
#include "platform/log.h"
#include "platform/platform.h"

#include <psp2/kernel/threadmgr.h>
#include <stdint.h>
#include <stdio.h>

/* Hook `addr` to `dst` if the word there is still `preimage`. */
static int hook_checked(const so_module *mod, uint32_t addr, uint32_t preimage,
                        void *dst, const char *what)
{
    uint32_t *p = (uint32_t *)(mod->load_addr + addr);
    if (*p != preimage) {
        LOGE("patch %s: %s+%#x is %08x, expected %08x; not applied",
             what, mod->soname, (unsigned)addr, (unsigned)*p, (unsigned)preimage);
        return -1;
    }
    hook_addr((uintptr_t)p, (uintptr_t)dst);
    LOGI("patch %s: %s+%#x -> %p", what, mod->soname, (unsigned)addr, dst);
    return 0;
}

/* Replace the word at `addr` if it is still `preimage`. */
static int write_checked(const so_module *mod, uint32_t addr, uint32_t preimage, uint32_t insn,
                         const char *what)
{
    volatile uint32_t *p = (volatile uint32_t *)(mod->load_addr + addr);
    if (*p != preimage) {
        LOGE("patch %s: %s+%#x is %08x, expected %08x; not applied",
             what, mod->soname, (unsigned)addr, (unsigned)*p, (unsigned)preimage);
        return -1;
    }
    *p = insn;
    return 0;
}

#define ARM_NOP 0xe1a00000u   /* mov r0, r0 */

int ecd_patch_libmono(const so_module *mono)
{
    int failed = 0;

    /* libmono+0x113104 mono_arch_flush_icache(code, size): a raw Linux
     * cacheflush syscall (svc #0 at 0x113148, r7 = 0xf0002) that the
     * Vita does not have. Original: push {r4, r7, fp}. Replaced by a
     * jump to kuKernelFlushCaches through bs_mono_flush_icache. */
    failed += hook_checked(mono, 0x113104, 0xe92d0890,
                           (void *)&bs_mono_flush_icache, "mono_arch_flush_icache") < 0;

    /* libmono+0x3b22e0 (.data) is Boehm's GC_free_space_divisor, 3, read
     * by min_bytes_allocd (0x2bcb30): a collection starts once about
     * (roots + live heap) / divisor bytes were allocated since the last.
     * While driving that was ~1 MB, a 28 ms stop every ~10 s, the cost
     * mostly scanning libunity's 1.7 MB of .data/.bss. With 1 the pauses
     * are as long but about three times rarer, for a few MB more heap.
     * The threshold can then outrun allocation and never be reached:
     * mono_gc_vita_frame caps the bytes allocated between collections.
     * GC_time_limit (50) follows it at 0x3b22e4. */
    if (*(volatile uint32_t *)(mono->load_addr + 0x3b22e4) != 50) {
        LOGE("patch GC_free_space_divisor: GC_time_limit not where expected");
        failed++;
    } else {
        failed += write_checked(mono, 0x3b22e0, 3, 1, "GC_free_space_divisor") < 0;
    }

    so_flush_caches(mono);
    return failed ? -1 : 0;
}

int ecd_unity_disable_dynamic_batching(const so_module *unity)
{
    /* libunity+0x283de8 is GetManagerFromContext(10), the BuildSettings
     * (push {fp, lr}; mov r0, #10; bl ...). Its byte at +0x43 is
     * enableDynamicBatching, read by the batch renderer FUN_0018970c.
     * Dynamic batching transforms small meshes' vertices on the CPU every
     * frame; at 444 MHz that cost ~1.3 ms a frame more than the extra
     * ~13 draw calls it saves (measured driving, 2026-12-21). */
    const uint32_t *f = (const uint32_t *)(unity->load_addr + 0x283de8);
    if (f[0] != 0xe92d4800 || f[1] != 0xe3a0000a) {
        LOGE("patch dynamic batching: %s+0x283de8 is %08x %08x; not applied",
             unity->soname, (unsigned)f[0], (unsigned)f[1]);
        return -1;
    }
    uint8_t *settings = ((uint8_t *(*)(void))(uintptr_t)f)();
    if (!settings || settings[0x43] > 1) {
        LOGE("patch dynamic batching: unexpected BuildSettings %p", settings);
        return -1;
    }
    settings[0x43] = 0;
    LOGI("patch dynamic batching: off (BuildSettings %p)", settings);
    return 0;
}

/* libunity+0x2f6424: PersistentManager "has objects to integrate"
 * (lock +0x8c, list head +0xf4 != itself, unlock). Its only caller is
 * the level-load wait loop FUN_0029f910, which sleeps 20 ms when this
 * is false and otherwise loops straight back into integration: during
 * the first level load it spun 745,000 times, 7.7 s of CPU in 8 s, for
 * nothing, since the loading thread (another core) is the critical
 * path. Same logic here plus a 200 us sleep when it is true: the same
 * 8.0 s load with 2.8 s of game-thread CPU (Vita, 2026-12-21).
 * Development builds take another value from loadspin.txt. */
typedef void (*mutex_fn)(void *);
static mutex_fn s_pm_lock, s_pm_unlock;
static int s_integrate_sleep_us = 200;
static uint32_t s_integrate_calls;

static int has_objects_to_integrate(uint8_t *pm)
{
    s_pm_lock(pm + 0x8c);
    void *head = *(void **)(pm + 0xf4);
    s_pm_unlock(pm + 0x8c);
    int r = head != (void *)(pm + 0xf4);
    s_integrate_calls++;
    if (r && s_integrate_sleep_us) sceKernelDelayThread(s_integrate_sleep_us);
    return r;
}

uint32_t ecd_unity_integrate_polls(void) { return s_integrate_calls; }


int ecd_patch_libunity(const so_module *unity)
{
    s_pm_lock = (mutex_fn)(unity->load_addr + 0x319a78);
    s_pm_unlock = (mutex_fn)(unity->load_addr + 0x319a68);
#ifndef ECD_RELEASE
    FILE *f = fopen(DATA_PATH "loadspin.txt", "r");
    if (f) {
        if (fscanf(f, "%d", &s_integrate_sleep_us) != 1) s_integrate_sleep_us = 200;
        fclose(f);
    }
    LOGI("patch: integrate-poll sleep %d us", s_integrate_sleep_us);
#endif
    int failed = hook_checked(unity, 0x2f6424, 0xe92d4070, (void *)&has_objects_to_integrate,
                              "HasObjectsToIntegrate") < 0;

    /* libunity+0x3a4750 and +0x3a4778: the GLES draw (FUN_003a444c)
     * calls gettimeofday before and after every glDrawElements, only to
     * add the difference to a draw-time statistic. Ours costs ~1 us, so
     * ~0.13 ms a frame driving. Both "bl gettimeofday@plt" (r0 and r1
     * are reloaded right after) become NOPs; the statistic stays 0. */
    failed += write_checked(unity, 0x3a4750, 0xebf2c11d, ARM_NOP, "draw timing (before)") < 0;
    failed += write_checked(unity, 0x3a4780, 0xebf2c111, ARM_NOP, "draw timing (after)") < 0;
    /* Multithreaded rendering. libunity+0x2a4498 reads PlayerSettings
     * m_MobileMTRendering (+0x75) for the device creation at 0x1fa814,
     * its only caller. Returning 1 makes Unity create a GfxDeviceClient
     * and run the GLES2 device on its UnityGfxDeviceWorker thread.
     * Original: ldrb r0, [r0, #0x75]. */
    failed += write_checked(unity, 0x2a4498, 0xe5d00075, 0xe3a00001 /* mov r0, #1 */,
                            "MT rendering") < 0;
    /* libunity+0x10fff0: frustum and layer test of every renderer for
     * every camera (game/cull.c). Original: push {r4-r11, lr}. */
    ecd_cull_bind(unity->load_addr);
    failed += hook_checked(unity, 0x10fff0, 0xe92d4ff0, (void *)&ecd_cull, "camera culling") < 0;
    so_flush_caches(unity);
    return failed ? -1 : 0;
}
