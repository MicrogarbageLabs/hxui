/* ============================================================
 *  hxu_audio.c -- the UI's mixer and sound device. See hxu_audio.h.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_audio.h"
#include "hxu_internal.h"
#include "hxm_wav.h"

#include <stdio.h>
#include <string.h>

typedef struct block { struct block *next; } block;   /* memory the UI owns for packed sounds, data after it */
typedef struct { hxmix *m; hxm_out *out; int own; block *mem; } audio;

static void close_audio(hxu *ui) {
    audio *a = ui->audio;
    if (!a) return;
    hxm_out_stop(a->out);                       /* the render thread first */
    if (a->own) hxm_destroy(a->m);                 /* no voice can read the sounds now */
    while (a->mem) { block *n = a->mem->next; HXU_FREE(a->mem); a->mem = n; }
    HXU_FREE(a);
    ui->audio = NULL;
    ui->audio_close = NULL;
}

int hxu_audio_attach(hxu *ui, hxmix *m, hxm_out *out, int own) {
    if (!ui || !m || ui->audio) return -1;
    audio *a = HXU_MALLOC(sizeof *a);
    if (!a) return -1;
    a->m = m; a->out = out; a->own = own; a->mem = NULL;
    ui->audio = a;
    ui->audio_close = close_audio;
    return 0;
}

int hxu_audio_init(hxu *ui, const hxu_audio_desc *d) {
    hxu_audio_desc none = { 0 };
    if (!d) d = &none;
    if (!ui || ui->audio) return -1;
    hxm_config c;
    hxm_config_default(&c, d->rate ? d->rate : hxm_out_native_rate());
    c.voices = d->voices ? d->voices : 32;
    c.streams = d->streams ? d->streams : 8;
    c.stream_ring_frames = (uint32_t)((uint64_t)c.rate * (d->stream_ms ? d->stream_ms : 500) / 1000);
    uint64_t echo = d->no_echo ? 0 : (uint64_t)c.rate * (d->echo_ms ? d->echo_ms : 340) / 1000;
    c.echo_max_frames = (uint16_t)(echo > 65535 ? 65535 : echo);
    c.reverb = !d->no_reverb;
    hxmix *m = hxm_create(&c);
    if (!m) { fprintf(stderr, "hxui audio: no mixer (bad settings or no memory)\n"); return -1; }
    hxm_out *out = hxm_out_start(m, d->period_frames);
    if (!out) {
        fprintf(stderr, "hxui audio: no sound device: running silent\n");
        hxm_destroy(m);
        return -1;
    }
    if (hxu_audio_attach(ui, m, out, 1)) { hxm_out_stop(out); hxm_destroy(m); return -1; }
    if (getenv("HXU_VERBOSE")) fprintf(stderr, "hxui audio: %u Hz, %u voices, %u stream lanes\n", c.rate, c.voices, c.streams);
    return 0;
}

void hxu_audio_close(hxu *ui) { if (ui) close_audio(ui); }
hxmix *hxu_audio_mixer(hxu *ui) { return ui && ui->audio ? ((audio *)ui->audio)->m : NULL; }
hxm_out *hxu_audio_out(hxu *ui) { return ui && ui->audio ? ((audio *)ui->audio)->out : NULL; }

int hxu_audio_wav(hxu *ui, const void *bytes, size_t size) {
    hxmix *m = hxu_audio_mixer(ui);
    if (!m) return -1;
    hxm_sound s;
    int e = hxm_wav(bytes, size, &s);
    if (e) { fprintf(stderr, "hxui audio: %s\n", hxm_wav_error(e)); return -1; }
    return hxm_sound_add(m, &s);
}

int hxu_audio_wav_packed(hxu *ui, const void *bytes, size_t size, int effort) {
    hxmix *m = hxu_audio_mixer(ui);
    if (!m) return -1;
    audio *a = ui->audio;
    hxm_sound s, p;
    int e = hxm_wav(bytes, size, &s);
    if (e) { fprintf(stderr, "hxui audio: %s\n", hxm_wav_error(e)); return -1; }
    size_t n = s.format == HXM_IMA ? hxm_ima_size(s.frames, s.block_align) : hxm_ima_size(s.frames, 0);
    block *b = HXU_MALLOC(sizeof *b + n);
    if (!b) return -1;
    void *data = b + 1;
    if (s.format == HXM_IMA) {
        memcpy(data, s.data, n);
        p = s;
        p.data = data;
    } else if (hxm_ima_pack(&s, 0, effort, data, n, &p)) {
        HXU_FREE(b);
        return -1;
    }
    int id = hxm_sound_add(m, &p);
    if (id < 0) { HXU_FREE(b); return -1; }
    b->next = a->mem;
    a->mem = b;
    return id;
}

hxm_id hxu_audio_play(hxu *ui, int sound) {
    hxmix *m = hxu_audio_mixer(ui);
    return m && sound >= 0 ? hxm_play(m, sound, NULL) : 0;
}
