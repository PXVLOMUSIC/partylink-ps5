// PartyLink: H.264/AAC video player for Share Screen (Annex-B), MP4 clips (FFmpeg mov),
// and PSN HLS MPEG-TS clips (native zero-dependency TS demuxer with instant online streaming).
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/log.h>
#include <libavutil/samplefmt.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

/* Dedicated 48 MiB 64-byte aligned static .bss pool for H.264 DPB & AAC frames so
 * libSceLibcInternal heap limits on PS5 never cause get_buffer() failures on HD clips. */
typedef struct VidBlk {
    size_t sz;
    int free_f;
    int pad0;
    struct VidBlk *next;
    struct VidBlk *prev;
    uint8_t pad1[32];
} VidBlk; /* 64 bytes exact -> payload is always 64-byte aligned */

static _Alignas(64) uint8_t g_vid_pool[48u * 1024u * 1024u];
static VidBlk *g_vid_head = NULL;

static void vid_pool_init(void) {
    if (g_vid_head) return;
    g_vid_head = (VidBlk *)g_vid_pool;
    g_vid_head->sz = sizeof(g_vid_pool) - sizeof(VidBlk);
    g_vid_head->free_f = 1;
    g_vid_head->next = NULL;
    g_vid_head->prev = NULL;
}

static uint8_t *vid_pool_alloc(size_t n) {
    vid_pool_init();
    if (n == 0) n = 64u;
    n = (n + 63u) & ~(size_t)63u;
    for (VidBlk *b = g_vid_head; b; b = b->next) {
        if (!b->free_f || b->sz < n) continue;
        if (b->sz >= n + sizeof(VidBlk) + 64u) {
            VidBlk *nb = (VidBlk *)((uint8_t *)(b + 1) + n);
            nb->sz = b->sz - n - sizeof(VidBlk);
            nb->free_f = 1;
            nb->next = b->next;
            nb->prev = b;
            if (b->next) b->next->prev = nb;
            b->next = nb;
            b->sz = n;
        }
        b->free_f = 0;
        uint8_t *ptr = (uint8_t *)(b + 1);
        memset(ptr, 0, n);
        return ptr;
    }
    return NULL;
}

static void vid_pool_free_cb(void *opaque, uint8_t *data) {
    (void)opaque;
    if (!data) return;
    VidBlk *b = ((VidBlk *)data) - 1;
    if (b->free_f) return;
    b->free_f = 1;
    if (b->next && b->next->free_f) {
        VidBlk *nx = b->next;
        b->sz += sizeof(VidBlk) + nx->sz;
        b->next = nx->next;
        if (nx->next) nx->next->prev = b;
    }
    if (b->prev && b->prev->free_f) {
        VidBlk *pv = b->prev;
        pv->sz += sizeof(VidBlk) + b->sz;
        pv->next = b->next;
        if (b->next) b->next->prev = pv;
    }
}

