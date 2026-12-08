/* ============================================================
 *  hxu_media.c -- the player glue: threads, queues, the clock. No codecs.
 *  See include/hxu_media.h.
 *
 *  Link: hxmix, and -lpthread on POSIX.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "hxu_media.h"
#include "hxu_audio.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- threads, a lock, a condition, a clock: Win32 or POSIX -------------------- */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
typedef struct { HANDLE h; void *(*fn)(void *); void *arg; } th_t;
typedef CRITICAL_SECTION mx_t;
typedef CONDITION_VARIABLE cv_t;
static DWORD WINAPI th_tramp(LPVOID p) { th_t *t = p; t->fn(t->arg); return 0; }
static int  th_start(th_t *t, void *(*fn)(void *), void *arg) {
    t->fn = fn; t->arg = arg;
    t->h = CreateThread(NULL, 0, th_tramp, t, 0, NULL);
    return t->h ? 0 : -1;
}
static void th_join(th_t *t) { if (t->h) { WaitForSingleObject(t->h, INFINITE); CloseHandle(t->h); t->h = NULL; } }
static void mx_init(mx_t *m) { InitializeCriticalSection(m); }
static void mx_free(mx_t *m) { DeleteCriticalSection(m); }
static void mx_lock(mx_t *m) { EnterCriticalSection(m); }
static void mx_unlock(mx_t *m) { LeaveCriticalSection(m); }
static void cv_init(cv_t *c) { InitializeConditionVariable(c); }
static void cv_free(cv_t *c) { (void)c; }
static void cv_wait(cv_t *c, mx_t *m) { SleepConditionVariableCS(c, m, INFINITE); }
static void cv_wake(cv_t *c) { WakeAllConditionVariable(c); }
static void nap_ms(int ms) { Sleep((DWORD)ms); }
static uint64_t now_us(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint64_t)(c.QuadPart / f.QuadPart) * 1000000u + (uint64_t)(c.QuadPart % f.QuadPart) * 1000000u / (uint64_t)f.QuadPart;
}
#else
#include <pthread.h>
#include <time.h>
typedef struct { pthread_t h; int on; } th_t;
typedef pthread_mutex_t mx_t;
typedef pthread_cond_t cv_t;
static int  th_start(th_t *t, void *(*fn)(void *), void *arg) { t->on = !pthread_create(&t->h, NULL, fn, arg); return t->on ? 0 : -1; }
static void th_join(th_t *t) { if (t->on) { pthread_join(t->h, NULL); t->on = 0; } }
static void mx_init(mx_t *m) { pthread_mutex_init(m, NULL); }
static void mx_free(mx_t *m) { pthread_mutex_destroy(m); }
static void mx_lock(mx_t *m) { pthread_mutex_lock(m); }
static void mx_unlock(mx_t *m) { pthread_mutex_unlock(m); }
static void cv_init(cv_t *c) { pthread_cond_init(c, NULL); }
static void cv_free(cv_t *c) { pthread_cond_destroy(c); }
static void cv_wait(cv_t *c, mx_t *m) { pthread_cond_wait(c, m); }
static void cv_wake(cv_t *c) { pthread_cond_broadcast(c); }
static void nap_ms(int ms) { struct timespec t = { 0, (long)ms * 1000000L }; nanosleep(&t, NULL); }
static uint64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}
#endif

/* ---- the object --------------------------------------------------------------- */
#define QCAP  512          /* packets queued per kind: seconds of compressed data */
#define MARKS 64

/* markers in the packet queues, never handed to the decoder */
static char FLUSH_, END_;
#define FLUSH ((void *)&FLUSH_)    /* a seek happened: flush the decoder, start over */
#define END   ((void *)&END_)      /* the reader reached the end */

typedef struct { void *p[QCAP]; int head, n, end, end_taken; } pqueue;
typedef struct { uint8_t *px; int64_t pts; hxu_gpu_picture *gpu; } slot;   /* gpu: a picture left on the GPU, not px */

struct hxu_media {
    hxu              *ui;
    hxu_media_decoder dec;
    hxu_media_desc    d;
    mx_t              mx;
    cv_t              cv;
    atomic_int        quit;
    th_t              t_read, t_audio, t_video;
    pqueue            aq, vq;
    int               error;

