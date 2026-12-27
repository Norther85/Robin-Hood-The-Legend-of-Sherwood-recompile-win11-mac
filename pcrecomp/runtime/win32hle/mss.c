/*
 * mss.c - Miles (mss32.dll, RAD's Miles Sound System 4 to 6) for the games
 * that call it: its file and memory helpers; the digital driver, its samples
 * and its .wav streams, mixed here (Commandos: Behind Enemy Lines); Red Book
 * audio, the CD's music, played from the disc image (cdrom.c); and the RIB
 * provider lookup that hands out an ASI codec, here an MP3 decoder on ffmpeg.
 * 3D samples (Jagged Alliance 2 binds to them) are the same voices with a
 * place in the game's space.
 *
 * Civilization III's sound.dll streams its music this way: it finds the
 * provider for "ASI codec" / "Input file types" by the file's name, asks it
 * (RIB_request_interface) for the "ASI stream" functions and attribute ids,
 * opens a stream with a callback that hands over the compressed bytes, and
 * pulls 16-bit PCM out with ASI_stream_process into its DirectSound buffers.
 *
 * In this Miles a RIB_INTERFACE_ENTRY is { type, name, token, subtype } and
 * token is where the answer goes: a function's address, or an attribute's
 * id. Everything here is stdcall. Without HLE_WITH_FFMPEG there is no
 * provider, as with a Miles install missing its MP3 codec.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "win32hle.h"

/* ---- files and memory ---- */
static void mss_reset(void);
static void a_startup(void) { mss_reset(); RET(1, 0); }   /* the preferences back to their defaults, as Miles does */
static void a_shutdown(void) { mss_reset(); RETV(0); }   /* every sample and stream stopped and let go */
static void a_set_redist_directory(void) { static char dir[260]; RETP(dir, 1); }   /* the previous one */
static void a_mem_alloc_lock(void) { RETP(hle_alloc(A32(0)), 1); }
static void a_mem_free_lock(void) { hle_free(APTR(0)); RETV(1); }
static long whole_file(const char *name, void *dest, void **out) {   /* its size; read into dest or a new block */
    char host[1024];
    FILE *f = name && hle_host_path(name, host, sizeof host) ? fopen(host, "rb") : NULL;
    long n = -1;
    if (f && fseek(f, 0, SEEK_END) == 0) n = ftell(f), rewind(f);
    if (f && out && n >= 0) {
        *out = dest ? dest : hle_alloc((uint32_t)n);
        if (*out && fread(*out, 1, (size_t)n, f) != (size_t)n) { if (!dest) hle_free(*out); *out = NULL; }
    }
    if (f) fclose(f);
    return n;
}
static void a_file_size(void) { RET((uint32_t)whole_file(ASTR(0), NULL, NULL), 1); }
static void a_file_read(void) {                          /* (name, dest): dest NULL makes a block */
    void *p = NULL;
    whole_file(ASTR(0), APTR(1), &p);
    RETP(p, 2);
}

#ifndef HLE_WITH_FFMPEG
static void r_find_file_provider(void) { RET(0, 3); }
static void r_request_interface(void) { RET(1, 4); }
#else
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>

/* Attributes and preferences, by the names a caller asks for: the id is the
 * index here. */
enum { IN_BITRATE = 1, IN_RATE, IN_WIDTH, IN_CHANNELS, OUT_BITRATE, OUT_RATE, OUT_WIDTH, OUT_CHANNELS, POSITION,
       PERCENT, MIN_BLOCK, RAW_RATE, RAW_WIDTH, RAW_CHANNELS, REQ_BITRATE, REQ_RATE, REQ_WIDTH, REQ_CHANNELS, LAYER, NATTR };
static const char *const k_attr[NATTR] = { "", "Input bit rate", "Input sample rate", "Input sample width", "Input channels",
    "Output bit rate", "Output sample rate", "Output sample width", "Output channels", "Position", "Percent done",
    "Minimum input block size", "Raw source sample rate", "Raw source sample width", "Raw source channels",
    "Requested bit rate", "Requested sample rate", "Requested sample width", "Requested channels", "Layer" };

typedef struct {
    uint32_t user, fetch, total, pos;                    /* the caller's: its fetch callback reads its file */
    int32_t pref[NATTR];
    AVFormatContext *fmt;
    AVIOContext *io;
    AVCodecContext *dec;
    SwrContext *swr;
    AVFrame *frame;
    AVPacket *pkt;
    int as, rate, channels, eof;
    int16_t *pcm;                                        /* decoded and not yet handed out */
    int pcm_n, pcm_at, pcm_cap;
    uint8_t *fetch_buf;                                  /* guest-visible: the callback writes into it */
} asi_t;

/* S32 fetch(U32 user, void *dest, S32 bytes, S32 offset): offset -1 reads on. */
/* Never past the stream's end: the caller's callback copies what is asked
 * from its own buffer (Civilization III's sound.dll ran off its end). */
static int io_read(void *opaque, uint8_t *buf, int n) {
    asi_t *s = (asi_t *)opaque;
    if (n > 65536) n = 65536;
    if (s->total && s->pos >= s->total) return AVERROR_EOF;
    if (s->total && (uint32_t)n > s->total - s->pos) n = (int)(s->total - s->pos);
    uint32_t a[4] = { s->user, hle_va(s->fetch_buf), (uint32_t)n, s->pos };
    int got = (int)hle_call_guest(s->fetch, 4, a);
    if (got <= 0) return AVERROR_EOF;
    memcpy(buf, s->fetch_buf, (size_t)got);
    s->pos += (uint32_t)got;
    return got;
}
static int64_t io_seek(void *opaque, int64_t off, int whence) {
    asi_t *s = (asi_t *)opaque;
    whence &= ~AVSEEK_FORCE;
    if (whence == AVSEEK_SIZE) return s->total ? (int64_t)s->total : -1;
    int64_t to = whence == SEEK_SET ? off : whence == SEEK_CUR ? s->pos + off : whence == SEEK_END && s->total ? s->total + off : -1;
    if (to < 0 || (s->total && to > s->total)) return -1;
    s->pos = (uint32_t)to;
    return to;
}

static void asi_free(asi_t *s) {
    if (s->swr) swr_free(&s->swr);
    if (s->dec) avcodec_free_context(&s->dec);
    if (s->fmt) avformat_close_input(&s->fmt);
    if (s->io) { av_freep(&s->io->buffer); avio_context_free(&s->io); }
    av_frame_free(&s->frame);
    av_packet_free(&s->pkt);
    free(s->pcm), hle_free(s->fetch_buf), free(s);
}

/* The output: what the caller requested, else the stream's own. */
static int out_rate(const asi_t *s) { return s->pref[REQ_RATE] > 0 ? s->pref[REQ_RATE] : s->rate; }
static int out_channels(const asi_t *s) { return s->pref[REQ_CHANNELS] == 1 || s->pref[REQ_CHANNELS] == 2 ? s->pref[REQ_CHANNELS] : s->channels; }

