#ifdef __APPLE__
/*
 * Sticky-key fix: rebind the main binary's CGEventTapCreate import to a wrapper
 * that synthesizes missing key-ups (tap-disable flush + OS key-state reconcile).
 *
 * Avoid DYLD_INTERPOSE: on current dyld it hides the real symbol from dlsym.
 * Avoid patching BongoCat __TEXT: code-signing keeps executing the signed pages.
 */
#include <ApplicationServices/ApplicationServices.h>
#include <CoreFoundation/CoreFoundation.h>

#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach/mach.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

enum {
    STICKYFIX_KEY_CAP = 256,
    STICKYFIX_RECONCILE_INTERVAL_MS = 25,
    STICKYFIX_RECONCILE_GRACE_MS = 50,
    STICKYFIX_SLEEP_GAP_S = 2,
    STICKYFIX_ORPHAN_SWEEP_TICKS = 200, /* ~5s at 25ms */
    STICKYFIX_CAPSLOCK_CODE = 57
};

typedef CFMachPortRef (*RealCGEventTapCreateFn)(
    CGEventTapLocation, CGEventTapPlacement, CGEventTapOptions, CGEventMask,
    CGEventTapCallBack, void *);

typedef struct StickyTap {
    CGEventTapCallBack original;
    void *userdata;
    CFMachPortRef tap;
    CFRunLoopTimerRef timer;
    bool key_down[STICKYFIX_KEY_CAP];
    CFAbsoluteTime changed_at[STICKYFIX_KEY_CAP];
} StickyTap;

static StickyTap g_sticky;
static volatile bool g_active = false;
static RealCGEventTapCreateFn g_real_create = NULL;
static CFAbsoluteTime g_last_timer_fire = 0;
static unsigned g_timer_ticks = 0;

static void stickyfix_log(const char *msg) {
    fprintf(stderr, "stickyfix: %s\n", msg);
    fflush(stderr);
}

static CFAbsoluteTime now_abs(void) {
    return CFAbsoluteTimeGetCurrent();
}

static bool key_physically_down(CGKeyCode code) {
    return CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, code) ||
        CGEventSourceKeyState(kCGEventSourceStateHIDSystemState, code);
}

static void remember(StickyTap *state, CGKeyCode code, bool down) {
    if ((unsigned)code >= STICKYFIX_KEY_CAP) return;
    state->key_down[code] = down;
    state->changed_at[code] = now_abs();
}

static void emit_key_up(StickyTap *state, CGEventTapProxy proxy, CGKeyCode code) {
    if (!state || !state->original || (unsigned)code >= STICKYFIX_KEY_CAP) return;
    if (!state->key_down[code]) return;
    state->key_down[code] = false;
    state->changed_at[code] = now_abs();
    CGEventRef up = CGEventCreateKeyboardEvent(NULL, code, false);
    if (!up) return;
    state->original(proxy, kCGEventKeyUp, up, state->userdata);
    CFRelease(up);
}

static void release_all(StickyTap *state, CGEventTapProxy proxy) {
    if (!state) return;
    for (unsigned code = 0; code < STICKYFIX_KEY_CAP; ++code) {
        if (state->key_down[code]) emit_key_up(state, proxy, (CGKeyCode)code);
    }
}

static void reconcile(StickyTap *state, CGEventTapProxy proxy) {
    if (!state) return;
    CFAbsoluteTime now = now_abs();
    const CFAbsoluteTime grace = STICKYFIX_RECONCILE_GRACE_MS / 1000.0;
    for (unsigned code = 0; code < STICKYFIX_KEY_CAP; ++code) {
        if (!state->key_down[code] || code == STICKYFIX_CAPSLOCK_CODE) continue;
        if (now - state->changed_at[code] < grace) continue;
        if (key_physically_down((CGKeyCode)code)) continue;
        emit_key_up(state, proxy, (CGKeyCode)code);
    }
}

/* When our tracker lost a key but BongoCat still holds an overlay, edge-deduped
 * KeyUp is safe: stock input_edge no-ops if already up. */