    /* seeking: everything decoded before the latest seek has an older generation */
    atomic_uint       gen;
    int               seek_req;        /* for the reader */
    int64_t           target;          /* where the latest seek went */
    int               reader_idle;     /* at the end, waiting for a seek */
    int               seeking;         /* the clock holds at target until sound (or a picture) comes */
    int               poster;          /* show the next picture at once */

    /* pause */
    int               paused;
    uint64_t          paused_at;
    int64_t           paused_clock;    /* the clock stands here while paused */

    /* audio, written by the audio thread */
    int               lane;            /* -1: none */
    atomic_int        playing;         /* the lane's voice has started */
    int               hold;            /* the lane is paused until both sides are ready (start, after a seek): */
    int               a_ready;         /*   its ring is full, or the sound has ended */
    int               v_ready;         /*   the first picture is in (or there are no pictures) */
    unsigned          a_gen;
    int64_t           a_from;          /* drop sound before this (a seek's target) */
    int64_t           apts;            /* the next PCM frame's time */
    struct { uint32_t at; int64_t pts; } mark[MARKS];   /* stream frame -> time; under mx */
    int               nmark, markw;
    atomic_int        audio_done;
    atomic_uint       audio_end;       /* the stream frame after the last one written */

    /* video: slots filled by the video thread, emptied by update */
    slot             *s;
    int               ns, sr, sw, sn;  /* count, read, write, full */
    int               video_done;
    atomic_int        gpu_refused;     /* the window wouldn't take a GPU picture: copies from now on */
    unsigned          v_gen;
    int64_t           v_from;
    int64_t           vpts;            /* the video thread's last time */
    hxu_image        *img;
    int               shown;
    int64_t           shown_pts;
    uint32_t          dropped;
    int               fit, upd_valid, upd_changed;   /* for its surfaces */
    uint32_t          upd_frame;

    /* wall time, when there's no sound to follow (or it has run out) */
    int               wall;
    uint64_t          wall0;
    int64_t           pts0;
};

static int stale(hxu_media *m, unsigned g) { return g != atomic_load(&m->gen); }

/* a slot let go unshown: a GPU picture in it goes back to the decoder */
static void slot_drop(slot *s) {
    if (s->gpu && s->gpu->release) s->gpu->release(s->gpu);
    s->gpu = NULL;
}

/* -1 (the caller frees p) on quit or when a seek has made p stale */
static int qpush(hxu_media *m, pqueue *q, void *p, unsigned g) {
    mx_lock(&m->mx);
    while (q->n == QCAP && !atomic_load(&m->quit) && !stale(m, g)) cv_wait(&m->cv, &m->mx);
    int ok = !atomic_load(&m->quit) && !stale(m, g);
    if (ok) { q->p[(q->head + q->n) % QCAP] = p; q->n++; cv_wake(&m->cv); }
    mx_unlock(&m->mx);
    return ok ? 0 : -1;
}

/* a packet, FLUSH, END (once per end), or NULL on quit */
static void *qpop(hxu_media *m, pqueue *q) {
    void *p = NULL;
    mx_lock(&m->mx);
    while (!q->n && !(q->end && !q->end_taken) && !atomic_load(&m->quit)) cv_wait(&m->cv, &m->mx);
    if (!atomic_load(&m->quit)) {
        if (q->n) { p = q->p[q->head]; q->head = (q->head + 1) % QCAP; q->n--; cv_wake(&m->cv); }
        else { q->end_taken = 1; p = END; }
    }
    mx_unlock(&m->mx);
    return p;
}

static void qclear(hxu_media *m, pqueue *q) {
    while (q->n) {
        void *p = q->p[q->head];
        if (p != FLUSH && p != END) m->dec.packet_free(m->dec.self, p);
        q->head = (q->head + 1) % QCAP;
        q->n--;
    }
    q->end = q->end_taken = 0;
}

