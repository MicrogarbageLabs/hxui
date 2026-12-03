/* ============================================================
 *  hxc_load.c -- finding and loading codec packs (see hxc_pack.h).
 *
 *  dlopen on Linux, LoadLibrary on Windows. Bare metal (Circle) will put
 *  its own ELF loader behind the same three calls. Packs load with
 *  RTLD_LOCAL: each keeps its copy of FFmpeg to itself.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _POSIX_C_SOURCE 200809L
#include "hxc_pack.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define EXT ".dll"
static SRWLOCK lock = SRWLOCK_INIT;
#define LOCK()   AcquireSRWLockExclusive(&lock)
#define UNLOCK() ReleaseSRWLockExclusive(&lock)
#else
#include <dlfcn.h>
#include <pthread.h>
#define EXT ".so"
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK()   pthread_mutex_lock(&lock)
#define UNLOCK() pthread_mutex_unlock(&lock)
#endif

#define MAX_PACKS 16

static struct {
    char                path[512];
    void               *lib;
    const hxc_pack_api *api;
} packs[MAX_PACKS];
static int npacks;

static void *lib_open(const char *path, char *err, size_t es) {
#ifdef _WIN32
    HMODULE h = LoadLibraryA(path);
    if (!h) snprintf(err, es, "%s: can't load (error %lu)", path, (unsigned long)GetLastError());
    return h;
#else
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) snprintf(err, es, "%s", dlerror());
    return h;
#endif
}

static void *lib_sym(void *lib, const char *name) {
#ifdef _WIN32
    return (void *)GetProcAddress((HMODULE)lib, name);
#else
    return dlsym(lib, name);
#endif
}

static void lib_close(void *lib) {
#ifdef _WIN32
    FreeLibrary((HMODULE)lib);
#else
    dlclose(lib);
#endif
}

static const hxc_pack_api *load(const char *dir, const char *file, char *err, size_t es) {
    char path[512];
    if (snprintf(path, sizeof path, "%s/%s%s", dir && *dir ? dir : ".", file, EXT) >= (int)sizeof path) {
        snprintf(err, es, "%s: path too long", file);
        return NULL;
    }
    for (int i = 0; i < npacks; i++)
        if (!strcmp(packs[i].path, path)) return packs[i].api;
    if (npacks == MAX_PACKS) { snprintf(err, es, "too many packs"); return NULL; }
    void *lib = lib_open(path, err, es);
    if (!lib) return NULL;
    hxc_pack_fn fn = (hxc_pack_fn)lib_sym(lib, HXC_PACK_SYMBOL);
    const hxc_pack_api *api = fn ? fn() : NULL;
    if (!api || api->abi != HXC_ABI) {
        snprintf(err, es, "%s: %s", path, !fn ? "not a codec pack" : "built for another version of hxc_pack.h");
        lib_close(lib);
        return NULL;
    }
    snprintf(packs[npacks].path, sizeof packs[npacks].path, "%s", path);
    packs[npacks].lib = lib;
    packs[npacks].api = api;
    npacks++;
    return api;
}

const hxc_pack_api *hxc_load(const char *dir, const char *file, char *err, size_t es) {
    LOCK();
    const hxc_pack_api *api = load(dir, file, err, es);
    UNLOCK();
    return api;
}

/* each pack packs.txt names for p->codec, in order, until fn says stop (returns non-zero) */
static int each(const char *dir, const char *codec, int (*fn)(const char *file, void *ctx), void *ctx,
                char *err, size_t es) {
    char path[512];
    snprintf(path, sizeof path, "%s/packs.txt", dir && *dir ? dir : ".");
    FILE *f = fopen(path, "r");
    if (!f) { snprintf(err, es, "%s: can't open", path); return 0; }
    char line[256], c[64], p[128];
    int found = 0, done = 0;
    while (!done && fgets(line, sizeof line, f)) {
        char *h = strchr(line, '#');
        if (h) *h = 0;
        if (sscanf(line, "%63s %127s", c, p) == 2 && !strcmp(c, codec)) {
            found = 1;
            done = fn(p, ctx);
        }
    }
    fclose(f);
    if (!found) snprintf(err, es, "no pack decodes %s", codec);
    return done;
}

static int has(const hxc_pack_api *api, const char *codec) {
    for (const char *const *c = api->codecs; *c; c++)
        if (!strcmp(*c, codec)) return 1;
    return 0;
}

/* why each one failed, one after another */
static void why(char *err, size_t es, const char *file, const char *msg) {
    size_t n = strlen(err);
    if (n < es) snprintf(err + n, es - n, "%s%s: %s", n ? "; " : "", file, msg);
}

typedef struct {
    const char *dir;
    const hxc_params *p;
    const hxc_pack_api *api;
    hxc_decoder *d;
    char *err;
    size_t es;
} try_ctx;

static int try_find(const char *file, void *ctx) {
    try_ctx *t = ctx;
    char e[256];
    const hxc_pack_api *api = hxc_load(t->dir, file, e, sizeof e);
    if (!api) { why(t->err, t->es, file, e); return 0; }
    if (!has(api, t->p->codec)) { why(t->err, t->es, file, "listed, but doesn't have it"); return 0; }
    t->api = api;
    return 1;
}

static int try_open(const char *file, void *ctx) {
    if (!try_find(file, ctx)) return 0;
    try_ctx *t = ctx;
    char e[256];
    if ((t->d = t->api->open(t->p, e, sizeof e))) return 1;
    why(t->err, t->es, file, e);
    t->api = NULL;
    return 0;
}

const hxc_pack_api *hxc_find(const char *dir, const char *codec, char *err, size_t es) {
    hxc_params p = { .codec = codec };
    try_ctx t = { dir, &p, NULL, NULL, err, es };
    if (es) err[0] = 0;
    each(dir, codec, try_find, &t, err, es);
    return t.api;
}

hxc_decoder *hxc_open(const char *dir, const hxc_params *p, const hxc_pack_api **api, char *err, size_t es) {
    try_ctx t = { dir, p, NULL, NULL, err, es };
    if (es) err[0] = 0;
    each(dir, p->codec, try_open, &t, err, es);
    if (api) *api = t.api;
    return t.d;
}

void hxc_unload_all(void) {
    LOCK();
    for (int i = 0; i < npacks; i++) lib_close(packs[i].lib);
    npacks = 0;
    UNLOCK();
}
