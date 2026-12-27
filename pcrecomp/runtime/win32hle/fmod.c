/*
 * fmod.c - FMOD 3 (fmod.dll, the FSOUND functions): samples, streams and the
 * channels they play on, mixed here and played through the host's sound.
 *
 * What Robin Hood: The Legend of Sherwood calls, which is most of it but the
 * music modules, the DSP units and the CD. A file is read by what is in it,
 * whatever its name says (Robin Hood's Ogg Vorbis files are called .wav): a
 * sample is decoded whole when it is loaded, a stream piece by piece. Without
 * HLE_WITH_FFMPEG only plain PCM .wav files play.
 *
 * There is no 3D sound hardware: FSOUND_GetDriverCaps answers 0, as FMOD's own
 * does on every Windows since Vista, and a game that asks pans its sounds
 * itself. The FSOUND_3D functions answer yes and do nothing.
 *
 * A stream's end callback runs on a thread of its own (FMOD calls it from its
 * stream thread too), so the mixing never waits for the game's machine.
 *
 * HLE_FMODTRACE=1 prints what is loaded and played.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <pthread.h>
#include <time.h>
#include "win32hle.h"
#ifdef HLE_WITH_FFMPEG
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#endif

/* The version FSOUND_GetVersion answers: a game asks for the one it was built with. */
float hle_fmod_version = 3.6f;

enum { LOOP_OFF = 1, LOOP_NORMAL = 2, LOOP_BIDI = 4, BITS_8 = 8, BITS_16 = 0x10, MONO = 0x20, STEREO = 0x40, UNSIGNED_ = 0x80, SIGNED_ = 0x100 };
#define FSOUND_FREE     (-1)
#define FSOUND_ALL      (-3)
#define FSOUND_SYSTEM   (-1000)          /* the whole output: pausing it stops everything */
#define FSOUND_STEREOPAN (-1)
#define STREAM_PRIORITY 256              /* no sound effect takes a stream's channel */

static int trace(void) { static int on = -1; if (on < 0) on = getenv("HLE_FMODTRACE") != NULL; return on; }
#define TRACE(...) do { if (trace()) fprintf(stderr, "[fmod] " __VA_ARGS__); } while (0)

/* ---- files ---- */
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | rd16(p + 2) << 16; }

static uint8_t *whole_file(const char *name, size_t *n) {
    char host[1024];
    FILE *f = name && hle_host_path(name, host, sizeof host) ? fopen(host, "rb") : NULL;
    uint8_t *b = NULL;
    long len = -1;
    if (f && fseek(f, 0, SEEK_END) == 0) len = ftell(f), rewind(f);
    if (len > 0 && (b = (uint8_t *)malloc((size_t)len)) && fread(b, 1, (size_t)len, f) != (size_t)len) free(b), b = NULL;
    if (f) fclose(f);
    *n = b ? (size_t)len : 0;
    return b;
}

/* A plain PCM .wav: where its samples are. */
typedef struct { int channels, rate, bits; const uint8_t *data; size_t frames; } wav_t;
static int wav_pcm(const uint8_t *p, size_t n, wav_t *w) {
    int tag = 0;
    memset(w, 0, sizeof *w);
    if (n < 12 || memcmp(p, "RIFF", 4) || memcmp(p + 8, "WAVE", 4)) return 0;
    for (size_t o = 12; o + 8 <= n;) {
        size_t len = rd32(p + o + 4);
        if (!memcmp(p + o, "fmt ", 4) && len >= 16 && o + 24 <= n) {
            const uint8_t *f = p + o + 8;
            tag = (int)rd16(f), w->channels = (int)rd16(f + 2), w->rate = (int)rd32(f + 4), w->bits = (int)rd16(f + 14);
        } else if (!memcmp(p + o, "data", 4)) {
            if (len > n - o - 8) len = n - o - 8;
            if (tag != 1 || w->channels < 1 || w->channels > 2 || w->rate <= 0 || (w->bits != 8 && w->bits != 16)) return 0;
            w->data = p + o + 8, w->frames = len / (size_t)(w->channels * w->bits / 8);
            return 1;
        }
        o += 8 + len + (len & 1);
    }
    return 0;
}

/* ---- a file being decoded, to 16 bits at its own rate ---- */
typedef struct {
    uint8_t *file;
    size_t size, at;                     /* at: the reader's place in the file */
    int rate, channels, bits;
    uint64_t frames;                     /* the whole length */
    uint64_t next;                       /* the frame read next */
    wav_t w;                             /* w.data: plain PCM, no decoder */
#ifdef HLE_WITH_FFMPEG
    AVFormatContext *fmt;
    AVIOContext *io;
    AVCodecContext *dec;
    SwrContext *swr;
    AVFrame *frame;
    AVPacket *pkt;
    int si, ended;
    int16_t *pcm;                        /* decoded and not read yet */
    int pcm_n, pcm_at, pcm_cap;
#endif
} dec_t;