/* ---- the threads ---------------------------------------------------------------- */
static void *reader(void *arg) {
    hxu_media *m = arg;
    for (;;) {
        mx_lock(&m->mx);
        while (m->reader_idle && !m->seek_req && !atomic_load(&m->quit)) cv_wait(&m->cv, &m->mx);
        if (atomic_load(&m->quit)) { mx_unlock(&m->mx); break; }
        if (m->seek_req) {
            int64_t t = m->target;
            m->seek_req = 0;
            m->reader_idle = 0;
            mx_unlock(&m->mx);
            if (m->dec.seek(m->dec.self, t)) {
                mx_lock(&m->mx);
                m->error = 1;
                m->aq.end = m->vq.end = 1;
                m->reader_idle = 1;
                cv_wake(&m->cv);
                mx_unlock(&m->mx);
            }
            continue;
        }
        mx_unlock(&m->mx);
        unsigned g = atomic_load(&m->gen);
        void *p = NULL;
        int k = m->dec.read(m->dec.self, &p);
        if (k == HXU_MEDIA_AUDIO || k == HXU_MEDIA_VIDEO) {
            int want = k == HXU_MEDIA_AUDIO ? m->lane >= 0 : m->img != NULL;
            if (!want || qpush(m, k == HXU_MEDIA_AUDIO ? &m->aq : &m->vq, p, g)) m->dec.packet_free(m->dec.self, p);
            continue;
        }
        mx_lock(&m->mx);
        if (!stale(m, g)) {                     /* an end from before a seek means nothing */
            if (k < 0) m->error = 1;
            m->aq.end = m->vq.end = 1;
            m->reader_idle = 1;
            cv_wake(&m->cv);
        }
        mx_unlock(&m->mx);
    }
    return NULL;
}

/* Under mx. The sound starts (or, after a seek, resumes) once its ring is full
   and the first picture is decoded: then neither runs ahead of the other while
   the video decoder works its way from a keyframe to the target. */
static void release(hxu_media *m) {
    if (m->lane < 0 || !m->hold || !m->a_ready || !m->v_ready) return;
    m->hold = 0;
    if (!atomic_load(&m->playing)) {
        uint16_t vol = m->d.volume ? m->d.volume : HXM_UNITY;
        hxm_stream_play(m->d.mix, m->lane, vol, m->d.pan, m->d.echo, m->d.reverb);
        atomic_store(&m->playing, 1);
    }
    if (!m->paused) hxm_stream_pause(m->d.mix, m->lane, 0);
}

static void go(hxu_media *m) {
    mx_lock(&m->mx);
    m->a_ready = 1;
    release(m);
    mx_unlock(&m->mx);
}

static void pcm_emit(void *ctx, const int16_t *pcm, int frames, int64_t pts) {
    hxu_media *m = ctx;
    unsigned g = m->a_gen;
    if (frames <= 0 || stale(m, g)) return;
    if (pts >= 0) m->apts = pts;
    int ch = m->dec.info.channels;
    if (m->apts < m->a_from) {                  /* before a seek's target: cut it off */
        int64_t cut = (m->a_from - m->apts) * (int64_t)m->dec.info.rate / 1000000;
        if (cut >= frames) { m->apts += (int64_t)frames * 1000000 / (int64_t)m->dec.info.rate; return; }
        pcm += (size_t)cut * (size_t)ch;
        frames -= (int)cut;
        m->apts = m->a_from;
    }
    uint32_t at = hxm_stream_next_frame(m->d.mix, m->lane);
    mx_lock(&m->mx);
    if (!stale(m, g) && (!m->nmark || m->mark[(m->markw + MARKS - 1) % MARKS].pts != m->apts)) {
        m->mark[m->markw].at = at;
        m->mark[m->markw].pts = m->apts;
        m->markw = (m->markw + 1) % MARKS;
        if (m->nmark < MARKS) m->nmark++;
    }
    mx_unlock(&m->mx);
    m->apts += (int64_t)frames * 1000000 / (int64_t)m->dec.info.rate;
    while (frames > 0 && !atomic_load(&m->quit) && !stale(m, g)) {
        uint32_t n = hxm_stream_write(m->d.mix, m->lane, pcm, (uint32_t)frames);
        pcm += (size_t)n * (size_t)ch;
        frames -= (int)n;
        if (frames > 0) {                       /* the ring is full: the sound can go; wait for room */
            go(m);
            nap_ms(5);
        }
    }
    if (!stale(m, g)) atomic_store(&m->audio_end, hxm_stream_next_frame(m->d.mix, m->lane));
}