static void orphan_sweep(StickyTap *state, CGEventTapProxy proxy) {
    if (!state || !state->original) return;
    for (unsigned code = 0; code < STICKYFIX_KEY_CAP; ++code) {
        if (code == STICKYFIX_CAPSLOCK_CODE) continue;
        if (key_physically_down((CGKeyCode)code)) continue;
        if (!state->key_down[code]) {
            CGEventRef up = CGEventCreateKeyboardEvent(NULL, (CGKeyCode)code, false);
            if (!up) continue;
            state->original(proxy, kCGEventKeyUp, up, state->userdata);
            CFRelease(up);
        } else {
            emit_key_up(state, proxy, (CGKeyCode)code);
        }
    }
}

static void timer_cb(CFRunLoopTimerRef timer, void *info) {
    (void)timer;
    StickyTap *state = (StickyTap *)info;
    if (!state || !g_active) return;

    CFAbsoluteTime now = now_abs();
    /* Sleep/wake (or a stalled runloop) often drops key-ups without a tap-disable
     * callback. Flush aggressively when the timer gap is large. */
    if (g_last_timer_fire > 0 &&
        (now - g_last_timer_fire) >= (CFAbsoluteTime)STICKYFIX_SLEEP_GAP_S) {
        stickyfix_log("timer gap flush (sleep/wake or stall)");
        release_all(state, NULL);
        orphan_sweep(state, NULL);
    }
    g_last_timer_fire = now;

    reconcile(state, NULL);
    if ((++g_timer_ticks % STICKYFIX_ORPHAN_SWEEP_TICKS) == 0)
        orphan_sweep(state, NULL);

    if (state->tap && !CGEventTapIsEnabled(state->tap)) {
        stickyfix_log("re-enabling disabled event tap");
        CGEventTapEnable(state->tap, true);
    }
}

static CGEventRef sticky_tap_cb(CGEventTapProxy proxy, CGEventType type,
    CGEventRef event, void *userdata) {
    StickyTap *state = (StickyTap *)userdata;
    if (!state || !state->original) return event;

    if (type == kCGEventTapDisabledByTimeout ||
        type == kCGEventTapDisabledByUserInput) {
        release_all(state, proxy);
        memset(state->key_down, 0, sizeof(state->key_down));
        memset(state->changed_at, 0, sizeof(state->changed_at));
        if (state->tap) CGEventTapEnable(state->tap, true);
        return state->original(proxy, type, event, state->userdata);
    }

    CGEventRef result = state->original(proxy, type, event, state->userdata);

    if (type == kCGEventKeyDown || type == kCGEventKeyUp) {
        CGKeyCode code = (CGKeyCode)CGEventGetIntegerValueField(event,
            kCGKeyboardEventKeycode);
        remember(state, code, type == kCGEventKeyDown);
    } else if (type == kCGEventFlagsChanged) {
        CGKeyCode code = (CGKeyCode)CGEventGetIntegerValueField(event,
            kCGKeyboardEventKeycode);
        CGEventFlags flags = CGEventGetFlags(event);
        CGEventFlags mask = 0;
        if (code == 56 || code == 60) mask = kCGEventFlagMaskShift;
        else if (code == 59 || code == 62) mask = kCGEventFlagMaskControl;
        else if (code == 58 || code == 61) mask = kCGEventFlagMaskAlternate;
        else if (code == 54 || code == 55) mask = kCGEventFlagMaskCommand;
        else if (code == 57) mask = kCGEventFlagMaskAlphaShift;
        if (mask) remember(state, code, (flags & mask) != 0);
    }

    return result;
}