static int vid_get_buffer2(AVCodecContext *avctx, AVFrame *f, int flags) {
    (void)flags;
    if (avctx->codec_type == AVMEDIA_TYPE_VIDEO) {
        int stride_align[AV_NUM_DATA_POINTERS] = {0};
        int linesize[4] = {0};
        ptrdiff_t linesize1[4] = {0};
        size_t psize[4] = {0};
        int w = f->width > 0 ? f->width : avctx->width;
        int h = f->height > 0 ? f->height : avctx->height;
        int unaligned;
        avcodec_align_dimensions2(avctx, &w, &h, stride_align);
        do {
            if (av_image_fill_linesizes(linesize, f->format, w) < 0) return AVERROR(EINVAL);
            w += w & ~(w - 1);
            unaligned = 0;
            for (int i = 0; i < 4; ++i) {
                if (stride_align[i] > 0) unaligned |= linesize[i] % stride_align[i];
            }
        } while (unaligned);
        for (int i = 0; i < 4; ++i) linesize1[i] = linesize[i];
        if (av_image_fill_plane_sizes(psize, f->format, h, linesize1) < 0) return AVERROR(EINVAL);
        memset(f->data, 0, sizeof(f->data));
        memset(f->linesize, 0, sizeof(f->linesize));
        f->extended_data = f->data;
        for (int i = 0; i < 4 && psize[i] > 0; ++i) {
            size_t alloc_sz = psize[i] + 64u;
            uint8_t *mem = vid_pool_alloc(alloc_sz);
            if (!mem) { av_frame_unref(f); return AVERROR(ENOMEM); }
            f->buf[i] = av_buffer_create(mem, alloc_sz, vid_pool_free_cb, NULL, 0);
            if (!f->buf[i]) { vid_pool_free_cb(NULL, mem); av_frame_unref(f); return AVERROR(ENOMEM); }
            f->data[i] = mem;
            f->linesize[i] = linesize[i];
        }
        return 0;
    } else if (avctx->codec_type == AVMEDIA_TYPE_AUDIO) {
        int ch = f->ch_layout.nb_channels;
        if (ch <= 0 || ch > AV_NUM_DATA_POINTERS) return AVERROR(EINVAL);
        int lsz = 0;
        if (av_samples_get_buffer_size(&lsz, ch, f->nb_samples, f->format, 0) < 0 || lsz <= 0)
            return AVERROR(EINVAL);
        int planes = av_sample_fmt_is_planar(f->format) ? ch : 1;
        memset(f->data, 0, sizeof(f->data));
        memset(f->linesize, 0, sizeof(f->linesize));
        f->extended_data = f->data;
        f->linesize[0] = lsz;
        for (int i = 0; i < planes; ++i) {
            size_t alloc_sz = (size_t)lsz + 64u;
            uint8_t *mem = vid_pool_alloc(alloc_sz);
            if (!mem) { av_frame_unref(f); return AVERROR(ENOMEM); }
            f->buf[i] = av_buffer_create(mem, alloc_sz, vid_pool_free_cb, NULL, 0);
            if (!f->buf[i]) { vid_pool_free_cb(NULL, mem); av_frame_unref(f); return AVERROR(ENOMEM); }
            f->data[i] = mem;
        }
        return 0;
    }
    return avcodec_default_get_buffer2(avctx, f, flags);
}

static AVCodecContext *ctx;
static AVCodecParserContext *parser;
static AVFrame *frame;
static AVPacket *pkt;
static AVCodecContext *actx;
static AVCodecParserContext *aparser;
static AVFrame *aframe;
static AVPacket *apkt;
static AVFormatContext *movie;
static AVIOContext *io;
static const uint8_t *source;
static int source_size, offset, track, atrack = -1, draining;
static int64_t first_pts;

/* ---- Native MPEG-TS Streaming Demuxer (works in real-time from chunk #1!) ---- */
#define TS_RING_CAP (2u * 1024u * 1024u)
static uint8_t ts_ring[TS_RING_CAP];
static size_t ts_rpos, ts_wpos;
static int ts_mode, ts_eof_flag, ts_flushed;
static int ts_pmt_pid, ts_vpid, ts_apid;
static uint8_t ts_vbuf[512u * 1024u + AV_INPUT_BUFFER_PADDING_SIZE];
static size_t ts_vlen;
static int64_t ts_vpts;
static int64_t ts_vdts;
static int ts_v_active;
static uint8_t ts_abuf[64u * 1024u + AV_INPUT_BUFFER_PADDING_SIZE];
static size_t ts_alen;
static int ts_a_active;

#ifdef PLNK_EMBEDDED
extern void plnk_audio_write_media(const int16_t *data, size_t n);
#endif

void video_end(void) {
    avformat_close_input(&movie);
    if (io) av_freep(&io->buffer);
    avio_context_free(&io);
    source = NULL;

    if (parser) av_parser_close(parser);
    parser = NULL;
    if (aparser) av_parser_close(aparser);
    aparser = NULL;
    av_packet_free(&pkt);
    av_packet_free(&apkt);
    av_frame_free(&frame);
    av_frame_free(&aframe);
    avcodec_free_context(&ctx);
    avcodec_free_context(&actx);
    atrack = -1;
    ts_mode = 0;
    ts_rpos = ts_wpos = 0;
    ts_eof_flag = ts_flushed = 0;
    ts_vlen = ts_alen = 0;
    ts_v_active = ts_a_active = 0;
}