static void dec_close(dec_t *d) {
    if (!d) return;
#ifdef HLE_WITH_FFMPEG
    if (d->swr) swr_free(&d->swr);
    if (d->dec) avcodec_free_context(&d->dec);
    if (d->fmt) avformat_close_input(&d->fmt);
    if (d->io) { av_freep(&d->io->buffer); avio_context_free(&d->io); }
    av_frame_free(&d->frame);
    av_packet_free(&d->pkt);
    free(d->pcm);
#endif
    free(d->file);
    free(d);
}

#ifdef HLE_WITH_FFMPEG
static int io_read(void *o, uint8_t *buf, int n) {
    dec_t *d = (dec_t *)o;
    if (d->at >= d->size) return AVERROR_EOF;
    if ((size_t)n > d->size - d->at) n = (int)(d->size - d->at);
    memcpy(buf, d->file + d->at, (size_t)n);
    d->at += (size_t)n;
    return n;
}
static int64_t io_seek(void *o, int64_t off, int whence) {
    dec_t *d = (dec_t *)o;
    whence &= ~AVSEEK_FORCE;
    if (whence == AVSEEK_SIZE) return (int64_t)d->size;
    int64_t to = whence == SEEK_SET ? off : whence == SEEK_CUR ? (int64_t)d->at + off : (int64_t)d->size + off;
    if (to < 0 || to > (int64_t)d->size) return -1;
    d->at = (size_t)to;
    return to;
}
static int dec_setup(dec_t *d) {
    uint8_t *buf = (uint8_t *)av_malloc(32768);
    d->io = avio_alloc_context(buf, 32768, 0, d, io_read, NULL, io_seek);
    d->fmt = avformat_alloc_context();
    d->fmt->pb = d->io;
    if (avformat_open_input(&d->fmt, NULL, NULL, NULL) < 0 || avformat_find_stream_info(d->fmt, NULL) < 0) return 0;
    const AVCodec *c = NULL;
    d->si = av_find_best_stream(d->fmt, AVMEDIA_TYPE_AUDIO, -1, -1, &c, 0);
    if (d->si < 0 || !c || !(d->dec = avcodec_alloc_context3(c))) return 0;
    AVStream *st = d->fmt->streams[d->si];
    if (avcodec_parameters_to_context(d->dec, st->codecpar) < 0 || avcodec_open2(d->dec, c, NULL) < 0) return 0;
    d->rate = d->dec->sample_rate, d->channels = d->dec->ch_layout.nb_channels > 1 ? 2 : 1, d->bits = 16;
    AVChannelLayout out = d->channels == 2 ? (AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO : (AVChannelLayout)AV_CHANNEL_LAYOUT_MONO;
    if (swr_alloc_set_opts2(&d->swr, &out, AV_SAMPLE_FMT_S16, d->rate, &d->dec->ch_layout, d->dec->sample_fmt, d->rate, 0, NULL) < 0
        || swr_init(d->swr) < 0) return 0;
    d->frame = av_frame_alloc(), d->pkt = av_packet_alloc();
    if (st->duration > 0) d->frames = (uint64_t)av_rescale_q(st->duration, st->time_base, (AVRational){ 1, d->rate });
    else if (d->fmt->duration > 0) d->frames = (uint64_t)av_rescale(d->fmt->duration, d->rate, AV_TIME_BASE);
    return d->rate > 0;
}
/* The decoder's next piece into pcm: 0 at the end. first: the frame it starts at, when known. */
static int dec_more(dec_t *d, int64_t *first) {
    while (!d->ended) {
        int r = avcodec_receive_frame(d->dec, d->frame);
        if (r == 0) {
            int64_t ts = d->frame->best_effort_timestamp;
            if (first) *first = ts == AV_NOPTS_VALUE ? -1 : av_rescale_q(ts, d->fmt->streams[d->si]->time_base, (AVRational){ 1, d->rate });
            int room = swr_get_out_samples(d->swr, d->frame->nb_samples);
            if (room > d->pcm_cap) d->pcm = (int16_t *)realloc(d->pcm, (size_t)(d->pcm_cap = room) * 2 * sizeof(int16_t));
            uint8_t *o = (uint8_t *)d->pcm;
            d->pcm_at = 0;
            d->pcm_n = swr_convert(d->swr, &o, d->pcm_cap, (const uint8_t **)d->frame->extended_data, d->frame->nb_samples);
            if (d->pcm_n > 0) return 1;
            continue;
        }
        if (r == AVERROR_EOF) { d->ended = 1; break; }
        for (;;) {
            if (av_read_frame(d->fmt, d->pkt) < 0) { avcodec_send_packet(d->dec, NULL); break; }
            int ours = d->pkt->stream_index == d->si;
            if (ours) avcodec_send_packet(d->dec, d->pkt);
            av_packet_unref(d->pkt);
            if (ours) break;
        }
    }
    d->pcm_n = d->pcm_at = 0;
    return 0;
}
#endif

static dec_t *dec_open(const char *name) {
    dec_t *d = (dec_t *)calloc(1, sizeof *d);
    if (!(d->file = whole_file(name, &d->size))) { free(d); return NULL; }
    if (wav_pcm(d->file, d->size, &d->w)) {
        d->rate = d->w.rate, d->channels = d->w.channels, d->bits = d->w.bits, d->frames = d->w.frames;
        return d;
    }
#ifdef HLE_WITH_FFMPEG
    if (dec_setup(d)) return d;
#endif
    fprintf(stderr, "[fmod] cannot play %s\n", name);
    dec_close(d);
    return NULL;
}
static int dec_read(dec_t *d, int16_t *out, int n) {     /* the frames read: less than n at the end only */
    int got = 0, ch = d->channels;
    if (d->w.data) {
        uint64_t left = d->w.frames - d->next;
        got = (uint64_t)n > left ? (int)left : n;
        const uint8_t *p = d->w.data + (size_t)d->next * (size_t)(ch * d->w.bits / 8);
        if (d->w.bits == 16) memcpy(out, p, (size_t)got * (size_t)ch * 2);
        else for (int i = 0; i < got * ch; i++) out[i] = (int16_t)((p[i] - 128) * 256);
    }
#ifdef HLE_WITH_FFMPEG
    else while (got < n) {
        if (d->pcm_at >= d->pcm_n && !dec_more(d, NULL)) break;
        int k = d->pcm_n - d->pcm_at;
        if (k > n - got) k = n - got;
        memcpy(out + got * ch, d->pcm + d->pcm_at * ch, (size_t)k * (size_t)ch * 2);
        d->pcm_at += k, got += k;
    }
#endif
    d->next += (uint64_t)got;
    return got;
}
static void dec_seek(dec_t *d, uint64_t frame) {
    if (frame > d->frames) frame = d->frames;
#ifdef HLE_WITH_FFMPEG
    if (!d->w.data) {
        AVStream *st = d->fmt->streams[d->si];
        int64_t ts = av_rescale_q((int64_t)frame, (AVRational){ 1, d->rate }, st->time_base), first = -1;
        if (av_seek_frame(d->fmt, d->si, ts, AVSEEK_FLAG_BACKWARD) < 0) av_seek_frame(d->fmt, d->si, 0, AVSEEK_FLAG_BACKWARD), frame = 0;
        avcodec_flush_buffers(d->dec);
        d->ended = 0, d->pcm_n = d->pcm_at = 0;
        while (dec_more(d, &first)) {                    /* it lands on a packet before: drop what is too early */
            if (first < 0 || (uint64_t)first >= frame) break;
            uint64_t skip = frame - (uint64_t)first;
            if (skip < (uint64_t)d->pcm_n) { d->pcm_at = (int)skip; break; }
        }
    }
#endif
    d->next = frame;
}

/* ---- samples, streams, channels ----
 * A sample and a stream are blocks in guest memory, so that their addresses
 * are handles a 32-bit game can keep. */
#define SAMPLE_MAGIC 0x534D4146u
#define STREAM_MAGIC 0x544D4146u
typedef struct { uint32_t magic, mode; int rate, channels; uint32_t frames; int16_t *pcm; } sample_t;
typedef struct {
    uint32_t magic, mode, cb, cb_param;
    dec_t *d;
    int chan;                                            /* where it plays, -1: nowhere */
    int16_t *buf;                                        /* decoded and not yet played */
    int n, over;                                         /* frames in buf; over: the file has no more */
    double at;                                           /* the place in buf */
    uint64_t base;                                       /* the frame of the file buf starts at */
} stream_t;
typedef struct {
    int playing, paused, volume, pan, priority;
    uint32_t order;                                      /* when it began, to take the oldest */
    sample_t *s;                                         /* what it plays: one of the two */
    stream_t *st;
    double pos;                                          /* in the sample */
    float level[2];                                      /* the last piece's peaks, 0..0.5 */
} chan_t;

#define MAX_CHANNELS 64
#define PIECE 512
#define STREAM_BUF 8192
static chan_t g_chan[MAX_CHANNELS];
static int g_nchan, g_out = -1, g_rate = 44100, g_threads, g_all_paused;
static uint32_t g_order;
static pthread_mutex_t g_fm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_has_ended = PTHREAD_COND_INITIALIZER;
static stream_t *g_ended[MAX_CHANNELS];                  /* their end callback is due */
static int g_nended;

static sample_t *sample_of(uint32_t h) { sample_t *s = h ? (sample_t *)hle_ptr(h) : NULL; return s && s->magic == SAMPLE_MAGIC ? s : NULL; }
static stream_t *stream_of(uint32_t h) { stream_t *s = h ? (stream_t *)hle_ptr(h) : NULL; return s && s->magic == STREAM_MAGIC ? s : NULL; }
/* A channel by its number, or by the handle PlaySound gives (the number is its low 12 bits). */
static chan_t *chan_of(uint32_t h) { uint32_t i = h & 0xFFFu; return (int32_t)h >= 0 && i < (uint32_t)g_nchan ? &g_chan[i] : NULL; }

static void not_ended(const stream_t *st) {              /* with the lock held: no callback for it after all */
    int k = 0;
    for (int i = 0; i < g_nended; i++) if (g_ended[i] != st) g_ended[k++] = g_ended[i];
    g_nended = k;
}
static void chan_stop(chan_t *c) {                       /* with the lock held */
    if (c->st) c->st->chan = -1;
    c->playing = 0, c->s = NULL, c->st = NULL, c->level[0] = c->level[1] = 0;
}
/* A channel for a new sound: a free one, else the least important one no more
 * important than the sound itself, of those the oldest. */
static int chan_take(int want, int priority) {           /* with the lock held: its number, or -1 */
    int best = -1;
    if (want >= 0) best = want < g_nchan ? want : -1;
    else {
        for (int i = 0; i < g_nchan; i++) if (!g_chan[i].playing) { best = i; break; }
        for (int i = 0; best < 0 && i < g_nchan; i++) {
            if (g_chan[i].priority > priority) continue;
            best = i;
            for (int k = i + 1; k < g_nchan; k++)
                if (g_chan[k].priority < g_chan[best].priority || (g_chan[k].priority == g_chan[best].priority && (int32_t)(g_chan[k].order - g_chan[best].order) < 0)) best = k;
        }
    }
    if (best < 0) return -1;
    chan_t *c = &g_chan[best];
    if (c->playing) chan_stop(c);
    c->playing = 1, c->paused = 0, c->pos = 0, c->order = ++g_order, c->volume = 255, c->priority = priority > 255 ? priority : 128;
    c->level[0] = c->level[1] = 0;
    return best;
}

/* ---- mixing ---- */
/* The buffer holds the stream from its place on for at least `need` frames, or
 * to the end of the file; a looping stream goes on at its start. */
static void stream_fill(stream_t *st, int need) {
    int ch = st->d->channels, drop = (int)st->at;
    if (drop > st->n) drop = st->n;
    if (st->n - drop >= need || st->over) return;
    if (drop) {
        memmove(st->buf, st->buf + drop * ch, (size_t)(st->n - drop) * (size_t)ch * 2);
        st->n -= drop, st->at -= drop, st->base += (uint64_t)drop;
    }
    while (st->n < STREAM_BUF) {
        int got = dec_read(st->d, st->buf + st->n * ch, STREAM_BUF - st->n);
        st->n += got;
        if (st->n >= STREAM_BUF) break;
        if ((st->mode & (LOOP_NORMAL | LOOP_BIDI)) && st->d->next > 0) { dec_seek(st->d, 0); continue; }
        st->over = 1;
        break;
    }
}
static void mix_channel(chan_t *c, float *acc, int n) {
    const int16_t *pcm = c->s ? c->s->pcm : c->st->buf;
    int ch = c->s ? c->s->channels : c->st->d->channels, loops = c->s && (c->s->mode & (LOOP_NORMAL | LOOP_BIDI)) != 0;
    double step = (double)(c->s ? c->s->rate : c->st->d->rate) / g_rate, pos;
    if (c->st) stream_fill(c->st, (int)(step * n) + 3);
    uint32_t frames = c->s ? c->s->frames : (uint32_t)c->st->n;
    pos = c->s ? c->pos : c->st->at;
    /* Left and right go by a square root, so the middle is 71% on both sides, as loud as
     * either side alone (the table in FMOD 3.6's own DLL, read there: 0x33390). */
    float v = (float)c->volume / 255.0f, gl = v, gr = v, hi[2] = { 0, 0 };
    if (c->pan != FSOUND_STEREOPAN) gl = v * sqrtf((float)(255 - c->pan) / 255.0f), gr = v * sqrtf((float)c->pan / 255.0f);
    int ended = 0;
    for (int i = 0; i < n; i++, pos += step) {
        if (pos >= frames) {
            if (!loops || !frames) { ended = 1; break; }
            pos = fmod(pos, frames);
        }
        uint32_t f0 = (uint32_t)pos, f1 = f0 + 1 < frames ? f0 + 1 : loops ? 0 : f0;
        float k = (float)(pos - f0);
        const int16_t *a = pcm + (size_t)f0 * (size_t)ch, *b = pcm + (size_t)f1 * (size_t)ch;
        float l = (a[0] + (b[0] - a[0]) * k), r = ch > 1 ? a[1] + (b[1] - a[1]) * k : l;
        l *= gl, r *= gr;
        acc[2 * i] += l, acc[2 * i + 1] += r;
        if (fabsf(l) > hi[0]) hi[0] = fabsf(l);
        if (fabsf(r) > hi[1]) hi[1] = fabsf(r);
    }
    if (c->s) c->pos = pos;
    else c->st->at = pos;
    /* FMOD's own meter gives a full 16-bit sample as one half (3.6's DLL, 0x106CB and 0x10A2E) */
    c->level[0] = hi[0] / 65536.0f, c->level[1] = hi[1] / 65536.0f;
    if (ended) {
        stream_t *st = c->st;
        chan_stop(c);
        if (st && st->cb && g_nended < MAX_CHANNELS) g_ended[g_nended++] = st, pthread_cond_signal(&g_has_ended);
    }
}
static void *mixer(void *unused) {
    (void)unused;
    enum { AHEAD = 2205 };
    static float acc[PIECE * 2];
    static int16_t out[PIECE * 2];
    for (;;) {
        if (g_out >= 0 && hle_audio_stream_queued(g_out) >= AHEAD) {
            struct timespec t = { 0, 4 * 1000000L };
            nanosleep(&t, NULL);
            continue;
        }
        memset(acc, 0, sizeof acc);
        pthread_mutex_lock(&g_fm);
        for (int i = 0; i < g_nchan && !g_all_paused; i++)
            if (g_chan[i].playing && !g_chan[i].paused) mix_channel(&g_chan[i], acc, PIECE);
        pthread_mutex_unlock(&g_fm);
        for (int i = 0; i < PIECE * 2; i++) out[i] = (int16_t)(acc[i] > 32767 ? 32767 : acc[i] < -32768 ? -32768 : acc[i]);
        if (g_out >= 0) hle_audio_stream_push(g_out, out, PIECE);
        else { struct timespec t = { 0, (long)PIECE * 1000000000L / g_rate }; nanosleep(&t, NULL); }   /* no sound: keep time */
    }
    return NULL;
}
/* The end callbacks: (stream, buffer, length, the game's parameter). A game may
 * close the stream or take its callback away while this waits for the machine,
 * so the queue is looked at again once it is held. */
static void *caller(void *unused) {
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&g_fm);
        while (!g_nended) pthread_cond_wait(&g_has_ended, &g_fm);
        pthread_mutex_unlock(&g_fm);
        mach_enter();
        pthread_mutex_lock(&g_fm);
        stream_t *st = g_nended ? g_ended[0] : NULL;
        uint32_t cb = st ? st->cb : 0, a[4] = { st ? hle_va(st) : 0, 0, 0, st ? st->cb_param : 0 };
        if (st) not_ended(st);
        pthread_mutex_unlock(&g_fm);
        if (cb) { TRACE("stream %08X ended: callback %08X\n", a[0], cb); hle_call_guest(cb, 4, a); }
        mach_leave();
    }
    return NULL;
}