/* after a seek: the decoder forgets, the lane cuts to an empty head at frame 0
   and holds (paused) until its ring is full again */
static void audio_flush(hxu_media *m) {
    if (m->dec.flush) m->dec.flush(m->dec.self, HXU_MEDIA_AUDIO);
    mx_lock(&m->mx);
    m->a_gen = atomic_load(&m->gen);
    m->a_from = m->target;
    if (!m->hold) { m->hold = 1; hxm_stream_pause(m->d.mix, m->lane, 1); }
    m->a_ready = 0;
    mx_unlock(&m->mx);
    m->apts = m->a_from;
    hxm_stream_jump(m->d.mix, m->lane, 0);
    while (hxm_stream_jump_pending(m->d.mix, m->lane) && !atomic_load(&m->quit)) nap_ms(1);
    mx_lock(&m->mx);
    m->nmark = m->markw = 0;
    atomic_store(&m->audio_end, 0);
    atomic_store(&m->audio_done, 0);
    mx_unlock(&m->mx);
}

static void *audio_thread(void *arg) {
    hxu_media *m = arg;
    void *p;
    while ((p = qpop(m, &m->aq))) {
        if (p == FLUSH) { audio_flush(m); continue; }
        if (p == END) { go(m); atomic_store(&m->audio_done, 1); continue; }   /* shorter than the ring: play it */
        m->dec.audio(m->dec.self, p, pcm_emit, m);
        m->dec.packet_free(m->dec.self, p);
    }
    return NULL;
}

/* a frame's planes, packed tight in a slot: RGBA, or Y then U then V */
static void plane_copy(uint8_t *dst, int w, int h, const uint8_t *src, int stride) {
    for (int y = 0; y < h; y++) memcpy(dst + (size_t)y * (size_t)w, src + (size_t)y * (size_t)stride, (size_t)w);
}

/* a seek lands on the keyframe before its target: pictures well before it are skipped
   (one a little before stays, as it may be the one on screen at the target) */
#define EARLY_US 50000

static void pic_emit(void *ctx, const uint8_t *const pl[3], const int st[3], int64_t pts) {
    hxu_media *m = ctx;
    unsigned g = m->v_gen;
    int w = m->dec.info.width, h = m->dec.info.height, cw = (w + 1) / 2, ch = (h + 1) / 2;
    m->vpts = pts >= 0 ? pts : m->vpts;
    if (stale(m, g) || m->vpts < m->v_from - EARLY_US) return;
    mx_lock(&m->mx);
    while (m->sn == m->ns && !atomic_load(&m->quit) && !stale(m, g)) cv_wait(&m->cv, &m->mx);
    if (atomic_load(&m->quit) || stale(m, g)) { mx_unlock(&m->mx); return; }
    slot *s = &m->s[m->sw];
    mx_unlock(&m->mx);
    if (m->dec.info.format == HXU_MEDIA_I420) {
        plane_copy(s->px, w, h, pl[0], st[0]);
        plane_copy(s->px + (size_t)w * (size_t)h, cw, ch, pl[1], st[1]);
        plane_copy(s->px + (size_t)w * (size_t)h + (size_t)cw * (size_t)ch, cw, ch, pl[2], st[2]);
    } else {
        plane_copy(s->px, w * 4, h, pl[0], st[0]);
    }
    mx_lock(&m->mx);
    if (!stale(m, g)) {                         /* a seek while copying: the slot was never ours */
        s->pts = m->vpts;
        m->sw = (m->sw + 1) % m->ns;
        m->sn++;
        if (!m->v_ready) { m->v_ready = 1; release(m); }
        cv_wake(&m->cv);
    }
    mx_unlock(&m->mx);
}

int hxu_media_gpu_refused(void *ctx) { return atomic_load(&((hxu_media *)ctx)->gpu_refused); }