static int setup_swr(asi_t *s) {
    if (s->swr) swr_free(&s->swr);
    AVChannelLayout out = out_channels(s) == 2 ? (AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO : (AVChannelLayout)AV_CHANNEL_LAYOUT_MONO;
    swr_alloc_set_opts2(&s->swr, &out, AV_SAMPLE_FMT_S16, out_rate(s), &s->dec->ch_layout, s->dec->sample_fmt, s->dec->sample_rate, 0, NULL);
    return s->swr && swr_init(s->swr) == 0;
}

/* Decode until there is PCM to hand out, or the stream has ended. */
static int refill(asi_t *s) {
    while (s->pcm_at >= s->pcm_n && !s->eof) {
        int r = avcodec_receive_frame(s->dec, s->frame);
        if (r == 0) {
            if (!s->swr && !setup_swr(s)) { s->eof = 1; break; }
            int max = swr_get_out_samples(s->swr, s->frame->nb_samples), ch = out_channels(s);
            if (max * ch > s->pcm_cap) s->pcm_cap = max * ch, s->pcm = (int16_t *)realloc(s->pcm, (size_t)s->pcm_cap * 2);
            uint8_t *o = (uint8_t *)s->pcm;
            int n = swr_convert(s->swr, &o, max, (const uint8_t **)s->frame->extended_data, s->frame->nb_samples);
            s->pcm_n = n > 0 ? n * ch : 0, s->pcm_at = 0;
            continue;
        }
        if (r != AVERROR(EAGAIN)) { s->eof = 1; break; }
        if (av_read_frame(s->fmt, s->pkt) < 0) { avcodec_send_packet(s->dec, NULL); continue; }
        if (s->pkt->stream_index == s->as) avcodec_send_packet(s->dec, s->pkt);
        av_packet_unref(s->pkt);
    }
    return s->pcm_at < s->pcm_n;
}

static void s_open(void) {                               /* (user, fetch_cb, total_size) -> stream */
    asi_t *s = (asi_t *)calloc(1, sizeof *s);
    s->user = A32(0), s->fetch = A32(1), s->total = A32(2);
    s->fetch_buf = (uint8_t *)hle_alloc(65536);
    s->io = avio_alloc_context((uint8_t *)av_malloc(65536), 65536, 0, s, io_read, NULL, io_seek);
    s->fmt = avformat_alloc_context();
    s->fmt->pb = s->io;
    if (avformat_open_input(&s->fmt, NULL, av_find_input_format("mp3"), NULL) < 0 || avformat_find_stream_info(s->fmt, NULL) < 0) {
        fprintf(stderr, "[mss] ASI_stream_open: not an MP3 stream\n");
        s->fmt = NULL;
        asi_free(s);
        RET(0, 3);
    }
    s->as = av_find_best_stream(s->fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    const AVCodec *c = s->as >= 0 ? avcodec_find_decoder(s->fmt->streams[s->as]->codecpar->codec_id) : NULL;
    s->dec = c ? avcodec_alloc_context3(c) : NULL;
    if (!s->dec || avcodec_parameters_to_context(s->dec, s->fmt->streams[s->as]->codecpar) < 0 || avcodec_open2(s->dec, c, NULL) < 0) {
        fprintf(stderr, "[mss] ASI_stream_open: no MP3 decoder\n");
        asi_free(s);
        RET(0, 3);
    }
    s->rate = s->dec->sample_rate, s->channels = s->dec->ch_layout.nb_channels > 1 ? 2 : 1;
    s->frame = av_frame_alloc(), s->pkt = av_packet_alloc();
    RETP(s, 3);
}
static void s_process(void) {                            /* (stream, buffer, bytes) -> bytes written */
    asi_t *s = (asi_t *)APTR(0);
    int16_t *out = (int16_t *)APTR(1);
    int want = (int)A32(2) / 2, n = 0;
    while (s && n < want && refill(s)) {
        int k = s->pcm_n - s->pcm_at < want - n ? s->pcm_n - s->pcm_at : want - n;
        memcpy(out + n, s->pcm + s->pcm_at, (size_t)k * 2);
        n += k, s->pcm_at += k;
    }
    RET((uint32_t)n * 2, 3);
}
static void s_seek(void) {                               /* (stream, offset): back to the start, or on from a byte */
    asi_t *s = (asi_t *)APTR(0);
    int32_t off = (int32_t)A32(1);
    if (s) {
        if (off >= 0) av_seek_frame(s->fmt, s->as, off, AVSEEK_FLAG_BYTE | AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(s->dec);
        s->eof = 0, s->pcm_n = s->pcm_at = 0;
    }
    RET(0, 2);
}
static void s_attribute(void) {                          /* (stream, attribute id) -> its value */
    asi_t *s = (asi_t *)APTR(0);
    uint32_t a = A32(1), v = 0;
    if (s) switch (a) {
        case IN_BITRATE: v = (uint32_t)(s->dec->bit_rate > 0 ? s->dec->bit_rate : 128000); break;
        case IN_RATE: v = (uint32_t)s->rate; break;
        case IN_WIDTH: case OUT_WIDTH: v = 16; break;
        case IN_CHANNELS: v = (uint32_t)s->channels; break;
        case OUT_BITRATE: v = (uint32_t)(out_rate(s) * out_channels(s) * 16); break;
        case OUT_RATE: v = (uint32_t)out_rate(s); break;
        case OUT_CHANNELS: v = (uint32_t)out_channels(s); break;
        case POSITION: v = s->pos; break;
        case PERCENT: v = s->total ? (uint32_t)((uint64_t)s->pos * 100 / s->total) : 0; break;
        case MIN_BLOCK: v = 4096; break;
        default: if (a < NATTR) v = (uint32_t)s->pref[a];
    }
    RET(v, 2);
}
static void s_set_preference(void) {                     /* (stream, preference id, &value) -> the previous */
    asi_t *s = (asi_t *)APTR(0);
    uint32_t p = A32(1), prev = 0;
    if (s && p < NATTR && A32(2)) {
        prev = (uint32_t)s->pref[p], s->pref[p] = (int32_t)MEM32(A32(2));
        if (s->swr && (p == REQ_RATE || p == REQ_CHANNELS)) swr_free(&s->swr);   /* the output changed: set up again */
    }
    RET(prev, 3);
}
static void s_close(void) { if (A32(0)) asi_free((asi_t *)APTR(0)); RET(0, 1); }
static void s_error(void) { static char none[] = ""; RETP(none, 0); }

static const win32hle_shim g_asi[] = {
    { "mss:ASI_stream_open", s_open }, { "mss:ASI_stream_process", s_process }, { "mss:ASI_stream_seek", s_seek },
    { "mss:ASI_stream_attribute", s_attribute }, { "mss:ASI_stream_set_preference", s_set_preference },
    { "mss:ASI_stream_close", s_close }, { "mss:ASI_error", s_error }, { 0, 0 } };

/* RIB_find_file_provider(interface, property, file name): the MP3 codec. */
#define MP3_PROVIDER 0x4D503301u
static void r_find_file_provider(void) {
    const char *iface = ASTR(0), *name = ASTR(2);
    const char *dot = name ? strrchr(name, '.') : NULL;
    RET(iface && !strcmp(iface, "ASI codec") && dot && !strcasecmp(dot, ".mp3") ? MP3_PROVIDER : 0u, 3);
}
/* RIB_request_interface(provider, interface, count, entries): each entry's
 * answer stored where its token points. */
static void r_request_interface(void) {
    static int registered;
    if (!registered) win32hle_register(g_asi), registered = 1;
    uint32_t list = A32(3);
    if (A32(0) != MP3_PROVIDER) RET(1, 4);               /* RIB_NOT_FOUND */
    for (uint32_t i = 0; i < A32(2); i++) {
        uint32_t e = list + 16 * i, type = MEM32(e), token = MEM32(e + 8), v = 0;
        const char *name = (const char *)hle_ptr(MEM32(e + 4));
        if (type == 0) {                                 /* RIB_FUNCTION */
            char full[64];
            snprintf(full, sizeof full, "mss:%s", name);
            v = hle_resolve(full);
        } else {
            for (uint32_t k = 1; k < NATTR; k++) if (!strcmp(name, k_attr[k])) v = k;
        }
        if (!v) fprintf(stderr, "[mss] %s has no \"%s\"\n", ASTR(1), name);
        if (token) MEM32(token) = v;
    }
    RET(0, 4);
}
#endif


/* ---- the digital driver (AIL_waveOutOpen): samples and streams ----
 *
 * Every sample and every stream is a voice, mixed here at 44.1 kHz stereo by
 * a thread of its own into one host stream (dsound.c), about 50 ms ahead of
 * the speakers. A sample's sound is decoded whole when the game hands it
 * over (AIL_set_sample_file: a .wav image in guest memory, PCM or IMA ADPCM);
 * a stream reads its .wav file a piece at a time as it plays. Volume and pan
 * are Miles' 0..127 (pan 64 is the middle), status one of SMP_*. A handle is
 * a small zeroed guest block, so a game that looks inside one reads zeros
 * rather than faulting. HLE_MSSTRACE=1 logs the calls.
 */
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MSS_RATE 44100
#define MAX_VOICES 48
enum { SMP_FREE = 1, SMP_DONE = 2, SMP_PLAYING = 4, SMP_STOPPED = 8 };

typedef struct { int tag, channels, rate, bits, align, spb; uint32_t data_off, data_len; } wavinfo;
typedef struct {
    uint32_t h;                                          /* the guest's handle; 0: a free slot */
    int used, stream, status, volume, pan, loops, played;
    int rate;                                            /* in Hz: the sound's own, until the game sets another */
    wavinfo w;
    int16_t *pcm;                                        /* the whole sound, or the stream's piece of it */
    uint32_t frames, cap;
    uint32_t loop_from, loop_to;                         /* a sample's loop block, in frames; to 0: its end */
    double pos;                                          /* in frames of pcm */
    int fd;                                              /* a stream's file (-1: none), where its .wav starts in it, */
    long base;                                           /* and where in its data it is */
    uint32_t data_pos, before;                           /* before: the frames of its earlier pieces */
    int is3d;                                            /* a 3D sample: where it is in the game's space, how near */
    float at[3], near_d, far_d;                          /* it is at full volume, and how far off silent */
    char name[64];
} voice_t;

static voice_t g_voice[MAX_VOICES];
static pthread_mutex_t g_mss = PTHREAD_MUTEX_INITIALIZER;
static int g_out = -1, g_master = 127, g_mixing;
static uint32_t g_dig, g_redbook;
static int32_t g_pref[64];
int hle_mss_waveout_only;
static int mss_trace(void) { static int on = -1; if (on < 0) on = getenv("HLE_MSSTRACE") != NULL; return on; }
#define TRACE(...) do { if (mss_trace()) fprintf(stderr, "[mss] " __VA_ARGS__); } while (0)
/* A handle's block is as big as Miles 3.6's SAMPLE (0x8D4 bytes), with the
 * driver at +4 and the status at +8 kept as Miles keeps them, for a game that
 * reads them there. */
#define SAMPLE_BLOCK 0x900
static void set_status(voice_t *v, int st) { v->status = st; MEM32(v->h + 8) = (uint32_t)st; }

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | rd16(p + 2) << 16; }

/* A .wav's format and where its samples are; total bounds the data (the
 * image's size, or the file's). */
static int wav_parse(const uint8_t *p, uint32_t n, uint32_t total, wavinfo *w) {
    memset(w, 0, sizeof *w);
    if (n < 12 || memcmp(p, "RIFF", 4) || memcmp(p + 8, "WAVE", 4)) return 0;
    int fmt = 0;
    for (uint32_t o = 12; o + 8 <= n;) {
        uint32_t len = rd32(p + o + 4);
        if (!memcmp(p + o, "fmt ", 4) && len >= 16 && o + 24 <= n) {
            const uint8_t *f = p + o + 8;
            w->tag = (int)rd16(f), w->channels = (int)rd16(f + 2), w->rate = (int)rd32(f + 4);
            w->align = (int)rd16(f + 12), w->bits = (int)rd16(f + 14);
            if (len >= 20 && o + 28 <= n) w->spb = (int)rd16(f + 18);
            fmt = 1;
        } else if (!memcmp(p + o, "data", 4)) {
            w->data_off = o + 8, w->data_len = len;
            if (w->data_off > total) return 0;
            if (w->data_len > total - w->data_off) w->data_len = total - w->data_off;
            break;
        }
        o += 8 + len + (len & 1);
    }
    if (!fmt || !w->data_off || w->channels < 1 || w->channels > 2 || w->rate <= 0 || w->align <= 0) return 0;
    if (w->tag == 1 && (w->bits == 8 || w->bits == 16)) return 1;
    if (w->tag == 0x11 && w->bits == 4) {                /* IMA ADPCM */
        if (w->spb <= 0) w->spb = (w->align - 4 * w->channels) * 8 / (4 * w->channels) + 1;
        return w->spb > 0;
    }
    return 0;
}

static const int16_t ima_step[89] = { 7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
    494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
    3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
    18500, 20350, 22385, 24623, 27086, 29794, 32767 };
static int16_t ima_nibble(int *pred, int *idx, int nib) {
    static const int8_t adj[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
    int step = ima_step[*idx], d = step >> 3;
    if (nib & 1) d += step >> 2;
    if (nib & 2) d += step >> 1;
    if (nib & 4) d += step;
    *pred += nib & 8 ? -d : d;
    *pred = *pred > 32767 ? 32767 : *pred < -32768 ? -32768 : *pred;
    *idx += adj[nib & 7];
    *idx = *idx < 0 ? 0 : *idx > 88 ? 88 : *idx;
    return (int16_t)*pred;
}
/* Decode len bytes of a .wav's data into out (room for its frames, plus 8
 * for an ADPCM block's tail); the frames made. */
static uint32_t wav_decode(const wavinfo *w, const uint8_t *src, uint32_t len, int16_t *out) {
    int ch = w->channels;
    uint32_t n = 0;
    if (w->tag == 1) {
        uint32_t frames = len / (uint32_t)w->align;
        for (uint32_t i = 0; i < frames * (uint32_t)ch; i++)
            out[i] = w->bits == 8 ? (int16_t)((src[i] - 128) << 8) : (int16_t)rd16(src + 2 * i);
        return frames;
    }
    for (uint32_t o = 0; o + 4u * (uint32_t)ch <= len; o += (uint32_t)w->align) {
        const uint8_t *b = src + o, *end = src + (o + (uint32_t)w->align <= len ? o + (uint32_t)w->align : len);
        int16_t *q = out + (size_t)n * ch;
        int pred[2], idx[2];
        for (int c = 0; c < ch; c++) {
            pred[c] = (int16_t)rd16(b + 4 * c), idx[c] = b[4 * c + 2] > 88 ? 88 : b[4 * c + 2];
            q[c] = (int16_t)pred[c];
        }
        uint32_t k = 1;
        for (const uint8_t *p = b + 4 * ch; k < (uint32_t)w->spb && p + 4 * ch <= end; p += 4 * ch, k += 8)
            for (int c = 0; c < ch; c++)
                for (int j = 0; j < 4; j++) {
                    q[(k + 2 * j) * ch + c] = ima_nibble(&pred[c], &idx[c], p[c * 4 + j] & 15);
                    q[(k + 2 * j + 1) * ch + c] = ima_nibble(&pred[c], &idx[c], p[c * 4 + j] >> 4);
                }
        n += k < (uint32_t)w->spb ? k : (uint32_t)w->spb;
    }
    return n;
}
static uint32_t wav_frames_max(const wavinfo *w, uint32_t len) {
    return w->tag == 1 ? len / (uint32_t)w->align : (len / (uint32_t)w->align + 1) * (uint32_t)w->spb;
}

/* A stream's next piece from its file: 0 at the end of its data. */
static int stream_fill(voice_t *v) {
    enum { PIECE = 8192 };
    uint32_t left = v->w.data_len - v->data_pos;
    uint32_t bytes = v->w.tag == 1 ? PIECE * (uint32_t)v->w.align : (PIECE / (uint32_t)v->w.spb + 1) * (uint32_t)v->w.align;
    if (bytes > left) bytes = left;
    if (v->fd < 0 || !bytes) return 0;
    static uint8_t raw[(PIECE + 64) * 4 * 2];
    if (bytes > sizeof raw) bytes = sizeof raw - sizeof raw % (uint32_t)v->w.align;
    /* read by place: the file may be one the game reads too, through the same
     * handle (an archive), and must not have its position moved under it */
    ssize_t got = pread(v->fd, raw, bytes, (off_t)v->base + v->w.data_off + v->data_pos);
    if (got <= 0) return 0;
    v->before = v->data_pos ? v->before + v->frames : 0;
    uint32_t need = wav_frames_max(&v->w, (uint32_t)got) + 8;
    if (need > v->cap) v->cap = need, v->pcm = (int16_t *)realloc(v->pcm, (size_t)need * 2 * sizeof(int16_t));
    v->frames = wav_decode(&v->w, raw, (uint32_t)got, v->pcm);
    v->data_pos += (uint32_t)got;
    return v->frames > 0;
}

/* A byte count of a .wav's data, as Miles counts, in frames. */
static uint32_t frames_in(const wavinfo *w, uint32_t bytes) {
    uint32_t align = (uint32_t)w->align, ch = (uint32_t)w->channels, n;
    if (!align) return 0;                                /* no sound in it yet */
    n = bytes / align;
    if (w->tag != 1)                                     /* IMA ADPCM: whole blocks, and a part of one */
        n = n * (uint32_t)w->spb + (bytes % align > 4 * ch ? (bytes % align - 4 * ch) * 2 / ch : 0);
    return n;
}
/* A byte offset into a sample's data, in the frames it was decoded to. */
static uint32_t frame_at(const voice_t *v, uint32_t off) {
    uint32_t n = frames_in(&v->w, off);
    return n < v->frames ? n : v->frames;
}
/* Where this pass of a voice ends: at its loop block's end while it has to go round again. */
static uint32_t pass_end(const voice_t *v) {
    int again = v->loops == 0 || v->played + 1 < v->loops;
    return again && v->loop_to && v->loop_to < v->frames ? v->loop_to : v->frames;
}

/* The 3D listener, as AIL_set_3D_position and _orientation put it: Miles'
 * space is left-handed (DirectSound's), so its right is up x face. */
static float g_lat[3], g_lface[3] = { 0, 0, 1 }, g_lup[3] = { 0, 1, 0 };
/* A 3D sample's part of the volume: Miles' own provider's rolloff (full up to
 * the near distance, near/d past it, nothing past the far one), and left and
 * right from where it is to the listener's right. */
static void gains_3d(const voice_t *v, float *gl, float *gr) {
    float to[3] = { v->at[0] - g_lat[0], v->at[1] - g_lat[1], v->at[2] - g_lat[2] };
    float r[3] = { g_lup[1] * g_lface[2] - g_lup[2] * g_lface[1], g_lup[2] * g_lface[0] - g_lup[0] * g_lface[2],
                   g_lup[0] * g_lface[1] - g_lup[1] * g_lface[0] };
    float rl = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]), d = sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
    float k = v->far_d > 0 && d > v->far_d ? 0 : v->near_d > 0 && d > v->near_d ? v->near_d / d : 1.0f;
    float pan = d > 0.01f && rl > 1e-6f ? (to[0] * r[0] + to[1] * r[1] + to[2] * r[2]) / (d * rl) : 0;
    pan = pan > 1 ? 1 : pan < -1 ? -1 : pan;
    *gl *= k * (1.0f - 0.7f * (pan > 0 ? pan : 0));
    *gr *= k * (1.0f + 0.7f * (pan < 0 ? pan : 0));
}

/* Mix one voice into acc (n stereo frames at MSS_RATE). */
static void mix_voice(voice_t *v, float *acc, int n) {
    double step = (double)v->rate / MSS_RATE;
    float g = (float)v->volume / 127.0f * (float)g_master / 127.0f;
    float gl = g * (v->pan <= 64 ? 1.0f : (127.0f - (float)v->pan) / 63.0f);
    float gr = g * (v->pan >= 64 ? 1.0f : (float)v->pan / 64.0f);
    if (v->is3d) gains_3d(v, &gl, &gr);
    int ch = v->w.channels;
    uint32_t end = pass_end(v);
    for (int i = 0; i < n; i++) {
        while (v->pos >= end) {
            double over = v->pos - end;
            if (v->stream && stream_fill(v)) { v->pos = over, end = pass_end(v); continue; }   /* the file's next piece */
            v->played++;                                 /* the end: again (loop count 0 is for ever), or done */
            if (!v->frames || (v->loops != 0 && v->played >= v->loops)) { set_status(v, SMP_DONE); return; }
            v->pos = v->loop_from;
            if (v->stream) { v->data_pos = 0, v->frames = 0; if (!stream_fill(v)) { set_status(v, SMP_DONE); return; } }
            end = pass_end(v);
        }
        uint32_t f0 = (uint32_t)v->pos, f1 = f0 + 1 < v->frames ? f0 + 1 : f0;
        float k = (float)(v->pos - f0);
        const int16_t *a = v->pcm + (size_t)f0 * ch, *b = v->pcm + (size_t)f1 * ch;
        float l = a[0] + (b[0] - a[0]) * k, r = ch > 1 ? a[1] + (b[1] - a[1]) * k : l;
        acc[2 * i] += l * gl, acc[2 * i + 1] += r * gr;
        v->pos += step;
    }
}

static void *mixer(void *arg) {
    (void)arg;
    enum { CHUNK = 512, AHEAD = 2205 };
    static float acc[CHUNK * 2];
    static int16_t out[CHUNK * 2];
    for (;;) {
        if (g_out >= 0 && hle_audio_stream_queued(g_out) >= AHEAD) {
            struct timespec t = { 0, 4 * 1000000L };
            nanosleep(&t, NULL);
            continue;
        }
        memset(acc, 0, sizeof acc);
        pthread_mutex_lock(&g_mss);
        for (int i = 0; i < MAX_VOICES; i++)
            if (g_voice[i].used && g_voice[i].status == SMP_PLAYING) mix_voice(&g_voice[i], acc, CHUNK);
        pthread_mutex_unlock(&g_mss);
        for (int i = 0; i < CHUNK * 2; i++) out[i] = (int16_t)(acc[i] > 32767 ? 32767 : acc[i] < -32768 ? -32768 : acc[i]);
        if (g_out >= 0) hle_audio_stream_push(g_out, out, CHUNK);
        else { struct timespec t = { 0, (long)CHUNK * 1000000000L / MSS_RATE }; nanosleep(&t, NULL); }   /* no sound: keep time */
    }
    return NULL;
}

static voice_t *voice_of(uint32_t h) {
    for (int i = 0; h && i < MAX_VOICES; i++) if (g_voice[i].used && g_voice[i].h == h) return &g_voice[i];
    return NULL;
}
static voice_t *voice_new(int stream) {                  /* with g_mss held */
    for (int i = 0; i < MAX_VOICES; i++)
        if (!g_voice[i].used) {
            voice_t *v = &g_voice[i];
            uint32_t h = v->h ? v->h : hle_va(hle_alloc(SAMPLE_BLOCK));   /* a slot keeps its guest block */
            int16_t *pcm = v->pcm;
            uint32_t cap = v->cap;
            memset(v, 0, sizeof *v);
            v->h = h, v->pcm = pcm, v->cap = cap;
            v->used = 1, v->stream = stream, v->volume = 127, v->pan = 64, v->loops = 1, v->fd = -1;
            MEM32(h + 4) = g_dig;
            set_status(v, SMP_DONE);
            return v;
        }
    return NULL;
}
static void voice_free(voice_t *v) {                     /* with g_mss held */
    if (v->fd >= 0) close(v->fd), v->fd = -1;
    v->used = 0, v->frames = 0;
    set_status(v, SMP_FREE);
}

#define DIG_USE_WAVEOUT 15
static void mss_reset(void) {
    pthread_mutex_lock(&g_mss);
    for (int i = 0; i < MAX_VOICES; i++) if (g_voice[i].used) voice_free(&g_voice[i]);
    memset(g_pref, 0, sizeof g_pref);
    g_master = 127;
    pthread_mutex_unlock(&g_mss);
}
static void d_waveOutOpen(void) {                        /* (&driver, &hwaveout, device, format): 0 is success */
    if (hle_mss_waveout_only && !g_pref[DIG_USE_WAVEOUT]) {
        TRACE("AIL_waveOutOpen: no DirectSound here (hle_mss_waveout_only): the game is to ask for waveOut\n");
        if (A32(0)) MEM32(A32(0)) = 0;
        RET(0xFFFFFFFFu, 4);
    }
    pthread_mutex_lock(&g_mss);
    if (!g_dig) g_dig = hle_va(hle_alloc(256));
    if (!g_mixing) {
        g_out = hle_audio_stream_open(MSS_RATE, 2);
        pthread_t t;
        pthread_create(&t, NULL, mixer, NULL);
        pthread_detach(t);
        g_mixing = 1;
    }
    pthread_mutex_unlock(&g_mss);
    if (A32(0)) MEM32(A32(0)) = g_dig;
    if (A32(1)) MEM32(A32(1)) = 0x57410001u;
    TRACE("AIL_waveOutOpen: digital driver %08X, %d Hz stereo%s\n", g_dig, MSS_RATE, g_out < 0 ? " (no sound device)" : "");
    RET(0, 4);
}
/* (driver): its samples and streams go with it. The mixer stays, silent, for
 * the driver a game opens next (Jagged Alliance 2 tries DirectSound, then
 * waveOut). */
static void d_waveOutClose(void) {
    pthread_mutex_lock(&g_mss);
    for (int i = 0; i < MAX_VOICES; i++) if (g_voice[i].used) voice_free(&g_voice[i]);
    pthread_mutex_unlock(&g_mss);
    RETV(1);
}
/* (driver, &rate, &format, name), any of them NULL. The name is what Miles
 * calls a DirectSound with a driver under it; without one it starts with
 * "Emulated", which sends Jagged Alliance 2 to waveOut (sub_0046D840). */
static void d_digital_configuration(void) {
    if (A32(1)) MEM32(A32(1)) = MSS_RATE;
    if (A32(2)) MEM32(A32(2)) = 3;                       /* DIG_F_STEREO_16 */
    if (A32(3)) strcpy(ASTR(3), "DirectSound - MSS Mixer");
    RETV(4);
}
/* What went wrong last: nothing a game shows its player, so an empty text. */
static void d_last_error(void) { static uint32_t none; if (!none) none = hle_va(hle_alloc(4)); RET(none, 0); }
static void d_set_DirectSound_HWND(void) { RETV(2); }
static void d_set_preference(void) {                     /* (number, value): the previous value */
    uint32_t i = A32(0);
    int32_t old = i < 64 ? g_pref[i] : 0;
    if (i < 64) g_pref[i] = (int32_t)A32(1);
    RET((uint32_t)old, 2);
}
static void d_get_preference(void) { RET(A32(0) < 64 ? (uint32_t)g_pref[A32(0)] : 0u, 1); }
static void d_lock(void) { RETV(0); }                    /* every call here is whole on its own */
static void d_unlock(void) { RETV(0); }
static void d_set_digital_master_volume(void) { g_master = (int)A32(1) > 127 ? 127 : (int)A32(1) < 0 ? 0 : (int)A32(1); RETV(2); }
static void d_digital_master_volume(void) { RET((uint32_t)g_master, 1); }

static void d_allocate_sample_handle(void) {             /* (driver) */
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_new(0);
    pthread_mutex_unlock(&g_mss);
    if (!v) fprintf(stderr, "[mss] AIL_allocate_sample_handle: all %d in use\n", MAX_VOICES);
    RET(v ? v->h : 0u, 1);
}
static void d_release_sample_handle(void) {
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    if (v && !v->stream) voice_free(v);
    pthread_mutex_unlock(&g_mss);
    RETV(1);
}
static void d_init_sample(void) {                        /* the defaults: stopped, full volume, the middle, once */
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    if (v) set_status(v, SMP_DONE), v->volume = 127, v->pan = 64, v->loops = 1, v->frames = 0, v->pos = 0, v->loop_from = v->loop_to = 0;
    pthread_mutex_unlock(&g_mss);
    RETV(1);
}
/* The sound of a .wav image in the game's memory into a sample: 1 if it can
 * play it. size is the image's, 0 when the call does not say. */
static int load_sample(const char *call, uint32_t h, const uint8_t *img, uint32_t size) {
    wavinfo w;
    int ok = img && wav_parse(img, size && size < 4096 ? size : 4096, size ? size : 0x7FFFFFFFu, &w);
    if (ok) {
        uint32_t room = wav_frames_max(&w, w.data_len) + 8;
        int16_t *pcm = (int16_t *)malloc((size_t)room * 2 * sizeof(int16_t));
        uint32_t frames = pcm ? wav_decode(&w, img + w.data_off, w.data_len, pcm) : 0;
        pthread_mutex_lock(&g_mss);
        voice_t *v = voice_of(h);
        if (v && pcm) {
            free(v->pcm);
            v->pcm = pcm, v->cap = room, v->frames = frames, v->w = w, v->rate = w.rate, v->pos = 0, v->loop_from = v->loop_to = 0;
            set_status(v, SMP_DONE);
            pcm = NULL;
        } else ok = 0;
        pthread_mutex_unlock(&g_mss);
        free(pcm);
        TRACE("%s(%08X): %d Hz, %d ch, %d bit, %u frames\n", call, h, w.rate, w.channels, w.bits, frames);
    } else {
        static int said;
        if (!said++) fprintf(stderr, "[mss] %s: not a .wav this Miles plays (PCM, IMA ADPCM)\n", call);
    }
    return ok;
}
static void d_set_sample_file(void) {                    /* (sample, image, block) */
    RET((uint32_t)load_sample("AIL_set_sample_file", A32(0), (const uint8_t *)APTR(1), 0), 3);
}
static void d_set_named_sample_file(void) {              /* (sample, the file's name or suffix, image, its size, block) */
    RET((uint32_t)load_sample("AIL_set_named_sample_file", A32(0), (const uint8_t *)APTR(2), A32(3)), 5);
}
static void d_set_3D_sample_file(void) {                 /* (3D sample, image) */
    RET((uint32_t)load_sample("AIL_set_3D_sample_file", A32(0), (const uint8_t *)APTR(1), 0), 2);
}
/* (image, &AILSOUNDINFO): format, data, its length, rate, bits, channels,
 * samples, block size, the image. 0: not a .wav. */
static void d_WAV_info(void) {
    const uint8_t *img = (const uint8_t *)APTR(0);
    uint32_t out = A32(1);
    wavinfo w;
    if (!img || !out || !wav_parse(img, 4096, 0x7FFFFFFFu, &w)) RET(0, 2);
    const uint32_t info[9] = { (uint32_t)w.tag, A32(0) + w.data_off, w.data_len, (uint32_t)w.rate, (uint32_t)w.bits,
                               (uint32_t)w.channels, frames_in(&w, w.data_len), (uint32_t)w.align, A32(0) };
    for (uint32_t i = 0; i < 9; i++) MEM32(out + 4 * i) = info[i];
    RET(1, 2);
}
static void d_set_sample_volume(void) { pthread_mutex_lock(&g_mss); voice_t *v = voice_of(A32(0)); if (v) v->volume = (int)A32(1) < 0 ? 0 : (int)A32(1) > 127 ? 127 : (int)A32(1); pthread_mutex_unlock(&g_mss); RETV(2); }
static void d_set_sample_pan(void) { pthread_mutex_lock(&g_mss); voice_t *v = voice_of(A32(0)); if (v) v->pan = (int)A32(1) < 0 ? 0 : (int)A32(1) > 127 ? 127 : (int)A32(1); pthread_mutex_unlock(&g_mss); RETV(2); }
static void d_set_sample_loop_count(void) { pthread_mutex_lock(&g_mss); voice_t *v = voice_of(A32(0)); if (v) v->loops = (int)A32(1); pthread_mutex_unlock(&g_mss); RETV(2); }
/* (sample, from, to): the part a loop count goes round, in bytes of the data; to -1 is its end */
static void d_set_sample_loop_block(void) {
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    if (v) {
        v->loop_from = frame_at(v, A32(1)), v->loop_to = A32(2) == 0xFFFFFFFFu ? 0 : frame_at(v, A32(2));
        if (v->loop_from >= (v->loop_to ? v->loop_to : v->frames)) v->loop_from = v->loop_to = 0;   /* nothing in it */
    }
    pthread_mutex_unlock(&g_mss);
    RETV(3);
}
static void start_sample(uint32_t h, uint32_t off) {
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(h);
    if (v) v->pos = frame_at(v, off), v->played = 0, set_status(v, v->frames ? SMP_PLAYING : SMP_DONE);
    pthread_mutex_unlock(&g_mss);
}
static void d_start_sample(void) { start_sample(A32(0), 0); RETV(1); }
static void d_start_sample_at(void) {                    /* (sample, the byte of its data to start from) */
    TRACE("AIL_start_sample_at(%08X, %u)\n", A32(0), A32(1));
    start_sample(A32(0), A32(1));
    RETV(2);
}
static void d_end_sample(void) {
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    if (v && v->status != SMP_FREE) set_status(v, SMP_DONE);
    pthread_mutex_unlock(&g_mss);
    RETV(1);
}
static void d_stop_sample(void) {                        /* it can go on from there */
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    if (v && v->status == SMP_PLAYING) set_status(v, SMP_STOPPED);
    pthread_mutex_unlock(&g_mss);
    RETV(1);
}
/* What a voice, a sample's or a stream's, is set to. Its loop count is how
 * many passes are left, this one too; 0 is for ever. */
static uint32_t loops_left(const voice_t *v) { return !v->loops ? 0u : v->loops - v->played > 1 ? (uint32_t)(v->loops - v->played) : 1u; }
#define VOICE_GET(fn, value, none) static void fn(void) { \
    pthread_mutex_lock(&g_mss); voice_t *v = voice_of(A32(0)); uint32_t r = v ? (uint32_t)(value) : (none); pthread_mutex_unlock(&g_mss); RET(r, 1); }
