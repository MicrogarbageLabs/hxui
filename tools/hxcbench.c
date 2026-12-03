/* tools/hxcbench.c -- decode a stream (from hxcdump) through a codec pack
 * and time it.
 *
 *   hxcbench packdir in.pkt [threads] [runs]    the pack, loaded through packs.txt
 *   hxcbench-static - in.pkt [threads] [runs]   the same decoders linked in
 *
 * The first run checks: frames and a checksum of every picture and sample
 * that came out, so the pack and the static build can be seen to agree.
 * Then `runs` timed runs (default 5; threads default 1, as on a Pi Zero);
 * the best is reported. HXCBENCH_RAW=file writes the first run's output
 * there (I420 frames, or int16 samples) to compare with other decoders.
 * Public domain (CC0). */
#define _POSIX_C_SOURCE 200809L
#include "hxc_pack.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef HXC_STATIC
const hxc_pack_api *hxc_pack(void);
#endif



static double now(clockid_t c) { struct timespec t; clock_gettime(c, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static uint64_t fnv(uint64_t h, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ULL;
    return h;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: hxcbench packdir|- in.pkt [threads] [runs]\n"); return 2; }
    int threads = argc > 3 ? atoi(argv[3]) : 1, runs = argc > 4 ? atoi(argv[4]) : 5;
    FILE *f = fopen(argv[2], "rb");
    if (!f) { perror(argv[2]); return 1; }
    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *file = malloc(fsz);
    if (!file || fread(file, 1, fsz, f) != (size_t)fsz || memcmp(file, "HXCPKT2\n", 8)) { fprintf(stderr, "%s: not from hxcdump\n", argv[2]); return 1; }
    fclose(f);
    const uint8_t *q = file + 8;
    char codec[33] = { 0 };
    memcpy(codec, q, 32); q += 32;
    int32_t h[7];
    memcpy(h, q, sizeof h); q += sizeof h;
    uint32_t xs;
    memcpy(&xs, q, 4); q += 4;
    hxc_params par = { codec, h[0], xs ? q : NULL, xs, h[1], h[2], h[3], h[4], h[5], h[6], threads };
    q += xs;
    int np = 0, cap = 1024;
    hxc_packet *pk = malloc(cap * sizeof *pk);
    while (q + 24 <= file + fsz) {
        if (np == cap) pk = realloc(pk, (cap *= 2) * sizeof *pk);
        uint32_t u[5];
        int64_t pts;
        memcpy(&u[0], q, 4); memcpy(&pts, q + 4, 8); memcpy(&u[1], q + 12, 12);
        pk[np] = (hxc_packet){ q + 24, u[0], pts, (int)u[1], (int)u[2], (int)u[3] };
        q += 24 + u[0];
        np++;
    }

    char err[256];
    double t0 = now(CLOCK_MONOTONIC);
#ifdef HXC_STATIC
    const hxc_pack_api *api = hxc_pack();
    const char *how = "static, no PIC";
#else
    const hxc_pack_api *api = NULL;
    hxc_decoder *probe = hxc_open(argv[1], &par, &api, err, sizeof err);   /* the pack packs.txt picks */
    if (probe) api->close(probe);
    const char *how = "pack, PIC";
#endif
    double load_ms = (now(CLOCK_MONOTONIC) - t0) * 1000;
    if (!api) { fprintf(stderr, "%s\n", err); return 1; }

    double best = 1e9, best_cpu = 0;
    long frames = 0, samples = 0, errors = 0;
    uint64_t sum = 0xcbf29ce484222325ULL;
    int w = 0, ht = 0;
    char backend[64] = "";
    FILE *raw = getenv("HXCBENCH_RAW") ? fopen(getenv("HXCBENCH_RAW"), "wb") : NULL;
    for (int run = 0; run <= runs; run++) {
        int check = run == 0;
        hxc_decoder *d = api->open(&par, err, sizeof err);
        if (!d) { fprintf(stderr, "open: %s\n", err); return 1; }
        double c0 = now(CLOCK_PROCESS_CPUTIME_ID), w0 = now(CLOCK_MONOTONIC);
        hxc_frame fr;
        for (int i = 0; i <= np; i++) {
            if (api->send(d, i < np ? &pk[i] : NULL) < 0 && check) errors++;
            int r;
            while ((r = api->receive(d, &fr)) != HXC_AGAIN && r != HXC_END) {
                if (r != HXC_FRAME) { if (check) errors++; continue; }
                if (!check) continue;
                if (fr.width) {
                    frames++; w = fr.width; ht = fr.height;
                    for (int p = 0; p < 3; p++) {
                        int pw = p ? (fr.width + 1) / 2 : fr.width, ph = p ? (fr.height + 1) / 2 : fr.height;
                        for (int y = 0; y < ph; y++) {
                            sum = fnv(sum, fr.planes[p] + (size_t)y * fr.strides[p], pw);
                            if (raw) fwrite(fr.planes[p] + (size_t)y * fr.strides[p], 1, pw, raw);
                        }
                    }
                } else {
                    frames++; samples += fr.frames; w = fr.rate; ht = fr.channels;
                    sum = fnv(sum, (const uint8_t *)fr.pcm, (size_t)fr.frames * fr.channels * 2);
                    if (raw) fwrite(fr.pcm, 2, (size_t)fr.frames * fr.channels, raw);
                }
            }
        }
        double wall = now(CLOCK_MONOTONIC) - w0, cpu = now(CLOCK_PROCESS_CPUTIME_ID) - c0;
        if (check) snprintf(backend, sizeof backend, "%s %s", api->name, api->backend(d));
        api->close(d);
        if (check && raw) { fclose(raw); raw = NULL; }
        if (!check && wall < best) { best = wall; best_cpu = cpu; }
    }
    if (h[0] == HXC_VIDEO)
        printf("%-15s [%s] %s %dx%d: %ld frames, %ld errors, best of %d %.3f s = %.1f fps (cpu %.3f s), load %.2f ms, sum %016llx\n",
               how, backend, codec, w, ht, frames, errors, runs, best, frames / best, best_cpu, load_ms, (unsigned long long)sum);
    else
        printf("%-15s [%s] %s %d Hz %d ch: %ld frames, %ld errors, best of %d %.3f s = %.0fx real time (cpu %.3f s), load %.2f ms, sum %016llx\n",
               how, backend, codec, w, ht, frames, errors, runs, best, w ? samples / (double)w / best : 0, best_cpu, load_ms,
               (unsigned long long)sum);
    return 0;
}