/* the decoder's picture, left on the GPU: into a slot as it is */
void hxu_media_emit_gpu(void *ctx, hxu_gpu_picture *p, int64_t pts) {
    hxu_media *m = ctx;
    unsigned g = m->v_gen;
    m->vpts = pts >= 0 ? pts : m->vpts;
    if (stale(m, g) || m->vpts < m->v_from - EARLY_US) { if (p->release) p->release(p); return; }
    mx_lock(&m->mx);
    while (m->sn == m->ns && !atomic_load(&m->quit) && !stale(m, g)) cv_wait(&m->cv, &m->mx);
    if (atomic_load(&m->quit) || stale(m, g)) {
        mx_unlock(&m->mx);
        if (p->release) p->release(p);
        return;
    }
    slot *s = &m->s[m->sw];
    s->gpu = p;
    s->pts = m->vpts;
    m->sw = (m->sw + 1) % m->ns;
    m->sn++;
    if (!m->v_ready) { m->v_ready = 1; release(m); }
    cv_wake(&m->cv);
    mx_unlock(&m->mx);
}

static void *video_thread(void *arg) {
    hxu_media *m = arg;
    void *p;
    while ((p = qpop(m, &m->vq))) {
        if (p == FLUSH) {
            if (m->dec.flush) m->dec.flush(m->dec.self, HXU_MEDIA_VIDEO);
            mx_lock(&m->mx);
            m->v_gen = atomic_load(&m->gen);
            m->v_from = m->target;
            m->video_done = 0;
            mx_unlock(&m->mx);
            continue;
        }
        if (p == END) {                         /* no picture at the target (past the end): don't hold the sound */
            mx_lock(&m->mx);
            m->video_done = 1;
            if (!m->v_ready) { m->v_ready = 1; release(m); }
            mx_unlock(&m->mx);
            continue;
        }
        m->dec.video(m->dec.self, p, pic_emit, m);
        m->dec.packet_free(m->dec.self, p);
    }
    return NULL;
}

/* ---- the clock ------------------------------------------------------------------- */
static uint64_t wall_now(hxu_media *m) { return m->paused ? m->paused_at : now_us(); }

static int64_t clock_locked(hxu_media *m) {
    if (m->paused && m->paused_clock >= 0) return m->paused_clock;
    if (m->wall) return m->pts0 + (int64_t)(wall_now(m) - m->wall0);
    if (m->lane < 0 || !m->nmark) return m->seeking ? m->target : m->shown ? m->shown_pts : 0;
    m->seeking = 0;                                         /* sound is here: follow it */
    int first = (m->markw + MARKS - m->nmark) % MARKS;
    if (!atomic_load(&m->playing)) return m->mark[first].pts;
    uint32_t raw = hxm_stream_position(m->d.mix, m->lane), pos = raw;
    uint32_t delay = 0;
    if (m->d.out) delay = (uint32_t)((uint64_t)hxm_out_delay(m->d.out) * m->dec.info.rate / hxm_rate(m->d.mix));
    uint32_t since = pos - m->mark[first].at;
    pos -= delay < since ? delay : since;                   /* what is being heard */
    int64_t t = m->mark[first].pts;
    for (int i = 0; i < m->nmark; i++) {                    /* newest first */
        int k = (m->markw + MARKS - 1 - i) % MARKS;
        if ((int32_t)(pos - m->mark[k].at) >= 0) {
            t = m->mark[k].pts + (int64_t)(pos - m->mark[k].at) * 1000000 / (int64_t)m->dec.info.rate;
            break;
        }
    }
    /* the mixer has used the last of the sound: the position stops, so carry on in
       wall time from here (the device's queue drains in wall time too) */
    if (atomic_load(&m->audio_done) && (int32_t)(raw - atomic_load(&m->audio_end)) >= 0) {
        m->wall = 1; m->wall0 = wall_now(m); m->pts0 = t;
    }
    return t;
}

int64_t hxu_media_clock(hxu_media *m) {
    if (!m) return 0;
    mx_lock(&m->mx);
    int64_t t = clock_locked(m);
    mx_unlock(&m->mx);
    return t;
}