int video_begin(void) {
    video_end();
    av_log_set_level(AV_LOG_ERROR);
    const AVCodec *dec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!dec) return -1;
    parser = av_parser_init(AV_CODEC_ID_H264);
    ctx = avcodec_alloc_context3(dec);
    frame = av_frame_alloc();
    pkt = av_packet_alloc();
    if (!parser || !ctx || !frame || !pkt) { video_end(); return -1; }
    ctx->thread_count = 1;
    ctx->max_pixels = 4096 * 2304;
    ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    ctx->get_buffer2 = vid_get_buffer2;
    if (avcodec_open2(ctx, dec, NULL) < 0) { video_end(); return -1; }
    return 0;
}

static inline unsigned clip(int x) { return x < 0 ? 0u : x > 255 ? 255u : (unsigned)x; }

static int present(uint32_t *dst) {
    if (frame->format != AV_PIX_FMT_YUV420P && frame->format != AV_PIX_FMT_YUVJ420P) return -1;
    int w = frame->width, h = frame->height;
    if (w < 1 || h < 1 || w > 4096 || h > 2304) return -1;
    int dw = 1920, dh = 1920 * h / w;
    if (dh > 1080) { dh = 1080; dw = 1080 * w / h; }
    if (!dh || !dw) return -1;
    if (dw != 1920 || dh != 1080) memset(dst, 0, 1920 * 1080 * 4);
    static int ix[1920], ix2[1920], last_w = 0, last_dw = 0;
    if (w != last_w || dw != last_dw) {
        for (int x = 0; x < dw; ++x) { ix[x] = x * w / dw; ix2[x] = ix[x] >> 1; }
        last_w = w; last_dw = dw;
    }
    int full = frame->color_range == AVCOL_RANGE_JPEG;
    int hd = frame->colorspace == AVCOL_SPC_BT709 || (frame->colorspace == AVCOL_SPC_UNSPECIFIED && h >= 720);
    int rv = hd ? 459 : 409, gu = hd ? 55 : 100, gv = hd ? 136 : 208, bu = hd ? 541 : 516;
    if (full) { rv = hd ? 403 : 359; gu = hd ? 48 : 88; gv = hd ? 120 : 183; bu = hd ? 475 : 454; }
    int y_off = (1080 - dh) / 2, x_off = (1920 - dw) / 2;
    for (int y = 0; y < dh; ++y) {
        int sy = y * h / dh;
        const uint8_t *l = frame->data[0] + sy * frame->linesize[0];
        const uint8_t *u = frame->data[1] + (sy >> 1) * frame->linesize[1];
        const uint8_t *v = frame->data[2] + (sy >> 1) * frame->linesize[2];
        uint32_t *out = dst + (y + y_off) * 1920 + x_off;
        for (int x = 0; x < dw; ++x) {
            int k = ix[x], k2 = ix2[x];
            int a = (full ? (l[k] << 8) : 298 * (l[k] - 16)) + 128;
            int b = u[k2] - 128, c = v[k2] - 128;
            out[x] = (clip((a + rv * c) >> 8) << 16) | (clip((a - gu * b - gv * c) >> 8) << 8) | clip((a + bu * b) >> 8);
        }
    }
    return 1;
}