VOICE_GET(d_volume, v->volume, 0u)
VOICE_GET(d_pan, v->pan, 64u)
VOICE_GET(d_playback_rate, v->rate, 0u)
VOICE_GET(d_loop_count, loops_left(v), 0u)
static void d_set_playback_rate(void) {                  /* (voice, Hz) */
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    if (v && (int)A32(1) > 0) v->rate = (int)A32(1);
    pthread_mutex_unlock(&g_mss);
    RETV(2);
}
static void d_ms_position(void) {                        /* (voice, &its length, &how far it is), in ms; either NULL */
    uint32_t total = 0, at = 0;
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    if (v && v->w.rate > 0) {
        total = (uint32_t)((uint64_t)(v->stream ? frames_in(&v->w, v->w.data_len) : v->frames) * 1000 / (uint32_t)v->w.rate);
        at = (uint32_t)(((double)v->before + v->pos) * 1000 / v->w.rate);
    }
    pthread_mutex_unlock(&g_mss);
    if (A32(1)) MEM32(A32(1)) = total;
    if (A32(2)) MEM32(A32(2)) = at < total ? at : total;
    RETV(3);
}
static void d_sample_status(void) {
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    uint32_t st = v ? (uint32_t)v->status : SMP_FREE;
    pthread_mutex_unlock(&g_mss);
    RET(st, 1);
}

