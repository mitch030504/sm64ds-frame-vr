// video.c: the part of Windows' Media Foundation with which Tango's launcher plays the videos of mods, on ffmpeg. One library under three names
// (mfplat.dll, mfreadwrite.dll, ole32.dll). Objects are COM: a table of functions, places as in mfobjects.h and mfreadwrite.h.
//   cc -shared -fPIC -O2 video.c -o mfplat.dll $(pkg-config --cflags --libs libavformat libavcodec libavutil libswresample)
#define _GNU_SOURCE
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <errno.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#define FAIL ((int32_t)0x80004005)
#define NOT_THERE ((int32_t)0xC00D36E6)
typedef struct { uint32_t a, b, c, d; } Guid;
#define G(a, b, c, d) ((Guid){a, (b) | (uint32_t)(c) << 16, (uint32_t)((d) >> 32 & 0xff) << 24 | (uint32_t)((d) >> 40 & 0xff) << 16 | (uint32_t)((d) >> 48 & 0xff) << 8 | (uint32_t)((d) >> 56), \
    (uint32_t)((d) & 0xff) << 24 | (uint32_t)((d) >> 8 & 0xff) << 16 | (uint32_t)((d) >> 16 & 0xff) << 8 | (uint32_t)((d) >> 24 & 0xff)})
#define SUBTYPE   G(0xf7e34c9a, 0x42e8, 0x4714, 0xb74bcb29d72c35e5ull)
#define SIZE      G(0x1652c33d, 0xd6b2, 0x4012, 0xb83472030849a37dull)
#define STRIDE    G(0x644b4e48, 0x1e02, 0x4516, 0xb0ebc01ca9d49ac6ull)
#define MATRIX    G(0x3e23d450, 0x2c75, 0x4d25, 0xa00eb91670d12327ull)
#define RANGE     G(0xc21b8ee5, 0xb956, 0x4071, 0x8daf325edf5cab11ull)
#define CHANNELS  G(0x37e48bf5, 0x645e, 0x4c5b, 0x89deada9e29b696aull)
#define RATE      G(0x5faeeae7, 0x0290, 0x4c31, 0x9e8ac534f68d9dbaull)
#define BITS      G(0xf2deb57f, 0x40fa, 0x4764, 0xaa33ed4f2d1ff669ull)
#define DURATION  G(0x6c990d33, 0xbb8e, 0x477a, 0x85980d5d96fcd88aull)
#define NV12      G(0x3231564e, 0x0000, 0x0010, 0x800000aa00389b71ull)
#define PCM       G(0x00000001, 0x0000, 0x0010, 0x800000aa00389b71ull)
static int same(const Guid *a, Guid b) { return !memcmp(a, &b, sizeof b); }

typedef struct Obj { void **v; atomic_int refs; void (*end)(struct Obj *); } Obj;
static int32_t nothing(void) { return (int32_t)0x80004001; }
static uint32_t hold(Obj *o) { return (uint32_t)++o->refs; }
static uint32_t drop(Obj *o) { int n = --o->refs; if (!n) { if (o->end) o->end(o); free(o); } return (uint32_t)n; }
static void *obj(size_t n, void **table, void (*end)(Obj *))
{
    Obj *o = calloc(1, n);
    if (!o) return NULL;
    for (int i = 0; i < 48; ++i) if (!table[i]) table[i] = (void *)nothing;                        /* the same values every time: threads may cross here */
    table[1] = (void *)hold; table[2] = (void *)drop; o->v = table; o->refs = 1; o->end = end;
    return o;
}