int video_feed(const uint8_t *src, int bytes, uint32_t *canvas) {
    if (!ctx || !src || !canvas || bytes <= 0 || bytes > 65536) return -1;
    static uint8_t input[65536 + AV_INPUT_BUFFER_PADDING_SIZE];
    memcpy(input, src, (size_t)bytes);
    memset(input + bytes, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    int shown = 0, pos = 0, stalled = 0;
    while (pos < bytes) {
        uint8_t *data = NULL;
        int size = 0;
        int n = av_parser_parse2(parser, ctx, &data, &size, input + pos, bytes - pos, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
        if (n < 0 || (!n && (!size || ++stalled > 1))) return -1;
        if (n) stalled = 0;
        pos += n;
        if (!size) continue;
        av_packet_unref(pkt);
        if (av_new_packet(pkt, size) < 0) return -1;
        memcpy(pkt->data, data, (size_t)size);
        if (avcodec_send_packet(ctx, pkt) < 0) continue;
        while (avcodec_receive_frame(ctx, frame) == 0) {
            shown = present(canvas);
            av_frame_unref(frame);
            if (shown < 0) return -1;
        }
    }
    return shown;
}

static void emit_audio_frame(AVFrame *af) {
#ifdef PLNK_EMBEDDED
    if (!af || af->nb_samples <= 0 || af->sample_rate <= 0) return;
    int ch = af->ch_layout.nb_channels > 0 ? af->ch_layout.nb_channels : 1;
    int ns = af->nb_samples;
    int sr = af->sample_rate;
    int out_n = (sr == 48000) ? ns : (int)((int64_t)ns * 48000 / sr);
    if (out_n <= 0) return;
    if (out_n > 4096) out_n = 4096;
    static int16_t pcm[4096];
    for (int i = 0; i < out_n; ++i) {
        int si = (sr == 48000) ? i : (int)((int64_t)i * sr / 48000);
        if (si >= ns) si = ns - 1;
        float acc = 0.0f;
        for (int c = 0; c < ch; ++c) {
            float v = 0.0f;
            if (af->format == AV_SAMPLE_FMT_FLTP && af->data[c])
                v = ((const float *)af->data[c])[si];
            else if (af->format == AV_SAMPLE_FMT_FLT && af->data[0])
                v = ((const float *)af->data[0])[si * ch + c];
            else if (af->format == AV_SAMPLE_FMT_S16P && af->data[c])
                v = (float)((const int16_t *)af->data[c])[si] / 32768.0f;
            else if (af->format == AV_SAMPLE_FMT_S16 && af->data[0])
                v = (float)((const int16_t *)af->data[0])[si * ch + c] / 32768.0f;
            acc += v;
        }
        float mono = acc / (float)ch;
        if (mono > 1.0f) mono = 1.0f;
        if (mono < -1.0f) mono = -1.0f;
        pcm[i] = (int16_t)(mono * 32767.0f);
    }
    plnk_audio_write_media(pcm, (size_t)out_n);
#else
    (void)af;
#endif
}

static int ts_vpes_sent, ts_vsend_err, ts_vframes_ok, ts_vlast_err;
static int ts_aframes_ok, ts_sync_drops;
static uint64_t ts_rx_bytes;
static char ts_last_avlog[96];

static void video_avlog_cb(void *ptr, int level, const char *fmt, va_list vl) {
    (void)ptr;
    if (level > AV_LOG_ERROR) return;
    char tmp[96];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, vl);
    if (n <= 0) return;
    for (int i = 0; tmp[i]; ++i) {
        if (tmp[i] == '\r' || tmp[i] == '\n' || tmp[i] == '"') tmp[i] = ' ';
    }
    /* Prefer recording a non-AAC (H.264) error if one arrives, otherwise keep first error */
    if (ts_last_avlog[0] == '\0' || (strstr(ts_last_avlog, "AAC") != NULL && strstr(tmp, "AAC") == NULL)) {
        snprintf(ts_last_avlog, sizeof(ts_last_avlog), "%s", tmp);
    }
}

void ts_get_diag(int *vpes, int *serr, int *fok, int *lerr) {
    if (vpes) *vpes = ts_vpes_sent;
    if (serr) *serr = ts_vsend_err;
    if (fok) *fok = ts_vframes_ok;
    if (lerr) *lerr = ts_vlast_err;
}

void ts_get_diag_ex(int *afok, int *sdrops, uint64_t *rxb, char *avlog_out, size_t avlog_cap) {
    if (afok) *afok = ts_aframes_ok;
    if (sdrops) *sdrops = ts_sync_drops;
    if (rxb) *rxb = ts_rx_bytes;
    if (avlog_out && avlog_cap > 0) snprintf(avlog_out, avlog_cap, "%s", ts_last_avlog);
}

/* ---- Native MPEG-TS Streaming Engine ---- */
static void ts_flush_video_pes(void) {
    if (!ts_vlen || !ctx || !pkt) { ts_vlen = 0; return; }
    int64_t use_dts = (ts_vdts != AV_NOPTS_VALUE) ? ts_vdts : ts_vpts;
    /* MPEG-TS video PES is already 1 complete Annex-B Access Unit: send directly (bypassing av_parser_parse2/realloc!) */
    av_packet_unref(pkt);
    if (av_new_packet(pkt, (int)ts_vlen) == 0) {
        memcpy(pkt->data, ts_vbuf, ts_vlen);
        pkt->pts = ts_vpts;
        pkt->dts = use_dts;
        int src = avcodec_send_packet(ctx, pkt);
        ts_vpes_sent++;
        if (src < 0 && src != AVERROR(EAGAIN)) { ts_vsend_err++; ts_vlast_err = src; }
        av_packet_unref(pkt);
    }
    ts_vlen = 0;
}

static void ts_flush_audio_pes(void) {
    if (!ts_alen || !actx || !apkt || !aframe) { ts_alen = 0; return; }
    /* Direct ADTS frame splitter (zero av_parser_parse2 / zero realloc!) */
    size_t pos = 0;
    while (pos + 7u <= ts_alen) {
        if (ts_abuf[pos] != 0xFFu || (ts_abuf[pos + 1u] & 0xF0u) != 0xF0u) {
            pos++;
            continue;
        }
        size_t flen = (size_t)(((ts_abuf[pos + 3u] & 0x03u) << 11) |
                               ((unsigned)ts_abuf[pos + 4u] << 3) |
                               ((unsigned)ts_abuf[pos + 5u] >> 5));
        if (flen < 7u || pos + flen > ts_alen) break;
        av_packet_unref(apkt);
        if (av_new_packet(apkt, (int)flen) == 0) {
            memcpy(apkt->data, ts_abuf + pos, flen);
            if (avcodec_send_packet(actx, apkt) == 0) {
                while (avcodec_receive_frame(actx, aframe) == 0) {
                    ts_aframes_ok++;
                    emit_audio_frame(aframe);
                    av_frame_unref(aframe);
                }
            }
            av_packet_unref(apkt);
        }
        pos += flen;
    }
    ts_alen = 0;
}

static int64_t parse_pes_pts(const uint8_t *p) {
    return (((int64_t)(p[0] & 0x0Eu)) << 29) |
           (((int64_t)p[1]) << 22) |
           (((int64_t)(p[2] & 0xFEu)) << 14) |
           (((int64_t)p[3]) << 7) |
           ((int64_t)(p[4] >> 1));
}

static void ts_process_packet(const uint8_t p[188]) {
    if (p[0] != 0x47u) return;
    int pid = ((p[1] & 0x1F) << 8) | p[2];
    int pusi = (p[1] & 0x40) != 0;
    int afc = (p[3] >> 4) & 3;
    int idx = 4;
    if (afc == 2 || afc == 3) idx += 1 + p[4];
    if ((afc != 1 && afc != 3) || idx >= 188) return;
    const uint8_t *pay = p + idx;
    size_t plen = (size_t)(188 - idx);

    if (pid == 0 && pusi && plen > 1) {
        size_t s = 1u + pay[0];
        if (s + 12u <= plen) {
            int seclen = ((pay[s + 1] & 0x0F) << 8) | pay[s + 2];
            size_t end = s + 3u + (size_t)seclen;
            if (end > plen) end = plen;
            for (size_t q = s + 8u; q + 4u <= end; q += 4u) {
                int prog = (pay[q] << 8) | pay[q + 1];
                int ppid = ((pay[q + 2] & 0x1F) << 8) | pay[q + 3];
                if (prog != 0 && ppid > 0) { ts_pmt_pid = ppid; break; }
            }
        }
        return;
    }
    if (ts_pmt_pid > 0 && pid == ts_pmt_pid && pusi && plen > 1) {
        size_t s = 1u + pay[0];
        if (s + 12u <= plen) {
            int seclen = ((pay[s + 1] & 0x0F) << 8) | pay[s + 2];
            int pil = ((pay[s + 10] & 0x0F) << 8) | pay[s + 11];
            size_t q = s + 12u + (size_t)pil;
            size_t end = s + 3u + (size_t)seclen;
            if (end > plen) end = plen;
            if (end >= 4u) end -= 4u;
            while (q + 5u <= end) {
                uint8_t stype = pay[q];
                int epid = ((pay[q + 1] & 0x1F) << 8) | pay[q + 2];
                int eil = ((pay[q + 3] & 0x0F) << 8) | pay[q + 4];
                if (stype == 0x1Bu) ts_vpid = epid;
                else if (stype == 0x0Fu) ts_apid = epid;
                q += 5u + (size_t)eil;
            }
        }
        return;
    }
    if (pid == ts_vpid) {
        if (pusi && plen >= 9u && pay[0] == 0u && pay[1] == 0u && pay[2] == 1u) {
            if (ts_v_active && ts_vlen > 0) ts_flush_video_pes();
            uint8_t flags = pay[7];
            size_t hlen = pay[8];
            ts_vpts = ((flags & 0x80u) && plen >= 14u) ? parse_pes_pts(pay + 9) : AV_NOPTS_VALUE;
            ts_vdts = ((flags & 0xC0u) == 0xC0u && plen >= 19u) ? parse_pes_pts(pay + 14) : AV_NOPTS_VALUE;
            ts_v_active = 1;
            if (9u + hlen < plen) {
                size_t c = plen - (9u + hlen);
                if (c > 512u * 1024u) c = 512u * 1024u;
                memcpy(ts_vbuf, pay + 9u + hlen, c);
                ts_vlen = c;
            } else {
                ts_vlen = 0;
            }
        } else if (ts_v_active && ts_vlen + plen <= 512u * 1024u) {
            memcpy(ts_vbuf + ts_vlen, pay, plen);
            ts_vlen += plen;
        }
        return;
    }
    if (pid == ts_apid && actx) {
        if (pusi && plen >= 9u && pay[0] == 0u && pay[1] == 0u && pay[2] == 1u) {
            if (ts_a_active && ts_alen > 0) ts_flush_audio_pes();
            size_t hlen = pay[8];
            ts_a_active = 1;
            if (9u + hlen < plen) {
                size_t c = plen - (9u + hlen);
                if (c > 64u * 1024u) c = 64u * 1024u;
                memcpy(ts_abuf, pay + 9u + hlen, c);
                ts_alen = c;
            } else {
                ts_alen = 0;
            }
        } else if (ts_a_active && ts_alen + plen <= 64u * 1024u) {
            memcpy(ts_abuf + ts_alen, pay, plen);
            ts_alen += plen;
        }
    }
}

int ts_begin(void) {
    video_end();
    av_log_set_level(AV_LOG_ERROR);
    av_log_set_callback(video_avlog_cb);
    const AVCodec *vdec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!vdec) return -1;
    ctx = avcodec_alloc_context3(vdec);
    frame = av_frame_alloc();
    pkt = av_packet_alloc();
    if (!ctx || !frame || !pkt) { video_end(); return -1; }
    ctx->thread_count = 1;
    ctx->max_pixels = 4096 * 2304;
    ctx->get_buffer2 = vid_get_buffer2;
    if (avcodec_open2(ctx, vdec, NULL) < 0) { video_end(); return -1; }
    ts_vpes_sent = ts_vsend_err = ts_vframes_ok = ts_vlast_err = 0;
    ts_aframes_ok = ts_sync_drops = 0;
    ts_rx_bytes = 0;
    ts_last_avlog[0] = '\0';

    const AVCodec *adec = avcodec_find_decoder(AV_CODEC_ID_AAC);
    if (adec) {
        actx = avcodec_alloc_context3(adec);
        aframe = av_frame_alloc();
        apkt = av_packet_alloc();
        if (actx) actx->get_buffer2 = vid_get_buffer2;
        if (!actx || !aframe || !apkt || avcodec_open2(actx, adec, NULL) < 0) {
            av_packet_free(&apkt);
            av_frame_free(&aframe);
            avcodec_free_context(&actx);
        }
    }

    ts_rpos = ts_wpos = 0;
    ts_eof_flag = ts_flushed = 0;
    ts_pmt_pid = -1;
    ts_vpid = 0x100;
    ts_apid = 0x101;
    ts_vlen = ts_alen = 0;
    ts_v_active = ts_a_active = 0;
    ts_vpts = AV_NOPTS_VALUE;
    ts_vdts = AV_NOPTS_VALUE;
    first_pts = AV_NOPTS_VALUE;
    draining = 0;
    ts_mode = 1;
    return 0;
}