/* (driver, file name, buffer size). The name "\\\\<n>" is a file the game has
 * open already, its Win32 handle n in decimal: the .wav starts where that
 * file is now (Commandos streams its music out of WARGAME.DIR so). */
static void d_open_stream(void) {
    char host[1024];
    const char *name = ASTR(1);
    int f = -1;
    long base = 0;
    if (name && name[0] == '\\' && name[1] == '\\') {
        const char *d = name;
        while (*d == '\\') d++;
        char *end;
        unsigned long h = strtoul(d, &end, 10);
        int fd = *d && !*end ? hle_file_fd((uint32_t)h) : -1;
        if (fd >= 0 && (f = dup(fd)) >= 0) base = lseek(fd, 0, SEEK_CUR);
    } else if (name && hle_host_path(name, host, sizeof host)) f = open(host, O_RDONLY | O_CLOEXEC);
    uint8_t head[4096];
    ssize_t n = f >= 0 ? pread(f, head, sizeof head, base) : 0;
    struct stat st;
    long total = f >= 0 && fstat(f, &st) == 0 ? (long)st.st_size - base : 0;
    wavinfo w;
    if (n <= 0 || total <= 0 || !wav_parse(head, (uint32_t)n, (uint32_t)total, &w)) {
        fprintf(stderr, "[mss] AIL_open_stream(%s): %s\n", name ? name : "(null)", f >= 0 ? "not a .wav this Miles plays" : "no such file");
        if (f >= 0) close(f);
        RET(0, 3);
    }
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_new(1);
    if (v) {
        v->fd = f, v->base = base, v->w = w, v->rate = w.rate;
        set_status(v, SMP_STOPPED);
        const char *base = strrchr(name, '\\');
        snprintf(v->name, sizeof v->name, "%s", base ? base + 1 : name);
    }
    pthread_mutex_unlock(&g_mss);
    if (!v) { close(f); RET(0, 3); }
    TRACE("AIL_open_stream(%s) = %08X: %d Hz, %d ch, %d bit, %u bytes\n", name, v->h, w.rate, w.channels, w.bits, w.data_len);
    RET(v->h, 3);
}
static void d_close_stream(void) {
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    if (v && v->stream) voice_free(v);
    pthread_mutex_unlock(&g_mss);
    RETV(1);
}
static void d_start_stream(void) {                       /* from the start */
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    if (v && v->stream) {
        v->data_pos = 0, v->frames = 0, v->pos = 0, v->played = 0;
        set_status(v, stream_fill(v) ? SMP_PLAYING : SMP_DONE);
        TRACE("AIL_start_stream(%s)\n", v->name);
    }
    pthread_mutex_unlock(&g_mss);
    RETV(1);
}
static void d_pause_stream(void) {                       /* (stream, 1 pauses, 0 goes on) */
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    if (v && v->stream) {
        if (A32(1) && v->status == SMP_PLAYING) set_status(v, SMP_STOPPED);
        else if (!A32(1) && v->status == SMP_STOPPED) {
            if (!v->frames && !v->data_pos) set_status(v, stream_fill(v) ? SMP_PLAYING : SMP_DONE);
            else set_status(v, SMP_PLAYING);
        }
    }
    pthread_mutex_unlock(&g_mss);
    RETV(2);
}
static void d_stream_status(void) {
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    uint32_t st = v ? (uint32_t)v->status : SMP_FREE;
    pthread_mutex_unlock(&g_mss);
    RET(st, 1);
}
static void d_set_stream_loop_count(void) { pthread_mutex_lock(&g_mss); voice_t *v = voice_of(A32(0)); if (v) v->loops = (int)A32(1); pthread_mutex_unlock(&g_mss); RETV(2); }
static void d_set_stream_volume(void) { pthread_mutex_lock(&g_mss); voice_t *v = voice_of(A32(0)); if (v) v->volume = (int)A32(1) < 0 ? 0 : (int)A32(1) > 127 ? 127 : (int)A32(1); pthread_mutex_unlock(&g_mss); RETV(2); }
static void d_set_stream_pan(void) { pthread_mutex_lock(&g_mss); voice_t *v = voice_of(A32(0)); if (v) v->pan = (int)A32(1) < 0 ? 0 : (int)A32(1) > 127 ? 127 : (int)A32(1); pthread_mutex_unlock(&g_mss); RETV(2); }
static void d_stream_volume(void) { pthread_mutex_lock(&g_mss); voice_t *v = voice_of(A32(0)); uint32_t r = v ? (uint32_t)v->volume : 0; pthread_mutex_unlock(&g_mss); RET(r, 1); }
static void d_stream_pan(void) { pthread_mutex_lock(&g_mss); voice_t *v = voice_of(A32(0)); uint32_t r = v ? (uint32_t)v->pan : 64; pthread_mutex_unlock(&g_mss); RET(r, 1); }