/* ---- setting up ---- */
static void f_GetVersion(void) { RETF(hle_fmod_version, 0); }
static void f_yes0(void) { RET(1, 0); }
static void f_yes1(void) { RET(1, 1); }
static void f_yes3(void) { RET(1, 3); }
static void f_none0(void) { RET(0, 0); }
static void f_none1(void) { RETV(1); }
static void f_none8(void) { RETV(8); }
static void f_GetNumDrivers(void) { RET(1, 0); }
static void f_GetDriverName(void) {
    static uint32_t name;
    if (!name) name = hle_va(strcpy((char *)hle_alloc(32), "Primary Sound Driver"));
    RET(A32(0) == 0 ? name : 0, 1);
}
static void f_GetDriverCaps(void) { if (A32(1)) MEM32(A32(1)) = 0; RET(1, 2); }
static void f_Init(void) {                               /* (rate, software channels, flags) */
    pthread_mutex_lock(&g_fm);
    memset(g_chan, 0, sizeof g_chan);
    g_nchan = (int)A32(1) < 1 ? 1 : (int)A32(1) > MAX_CHANNELS ? MAX_CHANNELS : (int)A32(1);
    g_all_paused = 0;
    if (!g_threads) {
        pthread_t t;
        g_rate = (int)A32(0) >= 8000 ? (int)A32(0) : 44100;
        g_out = hle_audio_stream_open(g_rate, 2);
        g_threads = 1;
        pthread_create(&t, NULL, mixer, NULL), pthread_detach(t);
        pthread_create(&t, NULL, caller, NULL), pthread_detach(t);
    }
    pthread_mutex_unlock(&g_fm);
    TRACE("Init: %d Hz, %d channels\n", (int)A32(0), g_nchan);
    RET(1, 3);
}
static void f_Close(void) {
    pthread_mutex_lock(&g_fm);
    for (int i = 0; i < g_nchan; i++) chan_stop(&g_chan[i]);
    g_nended = 0;
    pthread_mutex_unlock(&g_fm);
    TRACE("Close\n");
    RETV(0);
}
static void f_GetMaxChannels(void) { RET(g_nchan, 0); }