/* ---- a list of names and values: attributes and media types */
typedef struct { Obj o; int n; struct { Guid k; union { uint64_t u; Guid g; } v; } at[8]; } Attr;
static void *attr_v[48];
static int find(Attr *a, const Guid *k) { for (int i = 0; i < a->n; ++i) if (!memcmp(&a->at[i].k, k, sizeof *k)) return i; return -1; }
static int slot(Attr *a, const Guid *k) { int i = find(a, k); if (i < 0) { if (a->n == 8) return -1; i = a->n++; a->at[i].k = *k; } return i; }
static int32_t get32(Attr *a, const Guid *k, uint32_t *v) { int i = find(a, k); if (i < 0) return NOT_THERE; *v = (uint32_t)a->at[i].v.u; return 0; }
static int32_t get64(Attr *a, const Guid *k, uint64_t *v) { int i = find(a, k); if (i < 0) return NOT_THERE; *v = a->at[i].v.u; return 0; }
static int32_t get_guid(Attr *a, const Guid *k, Guid *v) { int i = find(a, k); if (i < 0) return NOT_THERE; *v = a->at[i].v.g; return 0; }
static int32_t set32(Attr *a, const Guid *k, uint32_t v) { int i = slot(a, k); if (i < 0) return FAIL; a->at[i].v.u = v; return 0; }
static int32_t set_guid(Attr *a, const Guid *k, const Guid *v) { int i = slot(a, k); if (i < 0) return FAIL; a->at[i].v.g = *v; return 0; }
static void put(Attr *a, Guid k, uint64_t v) { int i = slot(a, &k); if (i >= 0) a->at[i].v.u = v; }
static Attr *attr(void)
{
    attr_v[7] = (void *)get32; attr_v[8] = (void *)get64; attr_v[10] = (void *)get_guid; attr_v[21] = (void *)set32; attr_v[24] = (void *)set_guid;
    return obj(sizeof(Attr), attr_v, NULL);
}

/* ---- one decoded picture or piece of sound; it is its own buffer */
typedef struct { Obj o; uint32_t n; uint8_t *p; } Sample;
static void *sample_v[48], *buffer_v[48];
static void sample_end(Obj *o) { free(((Sample *)o)->p); }
static int32_t lock(Sample *s, uint8_t **p, uint32_t *max, uint32_t *n) { *p = s->p; if (max) *max = s->n; if (n) *n = s->n; return 0; }
static int32_t unlock(Sample *s) { (void)s; return 0; }
static int32_t contiguous(Sample *s, Sample **out)                           /* the bytes move to the buffer: the launcher asks once per sample */
{
    Sample *b = obj(sizeof *b, buffer_v, sample_end);
    if (!b) return FAIL;
    b->p = s->p; b->n = s->n; s->p = NULL; s->n = 0; *out = b;
    return 0;
}