/* ---- the owner's side ------------------------------------------------------------- */
int hxu_media_update(hxu_media *m) {
    if (!m || !m->img) return 0;
    mx_lock(&m->mx);
    int64_t now = clock_locked(m);
    int pick = -1;
    while (m->sn > 0) {
        slot *s = &m->s[m->sr];
        if (!m->poster && s->pts > now) break;              /* not yet (the first frame shows at once) */
        if (!m->poster && m->sn > 1 && m->s[(m->sr + 1) % m->ns].pts <= now) {   /* a later one is due too */
            slot_drop(&m->s[m->sr]);
            m->sr = (m->sr + 1) % m->ns;
            m->sn--;
            m->dropped++;
            cv_wake(&m->cv);
            continue;
        }
        pick = m->sr;
        break;
    }
    mx_unlock(&m->mx);
    if (pick < 0) return 0;
    {
        int w = m->dec.info.width, h = m->dec.info.height, cw = (w + 1) / 2, ch = (h + 1) / 2;
        const uint8_t *px = m->s[pick].px;
        if (m->s[pick].gpu) {                               /* the image takes it, and lets it go after */
            if (hxu_image_update_gpu(m->img, m->s[pick].gpu) != 0 && !atomic_exchange(&m->gpu_refused, 1))
                fprintf(stderr, "hxu_media: the window won't take the decoder's GPU pictures: they are copied from now on\n");
            m->s[pick].gpu = NULL;
        } else if (m->dec.info.format == HXU_MEDIA_I420)
            hxu_image_update_yuv(m->img, px, w, px + (size_t)w * h, cw, px + (size_t)w * h + (size_t)cw * ch, cw);
        else
            hxu_image_update(m->img, 0, 0, w, h, px, 0);
    }
    mx_lock(&m->mx);
    m->shown_pts = m->s[pick].pts;
    if (m->poster && m->lane < 0) {                         /* no sound: wall time starts with this picture */
        m->wall = 1; m->wall0 = wall_now(m);
        m->pts0 = m->shown_pts > m->target ? m->shown_pts : m->target;
        m->seeking = 0;
    }
    m->shown = 1;
    m->poster = 0;
    m->sr = (m->sr + 1) % m->ns;
    m->sn--;
    cv_wake(&m->cv);
    mx_unlock(&m->mx);
    return 1;
}

void hxu_media_pause(hxu_media *m, int paused) {
    if (!m) return;
    paused = paused != 0;
    mx_lock(&m->mx);
    if (paused != m->paused) {
        uint64_t t = now_us();
        if (paused) { m->paused_at = t; m->paused_clock = clock_locked(m); }
        else if (m->wall) m->wall0 += t - m->paused_at;     /* wall time stood still meanwhile */
        m->paused = paused;
        if (m->lane >= 0 && (paused || !m->hold)) hxm_stream_pause(m->d.mix, m->lane, paused);
    }
    mx_unlock(&m->mx);
}

int hxu_media_paused(hxu_media *m) {
    if (!m) return 0;
    mx_lock(&m->mx);
    int p = m->paused;
    mx_unlock(&m->mx);
    return p;
}

int hxu_media_seek(hxu_media *m, int64_t us) {
    if (!m || !m->dec.seek) return -1;
    if (us < 0) us = 0;
    mx_lock(&m->mx);
    atomic_fetch_add(&m->gen, 1);
    m->target = us;
    m->seek_req = 1;
    m->error = 0;
    qclear(m, &m->aq);
    qclear(m, &m->vq);
    if (m->lane >= 0) { m->aq.p[m->aq.head] = FLUSH; m->aq.n = 1; }
    if (m->img) { m->vq.p[m->vq.head] = FLUSH; m->vq.n = 1; }
    for (int i = 0; i < m->sn; i++) slot_drop(&m->s[(m->sr + i) % m->ns]);
    m->sn = 0;
    m->sr = m->sw;                                          /* the slots are empty (a copy under way is dropped) */
    m->nmark = m->markw = 0;
    m->seeking = 1;
    m->poster = 1;
    m->wall = 0;
    m->paused_clock = -1;                                   /* paused, the clock now shows the target */
    m->v_ready = !m->img;
    atomic_store(&m->audio_done, m->lane < 0);
    m->video_done = !m->img;
    cv_wake(&m->cv);
    mx_unlock(&m->mx);
    return 0;
}