static CFMachPortRef sticky_CGEventTapCreate(
    CGEventTapLocation tap,
    CGEventTapPlacement place,
    CGEventTapOptions options,
    CGEventMask eventsOfInterest,
    CGEventTapCallBack callback,
    void *userInfo) {
    /* Guard against the old DYLD_INTERPOSE failure mode (real == wrapper →
     * infinite recursion → Bus Error). */
    if (!g_real_create ||
        g_real_create == (RealCGEventTapCreateFn)&sticky_CGEventTapCreate) {
        stickyfix_log("refusing CGEventTapCreate: real symbol missing/recursive");
        return NULL;
    }

    CGEventMask key_bits = CGEventMaskBit(kCGEventKeyDown) |
        CGEventMaskBit(kCGEventKeyUp) | CGEventMaskBit(kCGEventFlagsChanged);
    bool wrap = callback && (eventsOfInterest & key_bits) != 0;
    if (!wrap) {
        return g_real_create(tap, place, options, eventsOfInterest, callback, userInfo);
    }

    if (g_sticky.timer) {
        CFRunLoopTimerInvalidate(g_sticky.timer);
        CFRelease(g_sticky.timer);
        g_sticky.timer = NULL;
    }

    memset(&g_sticky, 0, sizeof(g_sticky));
    g_sticky.original = callback;
    g_sticky.userdata = userInfo;

    CFMachPortRef port = g_real_create(tap, place, options, eventsOfInterest,
        sticky_tap_cb, &g_sticky);
    if (!port) {
        stickyfix_log("real CGEventTapCreate returned NULL");
        return NULL;
    }

    g_sticky.tap = port;
    g_active = true;
    g_last_timer_fire = 0;
    g_timer_ticks = 0;

    CFTimeInterval interval = STICKYFIX_RECONCILE_INTERVAL_MS / 1000.0;
    CFRunLoopTimerContext ctx = {0, &g_sticky, NULL, NULL, NULL};
    g_sticky.timer = CFRunLoopTimerCreate(NULL,
        CFAbsoluteTimeGetCurrent() + interval, interval, 0, 0, timer_cb, &ctx);
    if (g_sticky.timer) {
        CFRunLoopAddTimer(CFRunLoopGetCurrent(), g_sticky.timer, kCFRunLoopCommonModes);
    }

    stickyfix_log("wrapped CGEventTapCreate (reconcile + tap-disable flush)");
    return port;
}

/* ---- minimal fishhook for one symbol in the main image ---- */

#ifdef __LP64__
typedef struct mach_header_64 macho_header;
typedef struct segment_command_64 macho_segment;
typedef struct section_64 macho_section;
typedef struct nlist_64 macho_nlist;
#define MACHO_MAGIC MH_MAGIC_64
#define MACHO_SEGMENT LC_SEGMENT_64
#else
typedef struct mach_header macho_header;
typedef struct segment_command macho_segment;
typedef struct section macho_section;
typedef struct nlist macho_nlist;
#define MACHO_MAGIC MH_MAGIC
#define MACHO_SEGMENT LC_SEGMENT
#endif