/* A stream reads on by itself, in the mixer: no call has to fill it. */
static void d_service_stream(void) { RET(0, 2); }        /* (stream, fill it up) */
static void d_auto_service_stream(void) { RET(1, 2); }   /* (stream, on) */

/* ---- 3D samples ----
 * One provider, Miles' own that mixes in software. Its name is the one a game
 * looks for; a 3D sample is a voice with a place (gains_3d). Doppler, sound
 * cones and room effects are not made. */
#define PROVIDER_3D 0x4D334401u
static uint32_t g_listener;
static void d3_enumerate_providers(void) {               /* (&last (0 at first), &provider, &name): 0 when there is no other */
    static uint32_t name;
    uint32_t last = A32(0);
    if (!last || MEM32(last)) RET(0, 3);
    if (!name) { char *s = (char *)hle_alloc(32); strcpy(s, "Miles Fast 2D Positional Audio"), name = hle_va(s); }
    MEM32(last) = 1;
    if (A32(1)) MEM32(A32(1)) = PROVIDER_3D;
    if (A32(2)) MEM32(A32(2)) = name;
    RET(1, 3);
}
static void d3_open_provider(void) { RET(A32(0) == PROVIDER_3D ? 0u : 1u, 1); }   /* 0: M3D_NOERR */
static void d3_close_provider(void) { RETV(1); }
static void d3_provider_attribute(void) {                /* (provider, name, &value) */
    const char *name = ASTR(1);
    uint32_t v = 0;
    if (name && !strcmp(name, "EAX environment selection")) v = 0xFFFFFFFFu;   /* it has none */
    else if (name && !strcmp(name, "Maximum supported samples")) v = 32;
    if (A32(2)) MEM32(A32(2)) = v;
    RETV(3);
}
static void d3_set_provider_preference(void) { RETV(3); }
static void d3_open_listener(void) { if (!g_listener) g_listener = hle_va(hle_alloc(64)); RET(g_listener, 1); }
static void d3_close_listener(void) { RETV(1); }
static void d3_allocate_sample(void) {                   /* (provider) */
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_new(0);
    if (v) v->is3d = 1, v->near_d = 1, v->far_d = 200;
    pthread_mutex_unlock(&g_mss);
    RET(v ? v->h : 0u, 1);
}
static void d3_active_samples(void) {                    /* (provider): how many play */
    uint32_t n = 0;
    pthread_mutex_lock(&g_mss);
    for (int i = 0; i < MAX_VOICES; i++) n += g_voice[i].used && g_voice[i].is3d && g_voice[i].status == SMP_PLAYING;
    pthread_mutex_unlock(&g_mss);
    RET(n, 1);
}
static void floats_at(int arg, int n, float *out) { for (int i = 0; i < n; i++) { uint32_t raw = A32(arg + i); memcpy(out + i, &raw, 4); } }
static void d3_set_position(void) {                      /* (the listener or a sample, x, y, z) */
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    if (g_listener && A32(0) == g_listener) floats_at(1, 3, g_lat);
    else if (v) floats_at(1, 3, v->at);
    pthread_mutex_unlock(&g_mss);
    RETV(4);
}
static void d3_set_orientation(void) {                   /* (object, face x y z, up x y z): the listener's */
    pthread_mutex_lock(&g_mss);
    if (g_listener && A32(0) == g_listener) floats_at(1, 3, g_lface), floats_at(4, 3, g_lup);
    pthread_mutex_unlock(&g_mss);
    RETV(7);
}
static void d3_set_velocity(void) { RETV(4); }
static void d3_set_distances(void) {                     /* (sample, far, near), taken whichever way round they come */
    float d[2];
    floats_at(1, 2, d);
    pthread_mutex_lock(&g_mss);
    voice_t *v = voice_of(A32(0));
    if (v) v->far_d = d[0] > d[1] ? d[0] : d[1], v->near_d = d[0] > d[1] ? d[1] : d[0];
    pthread_mutex_unlock(&g_mss);
    RETV(3);
}