/* ---- a file being read, for its picture or for its sound */
typedef struct { Obj o; AVFormatContext *f; AVCodecContext *c; SwrContext *swr; AVPacket *pkt; AVFrame *fr; int st, video, w, h, ch, drained; } Reader;
static void *reader_v[48];
static void reader_end(Obj *o)
{
    Reader *r = (Reader *)o;
    av_frame_free(&r->fr); av_packet_free(&r->pkt); swr_free(&r->swr); avcodec_free_context(&r->c); avformat_close_input(&r->f);
}
static int32_t choose(Reader *r, uint32_t which, int on)
{
    if (which == 0xfffffffeu || !on) return 0;                               /* "all of them off": nothing is on before it is chosen */
    const AVCodec *d = NULL;
    r->video = which == 0xfffffffcu;
    r->st = av_find_best_stream(r->f, r->video ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO, -1, -1, &d, 0);
    if (r->st < 0 || !d) return FAIL;
    for (unsigned i = 0; i < r->f->nb_streams; ++i) r->f->streams[i]->discard = (int)i == r->st ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    avcodec_free_context(&r->c);
    if (!(r->c = avcodec_alloc_context3(d)) || avcodec_parameters_to_context(r->c, r->f->streams[r->st]->codecpar) < 0) return FAIL;
    r->c->thread_count = 2; r->c->pkt_timebase = r->f->streams[r->st]->time_base;
    if (avcodec_open2(r->c, d, NULL) < 0) return FAIL;
    r->w = r->c->width & ~1; r->h = r->c->height & ~1; r->ch = FFMIN(r->c->ch_layout.nb_channels, 2);
    return 0;
}
static int planar(int f) { return f == AV_PIX_FMT_YUV420P || f == AV_PIX_FMT_YUVJ420P; }
static int32_t set_type(Reader *r, uint32_t which, uint32_t *res, Attr *t)
{
    Guid g = {0}; uint32_t ch = 0; (void)which; (void)res;
    if (!r->c) return FAIL;
    get_guid(t, &SUBTYPE, &g);
    if (r->video) return same(&g, NV12) && (planar(r->c->pix_fmt) || r->c->pix_fmt == AV_PIX_FMT_NV12) && r->w > 0 && r->h > 0 ? 0 : FAIL;
    if (!same(&g, PCM)) return FAIL;
    if (!get32(t, &CHANNELS, &ch)) r->ch = (int)ch;
    if (r->ch < 1 || r->ch > 2) return FAIL;
    AVChannelLayout l; av_channel_layout_default(&l, r->ch); swr_free(&r->swr);
    return swr_alloc_set_opts2(&r->swr, &l, AV_SAMPLE_FMT_S16, r->c->sample_rate, &r->c->ch_layout, r->c->sample_fmt, r->c->sample_rate, 0, NULL) < 0 || swr_init(r->swr) < 0 ? FAIL : 0;
}
static int32_t get_type(Reader *r, uint32_t which, Attr **out)
{
    Attr *a = attr(); Guid k = SUBTYPE, g = r->video ? NV12 : PCM; (void)which;
    if (!a || !r->c) { if (a) drop(&a->o); return FAIL; }
    set_guid(a, &k, &g);
    if (r->video) {
        put(a, SIZE, (uint64_t)r->w << 32 | (uint32_t)r->h); put(a, STRIDE, (uint64_t)r->w);
        if (r->c->colorspace == AVCOL_SPC_BT709) put(a, MATRIX, 1); else if (r->c->colorspace == AVCOL_SPC_SMPTE170M || r->c->colorspace == AVCOL_SPC_BT470BG) put(a, MATRIX, 2);
        put(a, RANGE, r->c->color_range == AVCOL_RANGE_JPEG || r->c->pix_fmt == AV_PIX_FMT_YUVJ420P ? 1 : 2);
    } else { put(a, CHANNELS, (uint64_t)r->ch); put(a, RATE, (uint64_t)r->c->sample_rate); put(a, BITS, 16); }
    *out = a;
    return 0;
}
static int32_t position(Reader *r, const Guid *fmt, const uint8_t *var)
{
    int64_t t; (void)fmt; memcpy(&t, var + 8, 8); t /= 10;
    if (r->f->start_time != AV_NOPTS_VALUE) t += r->f->start_time;
    if (avformat_seek_file(r->f, -1, INT64_MIN, t, t, 0) < 0) return FAIL;
    if (r->c) avcodec_flush_buffers(r->c);
    r->drained = 0;
    return 0;
}
static int picture(Reader *r, Sample *s)
{
    AVFrame *f = r->fr; int w = r->w, h = r->h;
    if ((!planar(f->format) && f->format != AV_PIX_FMT_NV12) || !(s->p = malloc((size_t)w * h * 3 / 2))) return 0;
    s->n = (uint32_t)w * h * 3 / 2;
    for (int y = 0; y < h; ++y) memcpy(s->p + (size_t)y * w, f->data[0] + (ptrdiff_t)y * f->linesize[0], (size_t)w);
    for (int y = 0; y < h / 2; ++y) {
        uint8_t *o = s->p + (size_t)(h + y) * w; const uint8_t *u = f->data[1] + (ptrdiff_t)y * f->linesize[1];
        if (f->format == AV_PIX_FMT_NV12) { memcpy(o, u, (size_t)w); continue; }
        const uint8_t *v = f->data[2] + (ptrdiff_t)y * f->linesize[2];
        for (int x = 0; x < w / 2; ++x) { o[2 * x] = u[x]; o[2 * x + 1] = v[x]; }
    }
    return 1;
}
static int sound(Reader *r, Sample *s)
{
    int n = swr_get_out_samples(r->swr, r->fr->nb_samples);
    if (n <= 0 || !(s->p = malloc((size_t)n * 2 * r->ch))) return 0;
    n = swr_convert(r->swr, &s->p, n, (const uint8_t **)r->fr->extended_data, r->fr->nb_samples);
    s->n = n > 0 ? (uint32_t)n * 2 * r->ch : 0;
    return n >= 0;
}
static int32_t read_sample(Reader *r, uint32_t which, uint32_t control, uint32_t *actual, uint32_t *flags, int64_t *time, Sample **out)
{
    (void)which; (void)control; *actual = 0; *flags = 0; *out = NULL; *time = 0;
    if (!r->c) return FAIL;
    for (;;) {
        int e = avcodec_receive_frame(r->c, r->fr);
        if (e == AVERROR_EOF) { *flags = 2; return 0; }
        if (e == AVERROR(EAGAIN)) {
            if (r->drained) { *flags = 2; return 0; }
            e = av_read_frame(r->f, r->pkt);
            if (e < 0) { r->drained = 1; avcodec_send_packet(r->c, NULL); continue; }
            if (r->pkt->stream_index == r->st) avcodec_send_packet(r->c, r->pkt);                  /* a damaged packet: the next one may be good */
            av_packet_unref(r->pkt);
            continue;
        }
        if (e < 0) { *flags = 1; return FAIL; }
        if (r->video && ((r->fr->width & ~1) != r->w || (r->fr->height & ~1) != r->h)) {
            r->w = r->fr->width & ~1; r->h = r->fr->height & ~1; *flags |= 0x20;                   /* another size from here on: the launcher asks again */
            if (r->w <= 0 || r->h <= 0) return FAIL;
        }
        if (!r->video && (r->fr->sample_rate != r->c->sample_rate || r->fr->format != r->c->sample_fmt)) return FAIL;
        Sample *s = obj(sizeof *s, sample_v, sample_end);
        if (!s) return FAIL;
        if (!(r->video ? picture(r, s) : sound(r, s))) { drop(&s->o); return FAIL; }
        int64_t t = r->fr->best_effort_timestamp;
        if (t == AV_NOPTS_VALUE) t = 0;
        t = av_rescale_q(t, r->f->streams[r->st]->time_base, (AVRational){1, 10000000});
        if (r->f->start_time != AV_NOPTS_VALUE) t -= r->f->start_time * 10;
        *time = t; *out = s;
        av_frame_unref(r->fr);
        return 0;
    }
}
static int32_t about(Reader *r, uint32_t which, const Guid *k, uint8_t *var)
{
    (void)which;
    if (!same(k, DURATION) || r->f->duration == AV_NOPTS_VALUE) return NOT_THERE;
    uint64_t d = (uint64_t)r->f->duration * 10; var[0] = 21; var[1] = 0; memcpy(var + 8, &d, 8);
    return 0;
}