int hxu_media_ended(hxu_media *m) {
    if (!m) return 1;
    mx_lock(&m->mx);
    int done = m->aq.end && m->vq.end && m->video_done && m->sn == 0 && atomic_load(&m->audio_done) && !m->seek_req;
    if (done && m->lane >= 0 && atomic_load(&m->playing))
        done = (int32_t)(hxm_stream_position(m->d.mix, m->lane) - atomic_load(&m->audio_end)) >= 0;
    int r = m->error && m->aq.end ? -1 : done;
    mx_unlock(&m->mx);
    return r;
}

hxu_image *hxu_media_image(hxu_media *m) { return m ? m->img : NULL; }
int64_t hxu_media_picture_time(hxu_media *m) {
    if (!m) return -1;
    mx_lock(&m->mx);
    int64_t t = m->shown ? m->shown_pts : -1;
    mx_unlock(&m->mx);
    return t;
}
const hxu_media_info *hxu_media_info_of(const hxu_media *m) { return m ? &m->dec.info : NULL; }
uint32_t hxu_media_dropped(const hxu_media *m) { return m ? m->dropped : 0; }

/* ---- open and close ----------------------------------------------------------------- */
void hxu_media_close(hxu_media *m) {
    if (!m) return;
    atomic_store(&m->quit, 1);
    mx_lock(&m->mx);
    cv_wake(&m->cv);
    mx_unlock(&m->mx);
    if (m->dec.abort) m->dec.abort(m->dec.self);
    th_join(&m->t_read);
    th_join(&m->t_audio);
    th_join(&m->t_video);
    qclear(m, &m->aq);
    qclear(m, &m->vq);
    if (m->lane >= 0) hxm_stream_close(m->d.mix, m->lane);
    if (m->s) for (int i = 0; i < m->ns; i++) { slot_drop(&m->s[i]); free(m->s[i].px); }
    free(m->s);
    hxu_image_free(m->img);                                 /* GPU pictures go back before the decoder closes */
    if (m->dec.close) m->dec.close(m->dec.self);
    cv_free(&m->cv);
    mx_free(&m->mx);
    free(m);
}

hxu_media *hxu_media_open(hxu *ui, const hxu_media_decoder *dec, const hxu_media_desc *d) {
    if (!ui || !dec || !dec->read || !dec->packet_free) { if (dec && dec->close) dec->close(dec->self); return NULL; }
    hxu_media *m = calloc(1, sizeof *m);
    if (!m) { if (dec->close) dec->close(dec->self); return NULL; }
    m->ui = ui;
    m->dec = *dec;
    if (d) m->d = *d;
    if (!m->d.mix) { m->d.mix = hxu_audio_mixer(ui); m->d.out = hxu_audio_out(ui); }   /* the UI's sound */
    if (m->d.silent) m->d.mix = NULL;
    m->lane = -1;
    mx_init(&m->mx);
    cv_init(&m->cv);
    const hxu_media_info *in = &m->dec.info;

    if (m->d.mix && in->channels && in->rate && m->dec.audio) {
        hxm_stream_desc sd;
        memset(&sd, 0, sizeof sd);
        sd.format = HXM_S16;
        sd.channels = in->channels > 2 ? 2 : in->channels;
        sd.rate = in->rate;
        m->dec.info.channels = sd.channels;
        m->lane = hxm_stream_open(m->d.mix, &sd);           /* -1: no lane free, so no sound */
    }
    if (in->width > 0 && in->height > 0 && m->dec.video) {
        m->ns = m->d.frames > 0 ? m->d.frames : 3;
        const char *rg = getenv("HXU_MEDIA_REFUSE_GPU");     /* as if the window took no GPU pictures: tests the copies */
        if (rg && *rg && strcmp(rg, "0")) atomic_store(&m->gpu_refused, 1);
        m->s = calloc((size_t)m->ns, sizeof *m->s);
        int ok = m->s != NULL;
        int yuv = in->format == HXU_MEDIA_I420;
        size_t cw = (size_t)(in->width + 1) / 2, ch = (size_t)(in->height + 1) / 2;
        size_t bytes = yuv ? (size_t)in->width * (size_t)in->height + 2 * cw * ch : (size_t)in->width * (size_t)in->height * 4;
        for (int i = 0; ok && i < m->ns; i++) ok = (m->s[i].px = malloc(bytes)) != NULL;
        if (ok) m->img = yuv ? hxu_image_new_yuv(ui, in->width, in->height, in->colorspace)
                             : hxu_image_new(ui, in->width, in->height, NULL);
        if (!m->img) { hxu_media_close(m); return NULL; }
    }
    m->poster = 1;
    m->paused_clock = -1;
    m->hold = 1;                                            /* the sound waits for its ring and the first picture */
    m->v_ready = !m->img;
    if (m->lane >= 0) atomic_store(&m->audio_done, 0);
    if (th_start(&m->t_read, reader, m) || (m->lane >= 0 && th_start(&m->t_audio, audio_thread, m)) ||
        (m->img && th_start(&m->t_video, video_thread, m))) {
        hxu_media_close(m);
        return NULL;
    }
    if (m->lane < 0) atomic_store(&m->audio_done, 1);
    if (!m->img) m->video_done = 1;
    return m;
}