/* ---- Red Book audio: the CD's music (cdrom.c plays it from the image) ----
 * Positions are ms, a track's start and end from AIL_redbook_track_info. */
static int g_rb_volume = 127;
static void rb_open(void) {                              /* (which CD-ROM drive): the one there is */
    if (!g_redbook) g_redbook = hle_va(hle_alloc(16));
    TRACE("AIL_redbook_open(%u): %d tracks\n", A32(0), hle_cd_tracks());
    RET(hle_cd_tracks() ? g_redbook : 0u, 1);
}
static void rb_close(void) { hle_cd_stop(); RETV(1); }
static void rb_tracks(void) { RET((uint32_t)hle_cd_tracks(), 1); }
static void rb_track_info(void) {                        /* (hand, track, &start ms, &end ms) */
    uint32_t a = 0, b = 0;
    hle_cd_track_ms((int)A32(1), &a, &b);
    if (A32(2)) MEM32(A32(2)) = a;
    if (A32(3)) MEM32(A32(3)) = b;
    TRACE("AIL_redbook_track_info(%u): %u-%u ms\n", A32(1), a, b);
    RETV(4);
}
static void rb_play(void) { hle_cd_play_ms(A32(1), A32(2)); RET(A32(1), 3); }
static void rb_stop(void) { hle_cd_stop(); RET(0, 1); }
static void rb_position(void) { RET(hle_cd_position_ms(), 1); }
static void rb_volume(void) { RET((uint32_t)g_rb_volume, 1); }
static void rb_set_volume(void) {
    g_rb_volume = (int)A32(1) < 0 ? 0 : (int)A32(1) > 127 ? 127 : (int)A32(1);
    hle_cd_volume((float)g_rb_volume / 127.0f);
    RET((uint32_t)g_rb_volume, 2);
}