size_t ts_buffered(void) {
    return (ts_wpos >= ts_rpos) ? (ts_wpos - ts_rpos) : 0u;
}

int ts_feed(const uint8_t *data, size_t len) {
    if (!ts_mode || !data || !len) return 0;
    if (ts_rpos > 0) {
        size_t rem = ts_wpos - ts_rpos;
        if (rem > 0) memmove(ts_ring, ts_ring + ts_rpos, rem);
        ts_wpos = rem;
        ts_rpos = 0;
    }
    size_t space = TS_RING_CAP - ts_wpos;
    if (len > space) len = space;
    if (len > 0) {
        memcpy(ts_ring + ts_wpos, data, len);
        ts_wpos += len;
        ts_rx_bytes += (uint64_t)len;
    }
    return (int)len;
}

void ts_eof(void) {
    ts_eof_flag = 1;
}

static int ts_pop_packet(uint8_t out[188]) {
    if (source && ts_mode == 2) {
        while (offset + 188 <= source_size) {
            if (source[offset] == 0x47u) {
                memcpy(out, source + offset, 188u);
                offset += 188;
                return 1;
            }
            offset++;
            ts_sync_drops++;
        }
        return 0;
    }
    while (ts_rpos + 188u <= ts_wpos) {
        if (ts_ring[ts_rpos] == 0x47u) {
            memcpy(out, ts_ring + ts_rpos, 188u);
            ts_rpos += 188u;
            return 1;
        }
        ts_rpos++;
        ts_sync_drops++;
    }
    return 0;
}