int32_t MFStartup(uint32_t version, uint32_t flags) { (void)version; (void)flags; av_log_set_level(AV_LOG_QUIET); return 0; }
int32_t MFCreateAttributes(Attr **a, uint32_t n) { (void)n; return (*a = attr()) ? 0 : FAIL; }
int32_t MFCreateMediaType(Attr **a) { return (*a = attr()) ? 0 : FAIL; }
int32_t CoInitializeEx(void *r, uint32_t how) { (void)r; (void)how; return 0; }

/* "Make shortcuts" in the launcher: it fills in a Windows shortcut (IShellLinkW) and saves it (IPersistFile, the 7th of its functions). Saving is
   add-to-menu.sh here; what is filled in is known there already. */
static int32_t ok_(void) { return 0; }
static int32_t link_as(void *o, const void *iid, void **out) { (void)iid; *out = o; return 0; }
static int32_t link_save(void *o, const uint16_t *path, int32_t remember)
{
    (void)o; (void)path; (void)remember;
    const char *root = getenv("SM64DS_VR_ROOT"); char tool[4096]; pid_t p; int how = 0;
    if (!root || (size_t)snprintf(tool, sizeof tool, "%s/src/port/x86/launcher/add-to-menu.sh", root) >= sizeof tool) return FAIL;
    if (posix_spawn(&p, tool, NULL, NULL, (char *const[]){tool, NULL}, environ)) return FAIL;
    while (waitpid(p, &how, 0) < 0) if (errno != EINTR) return FAIL;
    return WIFEXITED(how) && !WEXITSTATUS(how) ? 0 : FAIL;
}
#define OK (void *)ok_
static void *const g_link[21] = {(void *)link_as, OK, OK, OK, OK, OK, (void *)link_save, OK, OK, OK, OK, OK, OK, OK, OK, OK, OK, OK, OK, OK, OK};
int32_t CoCreateInstance(const void *what, void *outer, uint32_t where, const void *iid, void **out)
{
    static void *const *one = g_link;
    (void)what; (void)outer; (void)where; (void)iid;
    *out = &one;
    return 0;
}
void CoUninitialize(void) {}
int32_t MFCreateSourceReaderFromURL(const uint16_t *name, Attr *a, Reader **out)
{
    char path[4096] = "file:"; size_t n = 5; (void)a; *out = NULL;
    for (; *name; ++name) {                                                  /* UTF-16 to UTF-8 */
        uint32_t c = *name;
        if (c >> 10 == 0x36 && name[1] >> 10 == 0x37) c = 0x10000 + ((c & 0x3ff) << 10) + (*++name & 0x3ff);
        if (n + 5 > sizeof path) return FAIL;
        if (c < 0x80) path[n++] = (char)c;
        else if (c < 0x800) { path[n++] = (char)(0xc0 | c >> 6); path[n++] = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { path[n++] = (char)(0xe0 | c >> 12); path[n++] = (char)(0x80 | (c >> 6 & 63)); path[n++] = (char)(0x80 | (c & 63)); }
        else { path[n++] = (char)(0xf0 | c >> 18); path[n++] = (char)(0x80 | (c >> 12 & 63)); path[n++] = (char)(0x80 | (c >> 6 & 63)); path[n++] = (char)(0x80 | (c & 63)); }
    }
    path[n] = 0;
    reader_v[4] = (void *)choose; reader_v[6] = (void *)get_type; reader_v[7] = (void *)set_type; reader_v[8] = (void *)position; reader_v[9] = (void *)read_sample; reader_v[12] = (void *)about;
    sample_v[41] = (void *)contiguous; buffer_v[3] = (void *)lock; buffer_v[4] = (void *)unlock;
    Reader *r = obj(sizeof *r, reader_v, reader_end);
    if (!r) return FAIL;
    /* strangers' files: only what Tango's catalogue allows (mp4, H.264, AAC), and nothing that opens other files or addresses */
    AVDictionary *o = NULL;
    av_dict_set(&o, "protocol_whitelist", "file", 0); av_dict_set(&o, "format_whitelist", "mov,mp4,m4a,3gp,3g2,mj2", 0); av_dict_set(&o, "codec_whitelist", "h264,aac", 0);
    int e = avformat_open_input(&r->f, path, NULL, &o);
    av_dict_free(&o);
    if (e < 0 || avformat_find_stream_info(r->f, NULL) < 0 || !(r->pkt = av_packet_alloc()) || !(r->fr = av_frame_alloc())) { drop(&r->o); return FAIL; }
    *out = r;
    return 0;
}

#ifdef TEST   /* cc -DTEST video.c ... && ./a.out FILE: reads it as the launcher does, twice, with a jump between */
#include <assert.h>
#include <stdio.h>
int main(int c, char **v)
{
    uint16_t name[4096] = {0}; assert(c == 2);
    for (size_t i = 0; v[1][i]; ++i) name[i] = (uint8_t)v[1][i];
    assert(same(&(Guid){0xf7e34c9a, 0x471442e8, 0x29cb4bb7, 0xe5352cd7}, SUBTYPE)); MFStartup(0, 0);
    for (int video = 1; video >= 0; --video) {
        Reader *r; Attr *t; Sample *s, *b; uint32_t x, fl, w = 0; int64_t at, last = -1; uint64_t size = 0, dur; uint8_t var[24] = {0}; int n = 0; Guid k = SUBTYPE, g = video ? NV12 : PCM;
        assert(!MFCreateSourceReaderFromURL(name, NULL, &r)); uint32_t st = video ? 0xfffffffcu : 0xfffffffdu;
        if (((int32_t(*)(Reader *, uint32_t, int))r->o.v[4])(r, st, 1)) { printf("no %s\n", video ? "video" : "sound"); drop(&r->o); continue; }
        MFCreateMediaType(&t); set_guid(t, &k, &g); assert(!set_type(r, st, NULL, t)); drop(&t->o); assert(!get_type(r, st, &t)); get64(t, &SIZE, &size); get32(t, &RATE, &w); drop(&t->o);
        assert(!about(r, ~0u, &DURATION, var)); memcpy(&dur, var + 8, 8);
        for (int round = 0; round < 2; ++round, last = -1) {
            for (;; ++n) { assert(!read_sample(r, st, 0, &x, &fl, &at, &s)); if (fl & 2) break; assert(s && at >= last); last = at; contiguous(s, &b); uint8_t *p; uint32_t m, len; lock(b, &p, &m, &len); assert(len && p[len - 1] <= 255); drop(&s->o); drop(&b->o); }
            memset(var, 0, 24); int64_t mid = (int64_t)dur / 2; memcpy(var + 8, &mid, 8); assert(!position(r, &k, var));
        }
        printf("%s: %d pieces, %ux%u, %u Hz, %.1f s\n", video ? "video" : "sound", n, (unsigned)(size >> 32), (unsigned)size, w, dur / 1e7); drop(&r->o);
    }
}
#endif
