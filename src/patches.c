/* Patches to the game's libraries at fixed addresses.
 *
 * Every patch names the library, the address (its own virtual address,
 * as in docs/RE_NOTES.md), the original instruction, and checks that
 * preimage before writing. All of them are for com.aim.racing 4.17.6
 * (versionCode 20070, armeabi-v7a); make_game_data.py's SHA-256 check is
 * what keeps them valid.
 */

#include "patches.h"

#include "android/mono_gc_vita.h"
#include "platform/log.h"

#include <stdint.h>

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

int ecd_patch_libmono(const so_module *mono)
{
    int failed = 0;

    /* libmono+0x113104 mono_arch_flush_icache(code, size): a raw Linux
     * cacheflush syscall (svc #0 at 0x113148, r7 = 0xf0002) that the
     * Vita does not have. Original: push {r4, r7, fp}. Replaced by a
     * jump to kuKernelFlushCaches through bs_mono_flush_icache. */
    failed += hook_checked(mono, 0x113104, 0xe92d0890,
                           (void *)&bs_mono_flush_icache, "mono_arch_flush_icache") < 0;

    so_flush_caches(mono);
    return failed ? -1 : 0;
}