int ts_tick(uint32_t *dst, int64_t elapsed) {
    if (!ts_mode || !dst || !ctx) return -1;
    int skipped = 0;
    for (int step = 0; step < 2048; ++step) {
        if (!frame->data[0]) {
            int r = avcodec_receive_frame(ctx, frame);
            if (r == AVERROR_EOF) return 2;
            if (r == AVERROR(EAGAIN)) {
                if (draining) return 0;
                uint8_t tp[188];
                if (ts_pop_packet(tp)) {
                    ts_process_packet(tp);
                    continue;
                }
                if (ts_eof_flag || ts_mode == 2) {
                    if (!ts_flushed) {
                        ts_flushed = 1;
                        if (ts_v_active && ts_vlen > 0) ts_flush_video_pes();
                        if (ts_a_active && ts_alen > 0) ts_flush_audio_pes();
                        draining = 1;
                        (void)avcodec_send_packet(ctx, NULL);
                        continue;
                    }
                }
                return 0; /* waiting for more stream bytes */
            }
            if (r < 0) return -1;
        }
        int64_t pts = frame->best_effort_timestamp;
        if (pts != AV_NOPTS_VALUE) {
            if (first_pts == AV_NOPTS_VALUE || pts < first_pts) first_pts = pts;
            int64_t ms = (pts - first_pts) / 90;
            if (ms > 600000) return -1;
            if (ms > elapsed) return 0;
            /* If decoding falls behind 60fps clock, drop up to 3 stale frames to stay 100% in sync with audio */
            if (elapsed - ms > 50 && skipped < 3) {
                av_frame_unref(frame);
                skipped++;
                continue;
            }
        }
        int shown = present(dst);
        if (shown > 0) ts_vframes_ok++;
        av_frame_unref(frame);
        return shown;
    }
    return 0;
}