const win32hle_shim win32hle_mss[] = {
    { "_AIL_startup@0", a_startup }, { "_AIL_shutdown@0", a_shutdown },
    { "_AIL_set_redist_directory@4", a_set_redist_directory },
    { "_AIL_mem_alloc_lock@4", a_mem_alloc_lock }, { "_AIL_mem_free_lock@4", a_mem_free_lock },
    { "_AIL_file_size@4", a_file_size }, { "_AIL_file_read@8", a_file_read },
    { "RIB_find_file_provider", r_find_file_provider }, { "RIB_request_interface", r_request_interface },
    { "_AIL_waveOutOpen@16", d_waveOutOpen }, { "_AIL_set_DirectSound_HWND@8", d_set_DirectSound_HWND },
    { "_AIL_set_preference@8", d_set_preference }, { "_AIL_get_preference@4", d_get_preference },
    { "_AIL_lock@0", d_lock }, { "_AIL_unlock@0", d_unlock },
    { "_AIL_set_digital_master_volume@8", d_set_digital_master_volume }, { "_AIL_digital_master_volume@4", d_digital_master_volume },
    { "_AIL_allocate_sample_handle@4", d_allocate_sample_handle }, { "_AIL_release_sample_handle@4", d_release_sample_handle },
    { "_AIL_init_sample@4", d_init_sample }, { "_AIL_set_sample_file@12", d_set_sample_file },
    { "_AIL_set_sample_volume@8", d_set_sample_volume }, { "_AIL_set_sample_pan@8", d_set_sample_pan },
    { "_AIL_set_sample_loop_count@8", d_set_sample_loop_count }, { "_AIL_start_sample@4", d_start_sample },
    { "_AIL_set_sample_loop_block@12", d_set_sample_loop_block }, { "_AIL_start_sample_at@8", d_start_sample_at },
    { "_AIL_end_sample@4", d_end_sample }, { "_AIL_sample_status@4", d_sample_status },
    { "_AIL_open_stream@12", d_open_stream }, { "_AIL_close_stream@4", d_close_stream },
    { "_AIL_start_stream@4", d_start_stream }, { "_AIL_pause_stream@8", d_pause_stream },
    { "_AIL_stream_status@4", d_stream_status }, { "_AIL_set_stream_loop_count@8", d_set_stream_loop_count },
    { "_AIL_set_stream_volume@8", d_set_stream_volume }, { "_AIL_stream_volume@4", d_stream_volume },
    { "_AIL_set_stream_pan@8", d_set_stream_pan }, { "_AIL_stream_pan@4", d_stream_pan },
    { "_AIL_waveOutClose@4", d_waveOutClose }, { "_AIL_digital_configuration@16", d_digital_configuration },
    { "_AIL_last_error@0", d_last_error }, { "_AIL_WAV_info@8", d_WAV_info },
    { "_AIL_set_named_sample_file@20", d_set_named_sample_file }, { "_AIL_stop_sample@4", d_stop_sample },
    { "_AIL_sample_volume@4", d_volume }, { "_AIL_sample_pan@4", d_pan },
    { "_AIL_sample_loop_count@4", d_loop_count }, { "_AIL_stream_loop_count@4", d_loop_count },
    { "_AIL_sample_playback_rate@4", d_playback_rate }, { "_AIL_stream_playback_rate@4", d_playback_rate },
    { "_AIL_set_sample_playback_rate@8", d_set_playback_rate }, { "_AIL_set_stream_playback_rate@8", d_set_playback_rate },
    { "_AIL_sample_ms_position@12", d_ms_position }, { "_AIL_stream_ms_position@12", d_ms_position },
    { "_AIL_service_stream@8", d_service_stream }, { "_AIL_auto_service_stream@8", d_auto_service_stream },
    { "_AIL_enumerate_3D_providers@12", d3_enumerate_providers },
    { "_AIL_open_3D_provider@4", d3_open_provider }, { "_AIL_close_3D_provider@4", d3_close_provider },
    { "_AIL_3D_provider_attribute@12", d3_provider_attribute }, { "_AIL_set_3D_provider_preference@12", d3_set_provider_preference },
    { "_AIL_open_3D_listener@4", d3_open_listener }, { "_AIL_close_3D_listener@4", d3_close_listener },
    { "_AIL_allocate_3D_sample_handle@4", d3_allocate_sample }, { "_AIL_release_3D_sample_handle@4", d_release_sample_handle },
    { "_AIL_active_3D_sample_count@4", d3_active_samples }, { "_AIL_set_3D_sample_file@8", d_set_3D_sample_file },
    { "_AIL_start_3D_sample@4", d_start_sample }, { "_AIL_stop_3D_sample@4", d_stop_sample },
    { "_AIL_3D_sample_status@4", d_sample_status },
    { "_AIL_3D_sample_volume@4", d_volume }, { "_AIL_set_3D_sample_volume@8", d_set_sample_volume },
    { "_AIL_3D_sample_loop_count@4", d_loop_count }, { "_AIL_set_3D_sample_loop_count@8", d_set_sample_loop_count },
    { "_AIL_3D_sample_playback_rate@4", d_playback_rate }, { "_AIL_set_3D_sample_playback_rate@8", d_set_playback_rate },
    { "_AIL_set_3D_position@16", d3_set_position }, { "_AIL_set_3D_orientation@28", d3_set_orientation },
    { "_AIL_set_3D_velocity_vector@16", d3_set_velocity }, { "_AIL_set_3D_sample_distances@12", d3_set_distances },
    { "_AIL_redbook_open@4", rb_open }, { "_AIL_redbook_close@4", rb_close },
    { "_AIL_redbook_tracks@4", rb_tracks }, { "_AIL_redbook_track_info@16", rb_track_info },
    { "_AIL_redbook_play@12", rb_play }, { "_AIL_redbook_stop@4", rb_stop },
    { "_AIL_redbook_position@4", rb_position },
    { "_AIL_redbook_volume@4", rb_volume }, { "_AIL_redbook_set_volume@8", rb_set_volume },
    { 0, 0 }
};