/* ---- drawing ---------------------------------------------------------------------- */
void hxu_media_draw(hxu_canvas *c, hxu_media *m, hxu_rect r, int fit, hxu_color tint) {
    if (!m || !m->img || !m->shown || r.w <= 0 || r.h <= 0) return;
    int iw = m->dec.info.width, ih = m->dec.info.height;
    if (fit == HXU_FIT_CONTAIN) {                     /* letterbox: the whole picture, centred */
        int64_t w = (int64_t)r.h * iw / ih;
        if (w <= r.w) { r.x += (hxu_unit)((r.w - w) / 2); r.w = (hxu_unit)w; }
        else { int64_t h = (int64_t)r.w * ih / iw; r.y += (hxu_unit)((r.h - h) / 2); r.h = (hxu_unit)h; }
        hxu_draw_image(c, m->img, r, tint);
    } else if (fit == HXU_FIT_COVER) {                /* fill r, crop the picture's overhang */
        int sw = iw, sh = ih;
        if ((int64_t)iw * r.h > (int64_t)ih * r.w) sw = (int)((int64_t)ih * r.w / r.h);
        else sh = (int)((int64_t)iw * r.h / r.w);
        hxu_draw_image_part(c, m->img, r, (iw - sw) / 2, (ih - sh) / 2, sw, sh, tint);
    } else {
        hxu_draw_image(c, m->img, r, tint);
    }
}

/* A view's user pointer is the media itself, so nothing is left to free when
   the surface goes. Every view of it redraws on a frame whose picture changed. */
static void view_draw(hxu_surface *s, hxu_canvas *c) {
    hxu_media *m = hxu_user(s);
    hxu_media_draw(c, m, hxu_bounds(s), m->fit, 0);
}

static int view_on(hxu_surface *s, hxu_event *e) {
    hxu_media *m = hxu_user(s);
    if (e->type != HXU_EV_FRAME) return 0;
    uint32_t f = ((const hxu_frame *)e->data)->frame;
    if (!m->upd_valid || f != m->upd_frame) { m->upd_valid = 1; m->upd_frame = f; m->upd_changed = hxu_media_update(m); }
    if (m->upd_changed) hxu_invalidate(s);
    return 0;
}

hxu_surface *hxu_media_surface(hxu_surface *parent, const hxu_surface_desc *d, hxu_media *m, int fit) {
    if (!parent || !d || !m) return NULL;
    m->fit = fit;
    hxu_surface_desc sd = *d;
    sd.draw = view_draw;
    sd.on = view_on;
    sd.user = m;
    sd.flags |= HXU_FRAME;
    return hxu_surface_new(parent, &sd);
}