/* ---- In-memory MP4 / TS player ---- */
static int read_movie(void *unused, uint8_t *out, int n) {
    (void)unused;
    if (n > source_size - offset) n = source_size - offset;
    if (n <= 0) return AVERROR_EOF;
    memcpy(out, source + offset, (size_t)n);
    offset += n;
    return n;
}

static int64_t seek_movie(void *unused, int64_t p, int whence) {
    (void)unused;
    if (whence == AVSEEK_SIZE) return source_size;
    whence &= ~AVSEEK_FORCE;
    int base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? offset : whence == SEEK_END ? source_size : -1;
    if (base < 0 || p < -base || p > source_size - base) return -1;
    return offset = base + (int)p;
}

int movie_begin(const uint8_t *data, int n) {
    video_end();
    const int is_mp4 = (data && n >= 12 && !memcmp(data + 4, "ftyp", 4));
    const int is_ts  = (data && n >= 376 && data[0] == 0x47u && data[188] == 0x47u);
    if (!data || n > 32 * 1024 * 1024 || (!is_mp4 && !is_ts)) return -1;
    if (is_ts) {
        if (ts_begin() != 0) return -1;
        source = data;
        source_size = n;
        offset = 0;
        ts_mode = 2; /* in-memory TS buffer */
        ts_eof_flag = 1;
        return 0;
    }
    av_log_set_level(AV_LOG_ERROR);
    source = data; source_size = n; offset = draining = 0; first_pts = AV_NOPTS_VALUE; atrack = -1;
    uint8_t *buffer = av_malloc(32768);
    if (!buffer) goto fail;
    io = avio_alloc_context(buffer, 32768, 0, NULL, read_movie, NULL, seek_movie);
    if (!io) { av_free(buffer); goto fail; }
    movie = avformat_alloc_context();
    if (!movie) goto fail;
    movie->pb = io;
    movie->flags |= AVFMT_FLAG_CUSTOM_IO;
    movie->max_streams = 16;
    const AVInputFormat *fmt = av_find_input_format("mov");
    if (!fmt || avformat_open_input(&movie, NULL, fmt, NULL) < 0) goto fail;
    int vfound = 0;
    for (int ti = 0; ti < (int)movie->nb_streams; ti++) {
        AVCodecParameters *par = movie->streams[ti]->codecpar;
        if (!vfound && par->codec_id == AV_CODEC_ID_H264) {
            const AVCodec *dec = avcodec_find_decoder(AV_CODEC_ID_H264);
            if (!dec) goto fail;
            ctx = avcodec_alloc_context3(dec); frame = av_frame_alloc(); pkt = av_packet_alloc();
            if (!ctx || !frame || !pkt || avcodec_parameters_to_context(ctx, par) < 0) goto fail;
            ctx->max_pixels = 4096 * 2304; ctx->thread_count = 1;
            ctx->get_buffer2 = vid_get_buffer2;
            if (avcodec_open2(ctx, dec, NULL) < 0) goto fail;
            track = ti; vfound = 1;
        } else if (atrack < 0 && par->codec_id == AV_CODEC_ID_AAC) {
            const AVCodec *adec = avcodec_find_decoder(AV_CODEC_ID_AAC);
            if (adec) {
                actx = avcodec_alloc_context3(adec);
                aframe = av_frame_alloc();
                if (actx && aframe && avcodec_parameters_to_context(actx, par) >= 0) {
                    actx->thread_count = 1;
                    actx->get_buffer2 = vid_get_buffer2;
                    if (avcodec_open2(actx, adec, NULL) >= 0) atrack = ti;
                    else { av_frame_free(&aframe); avcodec_free_context(&actx); }
                } else { av_frame_free(&aframe); avcodec_free_context(&actx); }
            }
        }
    }
    if (vfound) return 0;
fail:
    video_end();
    return -1;
}