/* ---- samples ---- */
static void f_Sample_Load(void) {                        /* (index, name, mode, length) */
    const char *name = ASTR(1);
    uint32_t mode = A32(2);
    dec_t *d = (mode & 0x8000u) ? NULL : dec_open(name); /* LOADMEMORY: no game has needed it */
    if (!d) { TRACE("Sample_Load(\"%s\", 0x%X): none\n", (mode & 0x8000u) ? "memory" : name, mode); RET(0, 4); }
    sample_t *s = (sample_t *)hle_alloc(sizeof *s);
    uint32_t cap = d->frames ? (uint32_t)d->frames : 65536, n = 0;
    s->pcm = (int16_t *)malloc(((size_t)cap + 1) * (size_t)d->channels * 2);
    for (;;) {
        int got = dec_read(d, s->pcm + (size_t)n * (size_t)d->channels, (int)(cap - n));
        n += (uint32_t)got;
        if (n < cap || (d->w.data && n >= cap)) break;   /* the end */
        cap = cap * 2 + 1;                               /* longer than it said */
        s->pcm = (int16_t *)realloc(s->pcm, ((size_t)cap + 1) * (size_t)d->channels * 2);
    }
    s->magic = SAMPLE_MAGIC, s->rate = d->rate, s->channels = d->channels, s->frames = n;
    s->mode = (mode & ~0x1F8u) | (d->bits == 8 ? BITS_8 | UNSIGNED_ : BITS_16 | SIGNED_) | (d->channels == 2 ? STEREO : MONO);
    TRACE("Sample_Load(\"%s\", 0x%X) -> %08X: %u frames at %d Hz, %d channel(s)\n", name, mode, hle_va(s), n, s->rate, s->channels);
    dec_close(d);
    RET(hle_va(s), 4);
}
static void f_Sample_Free(void) {
    sample_t *s = sample_of(A32(0));
    if (s) {
        pthread_mutex_lock(&g_fm);
        for (int i = 0; i < g_nchan; i++) if (g_chan[i].s == s) chan_stop(&g_chan[i]);
        pthread_mutex_unlock(&g_fm);
        free(s->pcm);
        s->magic = 0;
        hle_free(s);
    }
    RETV(1);
}
static void f_Sample_GetLength(void) { sample_t *s = sample_of(A32(0)); RET(s ? s->frames : 0, 1); }
static void f_Sample_GetMode(void) { sample_t *s = sample_of(A32(0)); RET(s ? s->mode : 0, 1); }
static void f_Sample_GetDefaults(void) {                 /* (sample, &rate, &volume, &pan, &priority) */
    sample_t *s = sample_of(A32(0));
    if (s && A32(1)) MEM32(A32(1)) = (uint32_t)s->rate;
    if (s && A32(2)) MEM32(A32(2)) = 255;
    if (s && A32(3)) MEM32(A32(3)) = 128;
    if (s && A32(4)) MEM32(A32(4)) = 128;
    RET(s != NULL, 5);
}

