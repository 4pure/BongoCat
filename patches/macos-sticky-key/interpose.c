#ifdef __APPLE__
#include "bongo_cat/platform.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <sys/mman.h>

bool stickyfix_macos_input_start(BongoCatPlatform *platform, BongoCatError *error);
void stickyfix_macos_input_stop(BongoCatPlatform *platform);
bool stickyfix_macos_input_supported(void);

bool stickyfix_platform_dynamic_hit_supported(void) {
    return stickyfix_macos_input_supported();
}

/* Same-image calls bypass DYLD_INTERPOSE; patch the host entrypoints instead. */
static bool patch_entrypoint(void *target, void *replacement) {
    if (!target || !replacement) return false;
    uintptr_t page = (uintptr_t)target & ~(uintptr_t)0x3fff;
    kern_return_t kr = vm_protect(mach_task_self(), page, 0x4000, false,
        VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
    if (kr != KERN_SUCCESS) {
        kr = vm_protect(mach_task_self(), page, 0x4000, false,
            VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
    }
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "stickyfix: vm_protect failed (%d) for %p\n", kr, target);
        return false;
    }

    uint32_t *code = (uint32_t *)target;
    /* LDR X16, #8 ; BR X16 ; .quad replacement */
    code[0] = 0x58000050u;
    code[1] = 0xD61F0200u;
    memcpy(code + 2, &replacement, sizeof(replacement));
    sys_icache_invalidate(target, 16);

    kr = vm_protect(mach_task_self(), page, 0x4000, false,
        VM_PROT_READ | VM_PROT_EXECUTE);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "stickyfix: restore RX failed (%d)\n", kr);
        return false;
    }
    return true;
}

__attribute__((constructor))
static void stickyfix_install(void) {
    void *start = dlsym(RTLD_DEFAULT, "bongo_cat_macos_input_start");
    void *stop = dlsym(RTLD_DEFAULT, "bongo_cat_macos_input_stop");
    void *hit = dlsym(RTLD_DEFAULT, "bongo_cat_platform_dynamic_hit_supported");

    bool ok_start = patch_entrypoint(start, (void *)stickyfix_macos_input_start);
    bool ok_stop = patch_entrypoint(stop, (void *)stickyfix_macos_input_stop);
    bool ok_hit = hit &&
        patch_entrypoint(hit, (void *)stickyfix_platform_dynamic_hit_supported);

    fprintf(stderr,
        "stickyfix: install start=%s stop=%s hit=%s (start=%p stop=%p)\n",
        ok_start ? "ok" : "fail",
        ok_stop ? "ok" : "fail",
        ok_hit ? "ok" : "fail",
        start, stop);
}
#endif