int movie_tick(uint32_t *dst, int64_t elapsed) {
    if (ts_mode) return ts_tick(dst, elapsed);
    if (!movie || !dst || !ctx) return -1;
    for (int count = 0; count < 64; count++) {
        if (!frame->data[0]) {
            int r = avcodec_receive_frame(ctx, frame);
            if (r == AVERROR_EOF) return 2;
            if (r == AVERROR(EAGAIN) && !draining) {
                int status = av_read_frame(movie, pkt);
                if (status == AVERROR_EOF) {
                    draining = 1;
                    if (avcodec_send_packet(ctx, NULL) < 0) return -1;
                    if (actx) (void)avcodec_send_packet(actx, NULL);
                } else if (status < 0) return -1;
                else {
                    if (pkt->stream_index == track) (void)avcodec_send_packet(ctx, pkt);
                    else if (pkt->stream_index == atrack && actx) {
                        if (avcodec_send_packet(actx, pkt) == 0) {
                            while (avcodec_receive_frame(actx, aframe) == 0) {
                                emit_audio_frame(aframe);
                                av_frame_unref(aframe);
                            }
                        }
                    }
                    av_packet_unref(pkt);
                }
                continue;
            }
            if (r < 0) return -1;
        }
        int64_t pts = frame->best_effort_timestamp;
        if (pts != AV_NOPTS_VALUE) {
            if (first_pts == AV_NOPTS_VALUE || pts < first_pts) first_pts = pts;
            if ((uint64_t)pts - (uint64_t)first_pts > INT64_MAX) return -1;
            int64_t ms = av_rescale_q(pts - first_pts, movie->streams[track]->time_base, (AVRational){1, 1000});
            if (ms < 0 || ms > 600000) return -1;
            if (ms > elapsed) return 0;
        }
        int shown = present(dst);
        if (shown > 0) ts_vframes_ok++;
        av_frame_unref(frame);
        return shown;
    }
    return 0;
}