/* ---- channels ---- */
static uint32_t play_sample(int want, sample_t *s, int paused) {
    pthread_mutex_lock(&g_fm);
    int i = s ? chan_take(want, 128) : -1;
    if (i >= 0) g_chan[i].s = s, g_chan[i].pan = s->channels == 2 ? FSOUND_STEREOPAN : 128, g_chan[i].paused = paused;
    pthread_mutex_unlock(&g_fm);
    TRACE("PlaySound(%08X) on channel %d%s\n", s ? hle_va(s) : 0, i, paused ? ", paused" : "");
    return (uint32_t)i;
}
static void f_PlaySound(void) { uint32_t r = play_sample((int)A32(0), sample_of(A32(1)), 0); RET(r, 2); }
static void f_PlaySoundEx(void) { uint32_t r = play_sample((int)A32(0), sample_of(A32(1)), A32(3) & 0xFFu); RET(r, 4); }   /* (channel, sample, DSP unit, paused) */
static void f_StopSound(void) {
    chan_t *c = chan_of(A32(0));
    pthread_mutex_lock(&g_fm);
    for (int i = 0; i < g_nchan; i++) if (g_chan[i].playing && (c == &g_chan[i] || (int32_t)A32(0) == FSOUND_ALL)) chan_stop(&g_chan[i]);
    pthread_mutex_unlock(&g_fm);
    RET(c || (int32_t)A32(0) == FSOUND_ALL, 1);
}
static void f_IsPlaying(void) { chan_t *c = chan_of(A32(0)); RET(c && c->playing, 1); }
/* One value of one channel, or of all of them. */
#define FOR_CHANNELS(h, WHAT) do { \
        chan_t *one = chan_of(h); \
        int all = (int32_t)(h) == FSOUND_ALL; \
        pthread_mutex_lock(&g_fm); \
        for (int i = 0; i < g_nchan; i++) { chan_t *c = &g_chan[i]; if (all || c == one) { WHAT; } } \
        pthread_mutex_unlock(&g_fm); \
        ok = all || one; \
    } while (0)
