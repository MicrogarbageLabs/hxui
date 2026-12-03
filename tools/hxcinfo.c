/* tools/hxcinfo.c -- what packs decode, as packs.txt lines.
 *
 *   hxcinfo dir pack...      e.g. hxcinfo build/packs/linux-x86_64 basic web
 *
 * A codec in two packs is listed for the first. Public domain (CC0). */
#include "hxc_pack.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: hxcinfo dir pack...\n"); return 2; }
    char err[256];
    const char *seen[512];
    int ns = 0, bad = 0;
    printf("# codec pack -- the master list for hxc_find (written by hxcinfo)\n");
    for (int i = 2; i < argc; i++) {
        char file[128];
        snprintf(file, sizeof file, "hxc_%s", argv[i]);
        const hxc_pack_api *p = hxc_load(argv[1], file, err, sizeof err);
        if (!p) { fprintf(stderr, "%s\n", err); bad = 1; continue; }
        for (const char *const *c = p->codecs; *c; c++) {
            int dup = 0;
            for (int k = 0; k < ns && !dup; k++) dup = !strcmp(seen[k], *c);
            if (dup) continue;
            if (ns < 512) seen[ns++] = *c;
            printf("%-16s %s\n", *c, file);
        }
    }
    return bad;
}