static bool write_pointer(void **slot, void *value) {
    uintptr_t page = (uintptr_t)slot & ~(uintptr_t)0x3fff;
    kern_return_t kr = vm_protect(mach_task_self(), page, 0x4000, false,
        VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
    if (kr != KERN_SUCCESS) {
        kr = vm_protect(mach_task_self(), page, 0x4000, false,
            VM_PROT_READ | VM_PROT_WRITE);
    }
    if (kr != KERN_SUCCESS) return false;
    *slot = value;
    return true;
}

static uint32_t rebind_image(const macho_header *header, intptr_t slide,
    const char *symbol, void *replacement, void **original_out) {
    if (!header || header->magic != MACHO_MAGIC) return 0;

    uintptr_t cur = (uintptr_t)(header + 1);
    macho_segment *linkedit = NULL;
    struct symtab_command *symtab = NULL;
    struct dysymtab_command *dysymtab = NULL;

    for (uint32_t i = 0; i < header->ncmds; ++i) {
        struct load_command *lc = (struct load_command *)cur;
        if (lc->cmd == MACHO_SEGMENT) {
            macho_segment *seg = (macho_segment *)lc;
            if (strcmp(seg->segname, SEG_LINKEDIT) == 0) linkedit = seg;
        } else if (lc->cmd == LC_SYMTAB) {
            symtab = (struct symtab_command *)lc;
        } else if (lc->cmd == LC_DYSYMTAB) {
            dysymtab = (struct dysymtab_command *)lc;
        }
        cur += lc->cmdsize;
    }
    if (!linkedit || !symtab || !dysymtab) return 0;

    uintptr_t linkedit_base = (uintptr_t)slide + linkedit->vmaddr - linkedit->fileoff;
    macho_nlist *symtab_addr = (macho_nlist *)(linkedit_base + symtab->symoff);
    char *strtab = (char *)(linkedit_base + symtab->stroff);
    uint32_t *indirect = (uint32_t *)(linkedit_base + dysymtab->indirectsymoff);

    uint32_t rebound = 0;
    cur = (uintptr_t)(header + 1);
    for (uint32_t i = 0; i < header->ncmds; ++i) {
        struct load_command *lc = (struct load_command *)cur;
        if (lc->cmd == MACHO_SEGMENT) {
            macho_segment *seg = (macho_segment *)lc;
            macho_section *sections = (macho_section *)(seg + 1);
            for (uint32_t s = 0; s < seg->nsects; ++s) {
                uint32_t section_type = sections[s].flags & SECTION_TYPE;
                if (section_type != S_LAZY_SYMBOL_POINTERS &&
                    section_type != S_NON_LAZY_SYMBOL_POINTERS)
                    continue;

                uint32_t count = (uint32_t)(sections[s].size / sizeof(void *));
                void **slots = (void **)((uintptr_t)slide + sections[s].addr);
                uint32_t idx = sections[s].reserved1;
                for (uint32_t j = 0; j < count; ++j) {
                    uint32_t sym_index = indirect[idx + j];
                    if (sym_index == INDIRECT_SYMBOL_ABS ||
                        sym_index == INDIRECT_SYMBOL_LOCAL ||
                        sym_index == (INDIRECT_SYMBOL_LOCAL | INDIRECT_SYMBOL_ABS))
                        continue;
                    const char *name = strtab + symtab_addr[sym_index].n_un.n_strx;
                    if (name[0] == '_') name++;
                    if (strcmp(name, symbol) != 0) continue;
                    if (original_out && !*original_out && slots[j] != replacement)
                        *original_out = slots[j];
                    if (slots[j] != replacement && write_pointer(&slots[j], replacement))
                        rebound++;
                }
            }
        }
        cur += lc->cmdsize;
    }
    return rebound;
}

static uint32_t rebind_cgeventtap_create(void) {
    uint32_t total = 0;
    /* With DYLD_INSERT_LIBRARIES, image 0 may be this dylib — find BongoCat. */
    uint32_t n = _dyld_image_count();
    for (uint32_t i = 0; i < n; ++i) {
        const char *name = _dyld_get_image_name(i);
        if (!name) continue;
        const char *base = strrchr(name, '/');
        base = base ? base + 1 : name;
        if (strcmp(base, "BongoCat") != 0 && strcmp(base, "BongoCat\0") != 0)
            continue;
        const macho_header *header =
            (const macho_header *)_dyld_get_image_header(i);
        intptr_t slide = _dyld_get_image_vmaddr_slide(i);
        uint32_t got = rebind_image(header, slide, "CGEventTapCreate",
            (void *)&sticky_CGEventTapCreate, NULL);
        fprintf(stderr, "stickyfix: rebind image[%u]=%s -> %u slot(s)\n",
            i, name, got);
        fflush(stderr);
        total += got;
    }
    return total;
}

__attribute__((constructor))
static void stickyfix_init(void) {
    /* Real symbol from CoreGraphics before any rebind. */
    void *handle = dlopen(
        "/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics",
        RTLD_LAZY | RTLD_NOLOAD);
    if (!handle) {
        handle = dlopen(
            "/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics",
            RTLD_LAZY);
    }
    if (handle) {
        g_real_create = (RealCGEventTapCreateFn)dlsym(handle, "CGEventTapCreate");
    }
    if (!g_real_create) {
        g_real_create = (RealCGEventTapCreateFn)dlsym(RTLD_DEFAULT, "CGEventTapCreate");
    }
    if (g_real_create == (RealCGEventTapCreateFn)&sticky_CGEventTapCreate) {
        stickyfix_log("FATAL: resolved CGEventTapCreate is our wrapper");
        g_real_create = NULL;
    }

    uint32_t n = rebind_cgeventtap_create();
    fprintf(stderr,
        "stickyfix: dylib loaded real=%p wrapper=%p rebound=%u\n",
        (void *)g_real_create, (void *)&sticky_CGEventTapCreate, n);
    fflush(stderr);

    if (!g_real_create) {
        stickyfix_log("FATAL: could not resolve real CGEventTapCreate");
    } else if (n == 0) {
        stickyfix_log("WARN: no import slots rebound (calls may bypass wrapper)");
    }
}
#endif