static void f_SetPaused(void) {                          /* (channel, paused) */
    int ok, p = (A32(1) & 0xFFu) != 0;
    if ((int32_t)A32(0) == FSOUND_SYSTEM) { TRACE("everything %s\n", p ? "paused" : "goes on"); g_all_paused = p; RET(1, 2); }
    FOR_CHANNELS(A32(0), c->paused = p);
    RET(ok, 2);
}
static void f_SetVolume(void) { int ok, v = (int)A32(1) < 0 ? 0 : (int)A32(1) > 255 ? 255 : (int)A32(1); FOR_CHANNELS(A32(0), c->volume = v); RET(ok, 2); }
static void f_SetPan(void) { int ok, v = (int)A32(1) < -1 ? 0 : (int)A32(1) > 255 ? 255 : (int)A32(1); FOR_CHANNELS(A32(0), c->pan = v); RET(ok, 2); }
static void f_SetPriority(void) { int ok, v = (int)A32(1) & 0xFF; FOR_CHANNELS(A32(0), c->priority = v); RET(ok, 2); }
static void f_SetCurrentPosition(void) {                 /* (channel, frame) */
    chan_t *c = chan_of(A32(0));
    pthread_mutex_lock(&g_fm);
    if (c && c->s) c->pos = A32(1) < c->s->frames ? A32(1) : 0;
    pthread_mutex_unlock(&g_fm);
    RET(c != NULL, 2);
}
static void f_GetCurrentLevels(void) {                   /* (channel, &left, &right) */
    chan_t *c = chan_of(A32(0));
    if (c && A32(1)) MEMF(A32(1)) = c->level[0];
    if (c && A32(2)) MEMF(A32(2)) = c->level[1];
    RET(c != NULL, 3);
}

/* ---- streams ---- */
static void f_Stream_OpenFile(void) {                    /* (name, mode, length) */
    uint32_t mode = A32(1);
    dec_t *d = (mode & 0x8000u) ? NULL : dec_open(ASTR(0));
    if (!d) { TRACE("Stream_OpenFile(\"%s\", 0x%X): none\n", (mode & 0x8000u) ? "memory" : ASTR(0), mode); RET(0, 3); }
    stream_t *st = (stream_t *)hle_alloc(sizeof *st);
    memset(st, 0, sizeof *st);
    st->magic = STREAM_MAGIC, st->mode = mode, st->d = d, st->chan = -1;
    st->buf = (int16_t *)malloc((size_t)STREAM_BUF * (size_t)d->channels * 2);
    TRACE("Stream_OpenFile(\"%s\", 0x%X) -> %08X: %llu frames at %d Hz, %d channel(s)\n", ASTR(0), mode, hle_va(st), (unsigned long long)d->frames, d->rate, d->channels);
    RET(hle_va(st), 3);
}
static void stream_stop(stream_t *st) {                  /* with the lock held */
    if (st->chan >= 0) chan_stop(&g_chan[st->chan]);
    not_ended(st);
}
static void stream_rewind(stream_t *st, uint64_t frame) {   /* with the lock held */
    dec_seek(st->d, frame);
    st->n = 0, st->at = 0, st->over = 0, st->base = st->d->next;
}
static void f_Stream_Play(void) {                        /* (channel, stream) */
    stream_t *st = stream_of(A32(1));
    int i = -1;
    pthread_mutex_lock(&g_fm);
    if (st) {
        stream_stop(st);
        if (st->over) stream_rewind(st, 0);              /* it had come to its end: from the start again */
        i = chan_take((int)A32(0), STREAM_PRIORITY);
        if (i >= 0) g_chan[i].st = st, g_chan[i].pan = FSOUND_STEREOPAN, st->chan = i;
    }
    pthread_mutex_unlock(&g_fm);
    TRACE("Stream_Play(%08X) on channel %d\n", A32(1), i);
    RET(i, 2);
}
static void f_Stream_Stop(void) {
    stream_t *st = stream_of(A32(0));
    pthread_mutex_lock(&g_fm);
    if (st) stream_stop(st), stream_rewind(st, 0);
    pthread_mutex_unlock(&g_fm);
    RET(st != NULL, 1);
}
static void f_Stream_Close(void) {
    stream_t *st = stream_of(A32(0));
    if (st) {
        pthread_mutex_lock(&g_fm);
        stream_stop(st);
        st->magic = 0;
        pthread_mutex_unlock(&g_fm);
        dec_close(st->d);
        free(st->buf);
        hle_free(st);
    }
    TRACE("Stream_Close(%08X)\n", A32(0));
    RET(st != NULL, 1);
}
static void f_Stream_SetEndCallback(void) {              /* (stream, function, parameter) */
    stream_t *st = stream_of(A32(0));
    pthread_mutex_lock(&g_fm);
    if (st) { st->cb = A32(1), st->cb_param = A32(2); if (!st->cb) not_ended(st); }
    pthread_mutex_unlock(&g_fm);
    RET(st != NULL, 3);
}
static void f_Stream_GetLengthMs(void) { stream_t *st = stream_of(A32(0)); RET(st ? (uint32_t)(st->d->frames * 1000 / (uint64_t)st->d->rate) : 0, 1); }
static void f_Stream_GetTime(void) {
    stream_t *st = stream_of(A32(0));
    uint64_t f = 0;
    pthread_mutex_lock(&g_fm);
    if (st) f = st->base + (uint64_t)st->at;
    if (st && st->d->frames && f > st->d->frames) f %= st->d->frames;   /* a loop */
    pthread_mutex_unlock(&g_fm);
    RET(st ? (uint32_t)(f * 1000 / (uint64_t)st->d->rate) : 0, 1);
}
static void f_Stream_SetTime(void) {                     /* (stream, ms) */
    stream_t *st = stream_of(A32(0));
    pthread_mutex_lock(&g_fm);
    if (st) stream_rewind(st, (uint64_t)A32(1) * (uint64_t)st->d->rate / 1000);
    pthread_mutex_unlock(&g_fm);
    RET(st != NULL, 2);
}

const win32hle_shim win32hle_fmod[] = {
    { "_FSOUND_GetVersion@0", f_GetVersion },
    { "_FSOUND_SetOutput@4", f_yes1 }, { "_FSOUND_SetDriver@4", f_yes1 }, { "_FSOUND_SetMixer@4", f_yes1 },
    { "_FSOUND_SetBufferSize@4", f_yes1 }, { "_FSOUND_SetHWND@4", f_yes1 },
    { "_FSOUND_SetMinHardwareChannels@4", f_yes1 }, { "_FSOUND_SetMaxHardwareChannels@4", f_yes1 },
    { "_FSOUND_GetNumDrivers@0", f_GetNumDrivers }, { "_FSOUND_GetDriverName@4", f_GetDriverName },
    { "_FSOUND_GetDriverCaps@8", f_GetDriverCaps }, { "_FSOUND_GetOutputHandle@0", f_none0 },
    { "_FSOUND_GetNumHardwareChannels@0", f_none0 }, { "_FSOUND_GetMaxChannels@0", f_GetMaxChannels },
    { "_FSOUND_Init@12", f_Init }, { "_FSOUND_Close@0", f_Close },
    { "_FSOUND_Sample_Load@16", f_Sample_Load }, { "_FSOUND_Sample_Free@4", f_Sample_Free },
    { "_FSOUND_Sample_GetLength@4", f_Sample_GetLength }, { "_FSOUND_Sample_GetMode@4", f_Sample_GetMode },
    { "_FSOUND_Sample_GetDefaults@20", f_Sample_GetDefaults }, { "_FSOUND_Sample_SetMinMaxDistance@12", f_yes3 },
    { "_FSOUND_PlaySound@8", f_PlaySound }, { "_FSOUND_PlaySoundEx@16", f_PlaySoundEx },
    { "_FSOUND_StopSound@4", f_StopSound }, { "_FSOUND_IsPlaying@4", f_IsPlaying },
    { "_FSOUND_SetPaused@8", f_SetPaused }, { "_FSOUND_SetVolume@8", f_SetVolume }, { "_FSOUND_SetPan@8", f_SetPan },
    { "_FSOUND_SetPriority@8", f_SetPriority }, { "_FSOUND_SetCurrentPosition@8", f_SetCurrentPosition },
    { "_FSOUND_GetCurrentLevels@12", f_GetCurrentLevels },
    { "_FSOUND_3D_Listener_SetAttributes@32", f_none8 }, { "_FSOUND_3D_Listener_SetDistanceFactor@4", f_none1 },
    { "_FSOUND_3D_Listener_SetRolloffFactor@4", f_none1 }, { "_FSOUND_3D_SetAttributes@12", f_yes3 },
    { "_FSOUND_3D_Update@0", f_yes0 },
    { "_FSOUND_Stream_OpenFile@12", f_Stream_OpenFile }, { "_FSOUND_Stream_Close@4", f_Stream_Close },
    { "_FSOUND_Stream_Play@8", f_Stream_Play }, { "_FSOUND_Stream_Stop@4", f_Stream_Stop },
    { "_FSOUND_Stream_SetEndCallback@12", f_Stream_SetEndCallback },
    { "_FSOUND_Stream_GetLengthMs@4", f_Stream_GetLengthMs }, { "_FSOUND_Stream_GetTime@4", f_Stream_GetTime },
    { "_FSOUND_Stream_SetTime@8", f_Stream_SetTime },
    { 0, 0 }
};
