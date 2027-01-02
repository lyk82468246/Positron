/*
 * FFmpeg 3.4.14 software demux/decode backend.
 *
 * The public DLL owns the input buffer and calls this backend synchronously.
 * FFmpeg sees only a memory AVIOContext; it never opens a URL or starts a
 * worker thread.  Output buffers are borrowed by the Positron callbacks.
 */

#include "positron_media_ffmpeg.h"
#include "positron_accel_loader.h"

#ifndef inline
#define inline __inline
#endif

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavformat/avformat.h"
#include "libavformat/avio.h"
#include "libavcodec/avcodec.h"
#include "libavutil/avutil.h"
#include "libavutil/error.h"
#include "libavutil/frame.h"
#include "libavutil/mathematics.h"
#include "libavutil/mem.h"
#include "libavutil/log.h"
#include "libavcodec/h264_parse.h"
#include "libavcodec/h2645_parse.h"
/* WM6 CRT headers omit these; the existing private runtime supplies them. */
extern int64_t llrint(double value);
extern void abort(void);
#include "libavutil/internal.h"
#include "libavcodec/golomb.h"
#ifndef av_restrict
#define av_restrict
#endif
#include "libavcodec/idctdsp.h"
#include "libavcodec/mpegaudiodsp.h"
#include "libavcodec/h264dsp.h"
#include "libavcodec/h264chroma.h"
#include "libavutil/float_dsp.h"
#include "libavutil/pixfmt.h"
#include "libavutil/samplefmt.h"

static const PositronAccelMediaDsp *pm_ff_get_media_dsp(void)
{
    const PositronAccelVTable *vt;
    vt = PositronAccel_IsProcessDisabled() ? NULL : PositronAccel_GetVTable();
    if (vt == NULL || vt->media_dsp == NULL) return NULL;
    if (vt->media_dsp->struct_size != (unsigned int)sizeof(PositronAccelMediaDsp)) {
        return NULL;
    }
    return vt->media_dsp;
}

void positron_ff_idctdsp_init(IDCTDSPContext *c, AVCodecContext *avctx,
                              unsigned high_bit_depth)
{
    const PositronAccelMediaDsp *md;
    int perm_none;
    md = pm_ff_get_media_dsp();
    if (md == NULL || c == NULL || avctx == NULL) return;
    perm_none = (md->flags & POSITRON_MEDIA_DSP_FLAG_IDCT_PERM_NONE) != 0U;
    if (!avctx->lowres && !high_bit_depth &&
        ((perm_none && (avctx->idct_algo == FF_IDCT_AUTO ||
                       avctx->idct_algo == FF_IDCT_SIMPLEAUTO ||
                       avctx->idct_algo == FF_IDCT_SIMPLEARMV5TE)) ||
         (!perm_none &&
          ((avctx->idct_algo == FF_IDCT_AUTO && !(avctx->flags & AV_CODEC_FLAG_BITEXACT)) ||
           avctx->idct_algo == FF_IDCT_SIMPLEARMV6))) &&
        md->simple_idct != NULL && md->simple_idct_put != NULL &&
        md->simple_idct_add != NULL) {
        c->idct      = md->simple_idct;
        c->idct_put  = md->simple_idct_put;
        c->idct_add  = md->simple_idct_add;
        c->perm_type = perm_none ? FF_IDCT_PERM_NONE : FF_IDCT_PERM_LIBMPEG2;
    }
    if (md->add_pixels_clamped != NULL) {
        c->add_pixels_clamped = md->add_pixels_clamped;
    }
}

void positron_ff_mpadsp_init(MPADSPContext *s)
{
    const PositronAccelMediaDsp *md;
    md = pm_ff_get_media_dsp();
    if (md == NULL || s == NULL) return;
    if (md->mpadsp_apply_window_fixed != NULL) {
        s->apply_window_fixed = md->mpadsp_apply_window_fixed;
    }
}

void positron_ff_h264dsp_init(H264DSPContext *c, int bit_depth,
                              int chroma_format_idc)
{
    const PositronAccelMediaDsp *md;
    md = pm_ff_get_media_dsp();
    if (md == NULL || c == NULL || bit_depth != 8) return;
    if (md->h264_idct_add != NULL) c->h264_idct_add = md->h264_idct_add;
    if (md->h264_idct_dc_add != NULL) c->h264_idct_dc_add = md->h264_idct_dc_add;
    if (md->h264_idct_add16 != NULL) c->h264_idct_add16 = md->h264_idct_add16;
    if (md->h264_idct_add16intra != NULL) c->h264_idct_add16intra = md->h264_idct_add16intra;
    if (chroma_format_idc <= 1 && md->h264_idct_add8 != NULL) {
        c->h264_idct_add8 = md->h264_idct_add8;
    }
}

void positron_ff_h264chroma_init(H264ChromaContext *c, int bit_depth)
{
    const PositronAccelMediaDsp *md;
    md = pm_ff_get_media_dsp();
    if (md == NULL || c == NULL || bit_depth != 8) return;
    if (md->put_h264_chroma_mc8 != NULL) c->put_h264_chroma_pixels_tab[0] = md->put_h264_chroma_mc8;
    if (md->avg_h264_chroma_mc8 != NULL) c->avg_h264_chroma_pixels_tab[0] = md->avg_h264_chroma_mc8;
    if (md->put_h264_chroma_mc4 != NULL) c->put_h264_chroma_pixels_tab[1] = md->put_h264_chroma_mc4;
    if (md->avg_h264_chroma_mc4 != NULL) c->avg_h264_chroma_pixels_tab[1] = md->avg_h264_chroma_mc4;
}

void positron_ff_float_dsp_init(AVFloatDSPContext *fdsp)
{
    const PositronAccelMediaDsp *md;
    md = pm_ff_get_media_dsp();
    if (md == NULL || fdsp == NULL) return;
    if (md->vector_fmul != NULL) fdsp->vector_fmul = md->vector_fmul;
    if (md->vector_fmac_scalar != NULL) fdsp->vector_fmac_scalar = md->vector_fmac_scalar;
    if (md->vector_fmul_scalar != NULL) fdsp->vector_fmul_scalar = md->vector_fmul_scalar;
    if (md->vector_fmul_window != NULL) fdsp->vector_fmul_window = md->vector_fmul_window;
    if (md->vector_fmul_add != NULL) fdsp->vector_fmul_add = md->vector_fmul_add;
    if (md->vector_fmul_reverse != NULL) fdsp->vector_fmul_reverse = md->vector_fmul_reverse;
    if (md->butterflies_float != NULL) fdsp->butterflies_float = md->butterflies_float;
}

#define PMEDIA_FFMPEG_IO_BYTES 4096
#define PMEDIA_FFMPEG_STREAM_IO_BYTES 32768
#define PMEDIA_FFMPEG_STREAM_WIN_DEFAULT 65536
#define PMEDIA_FFMPEG_STREAM_PREFETCH_INIT 16384
#define PMEDIA_FFMPEG_MAX_AUDIO_CHANNELS 2
#define PMEDIA_FFMPEG_MAX_AUDIO_SAMPLES 8192

struct pmedia_ffmpeg {
    const unsigned char *input;
    int input_bytes;
    int input_position;
    int streaming_io;
    pm_source_callbacks source;
    int source_seekable;
    pm_position stream_size;
    pm_position source_pos;
    pm_position logical_pos;
    int source_eof;
    int stream_would_block;
    int stream_io_error;
    unsigned char *win_buf;
    int win_cap;
    pm_position win_start;
    pm_position win_end;
    int stream_min_prefetch;
    int max_video_width;
    int max_video_height;
    pm_output_callbacks output;
    AVFormatContext *format;
    AVIOContext *io;
    unsigned char *io_buffer;
    AVCodecContext *video_codec;
    AVCodecContext *audio_codec;
    AVFrame *frame;
    int video_stream;
    int audio_stream;
    int input_eof;
    int video_flush_sent;
    int audio_flush_sent;
    int video_drained;
    int audio_drained;
    int mp4_nal_length;
    int video_packets_read;
    int audio_packets_read;
    int nonzero_seeked;
    pm_position video_next_pts_us;
    int video_next_pts_valid;
    pm_position raw_h264_duration_us;
    unsigned char *audio_buffer;
    int audio_buffer_bytes;
    int opened_format;
    int open_flags;
    int schedule_video;
    int schedule_audio;
    int schedule_av;
    int mixed_audio;
    pmedia_ffmpeg *av_audio;
    int av_video_done;
    int av_audio_done;
    int mixed_pts_valid;
    pm_position mixed_last_pts;
    int audio_pending;
    pm_position audio_samples;
    int audio_rate;
    int audio_channels;
    pm_audio_block pending_audio;
    int video_pending;
    int clock_anchored;
    pm_position clock_anchor_us;
    pm_position pts_anchor_us;
    pm_position last_pts_us;
    pm_position pump_clock_us;
    pm_video_frame pending_video;
    const char *clock_error;
    int sync_av;
    pmedia_ffmpeg_master_clock_fn sync_clock_fn;
    void *sync_clock_opaque;
    AVFrame *sync_video_frame;
    pm_video_frame sync_pending_video;
    int sync_video_pending;
    int sync_audio_pending;
    AVPacket sync_pending_pkt;
    int sync_has_pending_pkt;
    int sync_clock_anchored;
    pm_position sync_clock_anchor_us;
    pm_position sync_pts_anchor_us;
    int sync_skip_nonref;
    int sync_v_in_flight;
    pm_sync_stats sync_stats;
};

static void pm_ff_error(char *error_text, int error_text_bytes,
                        const char *message)
{
    int length;

    if (error_text == NULL || error_text_bytes <= 0) return;
    if (message == NULL) message = "FFmpeg software backend failed";
    length = (int)strlen(message);
    if (length >= error_text_bytes) length = error_text_bytes - 1;
    memcpy(error_text, message, (size_t)length);
    error_text[length] = '\0';
}

static void pm_ff_error_code(char *error_text, int error_text_bytes,
                             const char *prefix, int error_code)
{
    char buffer[64];
    if (prefix == NULL) prefix = "FFmpeg error";
    av_strerror(error_code, buffer, sizeof(buffer));
    if (error_text != NULL && error_text_bytes > 0) {
        _snprintf(error_text, error_text_bytes, "%s: %s", prefix, buffer);
        error_text[error_text_bytes - 1] = '\0';
    }
}

static int pm_ff_read(void *opaque, unsigned char *buffer, int buffer_bytes)
{
    pmedia_ffmpeg *context;
    int remaining;

    context = (pmedia_ffmpeg *)opaque;
    if (context == NULL || buffer == NULL || buffer_bytes < 0) {
        return AVERROR(EINVAL);
    }
    remaining = context->input_bytes - context->input_position;
    if (remaining <= 0) return AVERROR_EOF;
    if (buffer_bytes > remaining) buffer_bytes = remaining;
    memcpy(buffer, context->input + context->input_position,
           (size_t)buffer_bytes);
    context->input_position += buffer_bytes;
    return buffer_bytes;
}

static int64_t pm_ff_seek(void *opaque, int64_t offset, int whence)
{
    pmedia_ffmpeg *context;
    int64_t position;

    context = (pmedia_ffmpeg *)opaque;
    if (context == NULL) return AVERROR(EINVAL);
    if (whence & AVSEEK_SIZE) return context->input_bytes;
    if ((whence & 0xFFFF) == SEEK_SET) position = offset;
    else if ((whence & 0xFFFF) == SEEK_CUR) {
        position = (int64_t)context->input_position + offset;
    } else if ((whence & 0xFFFF) == SEEK_END) {
        position = (int64_t)context->input_bytes + offset;
    } else {
        return AVERROR(EINVAL);
    }
    if (position < 0 || position > context->input_bytes) {
        return AVERROR(EINVAL);
    }
    context->input_position = (int)position;
    return position;
}

static int pm_ff_stream_grow_win(pmedia_ffmpeg *context, int needed)
{
    unsigned char *grown;
    int next_cap;

    if (needed <= context->win_cap) return PMEDIA_OK;
    if (needed > PMEDIA_STREAMING_MAX_PACKET_BYTES) return PMEDIA_ERROR_LIMIT;
    next_cap = context->win_cap > 0 ? context->win_cap : PMEDIA_FFMPEG_STREAM_WIN_DEFAULT;
    while (next_cap < needed) {
        next_cap *= 2;
        if (next_cap > PMEDIA_STREAMING_MAX_PACKET_BYTES) {
            next_cap = PMEDIA_STREAMING_MAX_PACKET_BYTES;
            break;
        }
    }
    grown = (unsigned char *)realloc(context->win_buf, (size_t)next_cap);
    if (grown == NULL) return PMEDIA_ERROR_MEMORY;
    context->win_buf = grown;
    context->win_cap = next_cap;
    return PMEDIA_OK;
}

static int pm_ff_stream_sync_source_pos(pmedia_ffmpeg *context, pm_position target)
{
    pm_position actual;
    int res;

    if (context->source_pos == target) return PMEDIA_OK;
    if (!context->source_seekable || context->source.seek == NULL) {
        context->stream_io_error = PMEDIA_ERROR_NOT_SEEKABLE;
        return PMEDIA_ERROR_NOT_SEEKABLE;
    }
    actual = 0;
    res = context->source.seek(context->source.context, target, PMEDIA_SEEK_SET, &actual);
    if (res != PMEDIA_OK || actual != target) {
        context->stream_io_error = PMEDIA_ERROR_NOT_SEEKABLE;
        return PMEDIA_ERROR_NOT_SEEKABLE;
    }
    context->source_pos = target;
    context->source_eof = 0;
    return PMEDIA_OK;
}

static int pm_ff_stream_fill_seekable(pmedia_ffmpeg *context,
                                      pm_position target_pos,
                                      int min_bytes)
{
    int keep;
    int want;
    int space;
    int got;
    int res;

    if (min_bytes < 1) min_bytes = 1;
    if (min_bytes > PMEDIA_STREAMING_MAX_PACKET_BYTES) return PMEDIA_ERROR_LIMIT;
    if (target_pos >= context->win_start &&
        target_pos + (pm_position)min_bytes <= context->win_end) {
        return PMEDIA_OK;
    }
    if (context->source_eof && target_pos >= context->win_start && target_pos <= context->win_end) {
        return PMEDIA_OK;
    }
    res = pm_ff_stream_grow_win(context, min_bytes);
    if (res != PMEDIA_OK) return res;

    if (target_pos >= context->win_start && target_pos <= context->win_end) {
        keep = (int)(context->win_end - target_pos);
        if (keep > 0 && target_pos > context->win_start) {
            memmove(context->win_buf,
                    context->win_buf + (int)(target_pos - context->win_start),
                    (size_t)keep);
        }
        context->win_start = target_pos;
        context->win_end = target_pos + keep;
    } else {
        context->win_start = target_pos;
        context->win_end = target_pos;
    }

    res = pm_ff_stream_sync_source_pos(context, context->win_end);
    if (res != PMEDIA_OK) return res;

    while (context->win_end - target_pos < (pm_position)min_bytes) {
        space = context->win_cap - (int)(context->win_end - context->win_start);
        if (space <= 0) break;
        want = space > PMEDIA_FFMPEG_STREAM_IO_BYTES ? PMEDIA_FFMPEG_STREAM_IO_BYTES : space;
        if (want < min_bytes - (int)(context->win_end - target_pos)) {
            want = min_bytes - (int)(context->win_end - target_pos);
            if (want > space) want = space;
        }
        got = 0;
        res = context->source.read(context->source.context,
                                   context->win_buf + (int)(context->win_end - context->win_start),
                                   want, &got);
        if (got < 0 || got > want) {
            context->stream_io_error = PMEDIA_ERROR_IO;
            return PMEDIA_ERROR_IO;
        }
        context->win_end += got;
        context->source_pos += got;
        if (res == PMEDIA_WOULD_BLOCK || (res == PMEDIA_OK && got == 0)) {
            return PMEDIA_WOULD_BLOCK;
        }
        if (res != PMEDIA_OK && res != PMEDIA_EOF) {
            context->stream_io_error = PMEDIA_ERROR_IO;
            return PMEDIA_ERROR_IO;
        }
        if (res == PMEDIA_EOF) {
            context->source_eof = 1;
            break;
        }
    }
    return PMEDIA_OK;
}

static int pm_ff_stream_fill_forward(pmedia_ffmpeg *context,
                                     pm_position committed_pos,
                                     int min_bytes)
{
    int keep;
    int space;
    int got;
    int res;

    if (min_bytes < 1) min_bytes = 1;
    if (min_bytes > PMEDIA_STREAMING_MAX_PACKET_BYTES) return PMEDIA_ERROR_LIMIT;
    if (committed_pos > context->win_start && committed_pos <= context->win_end) {
        keep = (int)(context->win_end - committed_pos);
        if (keep > 0) {
            memmove(context->win_buf,
                    context->win_buf + (int)(committed_pos - context->win_start),
                    (size_t)keep);
        }
        context->win_start = committed_pos;
        context->win_end = committed_pos + keep;
    } else if (committed_pos > context->win_end) {
        context->win_start = committed_pos;
        context->win_end = committed_pos;
    }
    if (context->source_eof || context->win_end - committed_pos >= (pm_position)min_bytes) {
        return PMEDIA_OK;
    }
    res = pm_ff_stream_grow_win(context, min_bytes);
    if (res != PMEDIA_OK) return res;

    while (context->win_end - committed_pos < (pm_position)min_bytes) {
        space = context->win_cap - (int)(context->win_end - context->win_start);
        if (space <= 0) break;
        got = 0;
        res = context->source.read(context->source.context,
                                   context->win_buf + (int)(context->win_end - context->win_start),
                                   space, &got);
        if (got < 0 || got > space) {
            context->stream_io_error = PMEDIA_ERROR_IO;
            return PMEDIA_ERROR_IO;
        }
        context->win_end += got;
        context->source_pos += got;
        if (res == PMEDIA_WOULD_BLOCK || (res == PMEDIA_OK && got == 0)) {
            if (context->win_end - committed_pos >= (pm_position)min_bytes) {
                return PMEDIA_OK;
            }
            return PMEDIA_WOULD_BLOCK;
        }
        if (res != PMEDIA_OK && res != PMEDIA_EOF) {
            context->stream_io_error = PMEDIA_ERROR_IO;
            return PMEDIA_ERROR_IO;
        }
        if (res == PMEDIA_EOF) {
            context->source_eof = 1;
            break;
        }
    }
    return PMEDIA_OK;
}

static int pm_ff_stream_read(void *opaque, unsigned char *buffer, int buffer_bytes)
{
    pmedia_ffmpeg *context;
    pm_position avail;
    int copy_bytes;
    int want;
    int got;
    int res;

    context = (pmedia_ffmpeg *)opaque;
    if (context == NULL || buffer == NULL || buffer_bytes < 0) {
        return AVERROR(EINVAL);
    }
    if (buffer_bytes == 0) return 0;

    if (context->logical_pos >= context->win_start &&
        context->logical_pos < context->win_end) {
        avail = context->win_end - context->logical_pos;
        copy_bytes = avail > (pm_position)buffer_bytes ? buffer_bytes : (int)avail;
        memcpy(buffer,
               context->win_buf + (int)(context->logical_pos - context->win_start),
               (size_t)copy_bytes);
        context->logical_pos += copy_bytes;
        return copy_bytes;
    }

    if (context->source_seekable) {
        if (context->stream_size >= 0 && context->logical_pos >= context->stream_size) {
            context->source_eof = 1;
            return AVERROR_EOF;
        }
        res = pm_ff_stream_sync_source_pos(context, context->logical_pos);
        if (res != PMEDIA_OK) return AVERROR(EIO);
        want = context->win_cap;
        if (want > PMEDIA_FFMPEG_STREAM_WIN_DEFAULT) want = PMEDIA_FFMPEG_STREAM_WIN_DEFAULT;
        if (want < buffer_bytes && buffer_bytes <= context->win_cap) want = buffer_bytes;
        if (want <= 0) {
            res = pm_ff_stream_grow_win(context, PMEDIA_FFMPEG_STREAM_WIN_DEFAULT);
            if (res != PMEDIA_OK) return AVERROR(ENOMEM);
            want = context->win_cap;
        }
        got = 0;
        res = context->source.read(context->source.context, context->win_buf, want, &got);
        if (got < 0 || got > want) {
            context->stream_io_error = PMEDIA_ERROR_IO;
            return AVERROR(EIO);
        }
        context->win_start = context->logical_pos;
        context->win_end = context->logical_pos + got;
        context->source_pos += got;
        if (got > 0) {
            if (res == PMEDIA_EOF) context->source_eof = 1;
            copy_bytes = got > buffer_bytes ? buffer_bytes : got;
            memcpy(buffer, context->win_buf, (size_t)copy_bytes);
            context->logical_pos += copy_bytes;
            return copy_bytes;
        }
        if (res == PMEDIA_EOF) {
            context->source_eof = 1;
            return AVERROR_EOF;
        }
        if (res == PMEDIA_WOULD_BLOCK || res == PMEDIA_OK) {
            /* Never return AVERROR(EAGAIN) to FFmpeg: avformat_find_stream_info
             * and av_seek_frame loop forever on EAGAIN once eof_reached is set.
             * Return AVERROR(EIO) so FFmpeg aborts immediately while we distinguish
             * transient suspension via context->stream_would_block. */
            context->stream_would_block = 1;
            return AVERROR(EIO);
        }
        context->stream_io_error = PMEDIA_ERROR_IO;
        return AVERROR(EIO);
    }

    /* Forward-only stream: append to rolling window so we can replay on WOULD_BLOCK. */
    if (context->source_eof) return AVERROR_EOF;
    if (context->win_end - context->win_start >= (pm_position)context->win_cap) {
        int next_need;
        next_need = context->win_cap + PMEDIA_FFMPEG_STREAM_IO_BYTES;
        res = pm_ff_stream_grow_win(context, next_need);
        if (res != PMEDIA_OK) {
            /* Discard bytes already consumed by logical_pos only as fallback. */
            if (context->logical_pos > context->win_start &&
                context->logical_pos <= context->win_end) {
                int keep;
                keep = (int)(context->win_end - context->logical_pos);
                if (keep > 0) {
                    memmove(context->win_buf,
                            context->win_buf + (int)(context->logical_pos - context->win_start),
                            (size_t)keep);
                }
                context->win_start = context->logical_pos;
                context->win_end = context->logical_pos + keep;
            } else {
                context->stream_io_error = res;
                return AVERROR(EIO);
            }
        }
    }
    want = context->win_cap - (int)(context->win_end - context->win_start);
    if (want <= 0) {
        context->stream_io_error = PMEDIA_ERROR_LIMIT;
        return AVERROR(EIO);
    }
    if (want > PMEDIA_FFMPEG_STREAM_IO_BYTES) want = PMEDIA_FFMPEG_STREAM_IO_BYTES;
    got = 0;
    res = context->source.read(context->source.context,
                               context->win_buf + (int)(context->win_end - context->win_start),
                               want, &got);
    if (got < 0 || got > want) {
        context->stream_io_error = PMEDIA_ERROR_IO;
        return AVERROR(EIO);
    }
    context->win_end += got;
    context->source_pos += got;
    if (got > 0) {
        if (res == PMEDIA_EOF) context->source_eof = 1;
        avail = context->win_end - context->logical_pos;
        copy_bytes = avail > (pm_position)buffer_bytes ? buffer_bytes : (int)avail;
        memcpy(buffer,
               context->win_buf + (int)(context->logical_pos - context->win_start),
               (size_t)copy_bytes);
        context->logical_pos += copy_bytes;
        return copy_bytes;
    }
    if (res == PMEDIA_EOF) {
        context->source_eof = 1;
        return AVERROR_EOF;
    }
    if (res == PMEDIA_WOULD_BLOCK || res == PMEDIA_OK) {
        /* Never return AVERROR(EAGAIN) to FFmpeg (avformat_find_stream_info loops). */
        context->stream_would_block = 1;
        return AVERROR(EIO);
    }
    context->stream_io_error = PMEDIA_ERROR_IO;
    return AVERROR(EIO);
}

static int64_t pm_ff_stream_seek(void *opaque, int64_t offset, int whence)
{
    pmedia_ffmpeg *context;
    int64_t position;

    context = (pmedia_ffmpeg *)opaque;
    if (context == NULL) return AVERROR(EINVAL);
    if (whence & AVSEEK_SIZE) {
        /* Return 0 (not AVERROR(ENOSYS)) when size is unknown: FFmpeg 3.4.14
         * mp3_parse_info_tag() casts avio_size() to uint64_t, so a negative
         * error underflows to ~2^64 and wrongly zeroes mp3->frames / end_pad. */
        return context->stream_size >= 0 ? (int64_t)context->stream_size : (int64_t)0;
    }
    if (!context->source_seekable) return AVERROR(ENOSYS);
    if ((whence & 0xFFFF) == SEEK_SET) {
        position = offset;
    } else if ((whence & 0xFFFF) == SEEK_CUR) {
        position = (int64_t)context->logical_pos + offset;
    } else if ((whence & 0xFFFF) == SEEK_END) {
        if (context->stream_size < 0) return AVERROR(EINVAL);
        position = (int64_t)context->stream_size + offset;
    } else {
        return AVERROR(EINVAL);
    }
    if (position < 0 || (context->stream_size >= 0 && position > (int64_t)context->stream_size)) {
        return AVERROR(EINVAL);
    }
    context->logical_pos = (pm_position)position;
    if (context->stream_size < 0 || position < (int64_t)context->stream_size) {
        context->source_eof = 0;
    }
    return position;
}

static int pm_ff_container(const char *name)
{
    if (name == NULL) return PMEDIA_CONTAINER_UNKNOWN;
    if (strstr(name, "avi") != NULL) return PMEDIA_CONTAINER_AVI;
    if (strstr(name, "mov") != NULL || strstr(name, "mp4") != NULL ||
        strstr(name, "3gp") != NULL || strstr(name, "mj2") != NULL) {
        return PMEDIA_CONTAINER_MP4;
    }
    if (strstr(name, "mpegts") != NULL || strstr(name, "mpegtsraw") != NULL) {
        return PMEDIA_CONTAINER_MPEG_TS;
    }
    if (strstr(name, "mpegvideo") != NULL ||
        strstr(name, "h264") != NULL || strstr(name, "m4v") != NULL ||
        strstr(name, "mjpeg") != NULL || strstr(name, "aac") != NULL ||
        strstr(name, "mp3") != NULL) {
        return PMEDIA_CONTAINER_RAW;
    }
    if (strstr(name, "mpeg") != NULL) return PMEDIA_CONTAINER_MPEG_PS;
    if (strstr(name, "wav") != NULL) return PMEDIA_CONTAINER_WAV;
    if (strstr(name, "flv") != NULL) return PMEDIA_CONTAINER_FLV;
    if (strstr(name, "amr") != NULL) return PMEDIA_CONTAINER_AMR;
    return PMEDIA_CONTAINER_UNKNOWN;
}

static int pm_ff_codec(enum AVCodecID codec_id)
{
    switch (codec_id) {
    case AV_CODEC_ID_PCM_S16LE:
    case AV_CODEC_ID_PCM_S8:
    case AV_CODEC_ID_PCM_U8:
    case AV_CODEC_ID_PCM_U16LE:
        return PMEDIA_CODEC_PCM;
    case AV_CODEC_ID_ADPCM_IMA_WAV:
        return PMEDIA_CODEC_IMA_ADPCM;
    case AV_CODEC_ID_MP2:
        return PMEDIA_CODEC_MP2;
    case AV_CODEC_ID_MP3:
        return PMEDIA_CODEC_MP3;
    case AV_CODEC_ID_AAC:
        return PMEDIA_CODEC_AAC_LC;
    case AV_CODEC_ID_AMR_NB:
        return PMEDIA_CODEC_AMR_NB;
    case AV_CODEC_ID_AMR_WB:
        return PMEDIA_CODEC_AMR_WB;
    case AV_CODEC_ID_H264:
        return PMEDIA_CODEC_H264;
    case AV_CODEC_ID_MPEG4:
        return PMEDIA_CODEC_MPEG4_PART2;
    case AV_CODEC_ID_MPEG1VIDEO:
        return PMEDIA_CODEC_MPEG1_VIDEO;
    case AV_CODEC_ID_MPEG2VIDEO:
        return PMEDIA_CODEC_MPEG2_VIDEO;
    case AV_CODEC_ID_MJPEG:
        return PMEDIA_CODEC_MJPEG;
    case AV_CODEC_ID_H263:
        return PMEDIA_CODEC_H263;
    case AV_CODEC_ID_WMAV1:
    case AV_CODEC_ID_WMAV2:
        return PMEDIA_CODEC_WMA;
    case AV_CODEC_ID_WMV1:
    case AV_CODEC_ID_WMV2:
    case AV_CODEC_ID_WMV3:
        return PMEDIA_CODEC_WMV;
    default:
        return PMEDIA_CODEC_UNKNOWN;
    }
}

static int pm_ff_is_video_supported(enum AVCodecID codec_id)
{
    return codec_id == AV_CODEC_ID_H264 || codec_id == AV_CODEC_ID_MPEG4 ||
           codec_id == AV_CODEC_ID_MPEG1VIDEO ||
           codec_id == AV_CODEC_ID_MPEG2VIDEO ||
           codec_id == AV_CODEC_ID_MJPEG || codec_id == AV_CODEC_ID_H263;
}

static int pm_ff_is_audio_supported(enum AVCodecID codec_id)
{
    return codec_id == AV_CODEC_ID_PCM_S16LE ||
           codec_id == AV_CODEC_ID_PCM_S8 || codec_id == AV_CODEC_ID_PCM_U8 ||
           codec_id == AV_CODEC_ID_PCM_U16LE ||
           codec_id == AV_CODEC_ID_ADPCM_IMA_WAV ||
           codec_id == AV_CODEC_ID_MP2 || codec_id == AV_CODEC_ID_MP3 ||
           codec_id == AV_CODEC_ID_AAC || codec_id == AV_CODEC_ID_AMR_NB ||
           codec_id == AV_CODEC_ID_AMR_WB;
}

static int pm_ff_mask_value(int value)
{
    if (value <= 0 || value >= 31) return 0;
    return (int)(1UL << (value - 1));
}

static pm_position pm_ff_timestamp(int64_t timestamp, AVRational time_base)
{
    AVRational microseconds;
    if (timestamp == AV_NOPTS_VALUE) return (pm_position)-1;
    microseconds.num = 1;
    microseconds.den = 1000000;
    return (pm_position)av_rescale_q(timestamp, time_base, microseconds);
}

static void pm_ff_fill_base_info(pmedia_ffmpeg *context,
                                 pm_stream_info *info,
                                 pm_capabilities *capabilities)
{
    int i;
    AVStream *stream;
    AVCodecParameters *parameters;
    pm_position duration;
    AVRational microseconds;
    AVRational output_microseconds;

    memset(info, 0, sizeof(*info));
    memset(capabilities, 0, sizeof(*capabilities));
    info->size = sizeof(*info);
    capabilities->size = sizeof(*capabilities);
    capabilities->abi_version = PMEDIA_ABI_VERSION;
    capabilities->max_video_width = context->max_video_width;
    capabilities->max_video_height = context->max_video_height;
    info->file_size = context->streaming_io ? context->stream_size : (pm_position)context->input_bytes;
    info->container = pm_ff_container(context->format->iformat == NULL ?
                                      NULL : context->format->iformat->name);
    for (i = 0; i < (int)context->format->nb_streams; i++) {
        stream = context->format->streams[i];
        parameters = stream->codecpar;
        if (parameters->codec_type == AVMEDIA_TYPE_VIDEO &&
            !info->has_video) {
            info->has_video = 1;
            info->video_codec = pm_ff_codec(parameters->codec_id);
            info->width = parameters->width;
            info->height = parameters->height;
            info->frame_rate_num = stream->avg_frame_rate.num;
            info->frame_rate_den = stream->avg_frame_rate.den;
            if (info->frame_rate_num <= 0 || info->frame_rate_den <= 0) {
                info->frame_rate_num = stream->r_frame_rate.num;
                info->frame_rate_den = stream->r_frame_rate.den;
            }
        } else if (parameters->codec_type == AVMEDIA_TYPE_AUDIO &&
                   !info->has_audio) {
            info->has_audio = 1;
            info->audio_codec = pm_ff_codec(parameters->codec_id);
            info->sample_rate = parameters->sample_rate;
            info->channels = parameters->channels;
            info->bits_per_sample = parameters->bits_per_raw_sample;
            if (info->bits_per_sample <= 0) info->bits_per_sample = 16;
        }
    }
    if (context->format->duration != AV_NOPTS_VALUE) {
        microseconds.num = 1;
        microseconds.den = AV_TIME_BASE;
        output_microseconds.num = 1;
        output_microseconds.den = 1000000;
        duration = (pm_position)av_rescale_q(context->format->duration,
                                             microseconds,
                                             output_microseconds);
        info->duration_us = duration;
    }
    capabilities->soft_audio_available = info->has_audio;
    capabilities->soft_video_available = info->has_video;
    if (info->has_video &&
        (info->width <= 0 || info->height <= 0 ||
         info->width > context->max_video_width ||
         info->height > context->max_video_height)) {
        capabilities->soft_video_available = 0;
    }
    capabilities->container_mask = (unsigned long)
        pm_ff_mask_value(info->container);
    capabilities->codec_mask = (unsigned long)
        (pm_ff_mask_value(info->video_codec) |
         pm_ff_mask_value(info->audio_codec));
}

static int pm_ff_validate_h264(pmedia_ffmpeg *context,
                                const AVCodecParameters *parameters,
                                pm_position *out_duration)
{
    H264ParamSets *sets;
    AVCodecContext *header_codec;
    const SPS *sps;
    pm_position width;
    pm_position height;
    int i;
    int result;
    int is_avc;
    int nal_length;
    int profile;
    int found;

    if (parameters->extradata == NULL || parameters->extradata_size <= 0) {
        return PMEDIA_OK; /* Raw streams remain guarded before frame output. */
    }
    sets = (H264ParamSets *)av_mallocz(sizeof(*sets));
    if (sets == NULL) return PMEDIA_ERROR_MEMORY;
    /* In FFmpeg 3.4 logctx is also dereferenced as AVCodecContext by SPS/PPS
     * parsing; NULL is not a valid logging-only context for this entry. */
    header_codec = avcodec_alloc_context3(NULL);
    if (header_codec == NULL) {
        av_free(sets);
        return PMEDIA_ERROR_MEMORY;
    }
    result = avcodec_parameters_to_context(header_codec, parameters);
    if (result < 0) {
        avcodec_free_context(&header_codec);
        av_free(sets);
        return PMEDIA_ERROR_MEMORY;
    }
    is_avc = 0;
    nal_length = 0;
    found = 0;
    result = ff_h264_decode_extradata(parameters->extradata,
                                       parameters->extradata_size, sets,
                                       &is_avc, &nal_length, AV_EF_EXPLODE,
                                       header_codec);
    if (result < 0) {
        result = PMEDIA_ERROR_FORMAT;
    } else {
        result = PMEDIA_OK;
        for (i = 0; i < MAX_SPS_COUNT; i++) {
            if (sets->sps_list[i] == NULL) continue;
            sps = (const SPS *)sets->sps_list[i]->data;
            found = 1;
            profile = ff_h264_get_profile(sps);
            if (!sps->frame_mbs_only_flag || sps->chroma_format_idc != 1 ||
                sps->bit_depth_luma != 8 || sps->bit_depth_chroma != 8 ||
                (profile != FF_PROFILE_H264_BASELINE &&
                 profile != FF_PROFILE_H264_CONSTRAINED_BASELINE &&
                 profile != FF_PROFILE_H264_MAIN)) {
                result = PMEDIA_ERROR_UNSUPPORTED;
                break;
            }
            width = (pm_position)sps->mb_width * 16 - sps->crop_left - sps->crop_right;
            height = (pm_position)sps->mb_height * 16 - sps->crop_top - sps->crop_bottom;
            if (width <= 0 || height <= 0 || width > context->max_video_width ||
                height > context->max_video_height) {
                result = PMEDIA_ERROR_LIMIT;
                break;
            }
            if (out_duration != NULL) {
                *out_duration = 0;
                if (sps->timing_info_present_flag && sps->num_units_in_tick > 0 &&
                    sps->time_scale > 0)
                    *out_duration = av_rescale((int64_t)sps->num_units_in_tick * 2,
                                               1000000, sps->time_scale);
            }
        }
        if (out_duration != NULL && !found) result = PMEDIA_ERROR_FORMAT;
    }
    ff_h264_ps_uninit(sets);
    avcodec_free_context(&header_codec);
    av_free(sets);
    return result;
}

static int pm_ff_validate_mp4_config(pmedia_ffmpeg *context, AVCodecContext *codec, const AVPacket *packet)
{
    AVCodecParameters parameters;
    const unsigned char *config;
    pm_position duration;
    int bytes;
    int result;

    if (codec->codec_id != AV_CODEC_ID_H264 ||
        pm_ff_container(context->format->iformat->name) != PMEDIA_CONTAINER_MP4) return PMEDIA_OK;
    config = av_packet_get_side_data(packet, AV_PKT_DATA_NEW_EXTRADATA, &bytes);
    if (config == NULL) return PMEDIA_OK;
    if (bytes < 7 || config[0] != 1) return PMEDIA_ERROR_FORMAT;
    memset(&parameters, 0, sizeof(parameters));
    parameters.codec_id = AV_CODEC_ID_H264;
    parameters.extradata = (unsigned char *)config;
    parameters.extradata_size = bytes;
    /* Validate the new avcC before the pinned decoder updates its parameter
     * sets. Do not freeze valid video changes or trust lagging frame flags. */
    result = pm_ff_validate_h264(context, &parameters, &duration);
    if (result != PMEDIA_OK) return result;
    context->mp4_nal_length = (config[4] & 3) + 1;
    return PMEDIA_OK;
}

static int pm_ff_validate_mp4_sps(pmedia_ffmpeg *context, AVCodecContext *codec, const AVPacket *packet)
{
    AVCodecParameters parameters;
    unsigned char *padded;
    uint32_t bytes;
    int length_bytes;
    int offset;
    int i;
    int result;

    if (codec->codec_id != AV_CODEC_ID_H264 ||
        pm_ff_container(context->format->iformat->name) != PMEDIA_CONTAINER_MP4 ||
        codec->extradata_size < 5 || codec->extradata == NULL || codec->extradata[0] != 1) return PMEDIA_OK;
    if (packet->flags & AV_PKT_FLAG_CORRUPT) {
        context->clock_error = "MP4 H.264 sample is truncated or corrupt";
        return PMEDIA_ERROR_FORMAT;
    }
    length_bytes = context->mp4_nal_length;
    if (!length_bytes) length_bytes = (codec->extradata[4] & 3) + 1;
    if (packet->data == NULL || packet->size < length_bytes) {
        context->clock_error = "MP4 H.264 NAL length framing is invalid";
        return PMEDIA_ERROR_FORMAT;
    }
    offset = 0;
    while (offset < packet->size) {
        if (packet->size - offset < length_bytes) {
            context->clock_error = "MP4 H.264 NAL length framing is invalid";
            return PMEDIA_ERROR_FORMAT;
        }
        bytes = 0;
        for (i = 0; i < length_bytes; i++) bytes = (bytes << 8) | packet->data[offset++];
        if (bytes == 0 || bytes > (uint32_t)(packet->size - offset)) {
            context->clock_error = "MP4 H.264 NAL length framing is invalid";
            return PMEDIA_ERROR_FORMAT;
        }
        if ((packet->data[offset] & 31) == 7) {
            if (bytes > INT_MAX - 3 - AV_INPUT_BUFFER_PADDING_SIZE) {
                context->clock_error = "MP4 in-band H.264 SPS validation failed";
                return PMEDIA_ERROR_LIMIT;
            }
            padded = (unsigned char *)av_mallocz((int)bytes + 3 + AV_INPUT_BUFFER_PADDING_SIZE);
            if (padded == NULL) {
                context->clock_error = "MP4 in-band H.264 SPS validation failed";
                return PMEDIA_ERROR_MEMORY;
            }
            padded[2] = 1;
            memcpy(padded + 3, packet->data + offset, (size_t)bytes);
            memset(&parameters, 0, sizeof(parameters));
            parameters.codec_id = AV_CODEC_ID_H264;
            parameters.extradata = padded;
            parameters.extradata_size = (int)bytes + 3;
            /* Reuse the pinned SPS parser/subset guard. Frame flags alone can
             * miss the first interlaced picture after a parameter change. */
            result = pm_ff_validate_h264(context, &parameters, NULL);
            av_free(padded);
            if (result != PMEDIA_OK) {
                context->clock_error = "MP4 in-band H.264 SPS validation failed";
                return result;
            }
        }
        offset += (int)bytes;
    }
    return PMEDIA_OK;
}

static int pm_ff_validate_raw_pps(const unsigned char *sps, int sps_bytes,
                                  const unsigned char *pps, int pps_bytes, int *out_id)
{
    H264ParamSets *sets;
    H2645Packet packet;
    H2645NAL *nal;
    AVCodecContext *codec;
    unsigned char *data;
    int i;
    int result;
    int decoded;
    int found;

    /* Keep the fixed upstream RBSP/Golomb parser; check consumption as well as
     * its return value because the 3.4 PPS parser can read padded bits. */
    if (pps_bytes > 4096) return PMEDIA_ERROR_LIMIT;
    if (sps == NULL || pps_bytes < 2) return PMEDIA_ERROR_FORMAT;
    sets = (H264ParamSets *)av_mallocz(sizeof(*sets));
    codec = avcodec_alloc_context3(NULL);
    data = (unsigned char *)av_mallocz(sps_bytes + pps_bytes + 6 + AV_INPUT_BUFFER_PADDING_SIZE);
    memset(&packet, 0, sizeof(packet));
    result = PMEDIA_ERROR_MEMORY;
    if (sets == NULL || codec == NULL || data == NULL) goto done;
    data[2] = 1;
    memcpy(data + 3, sps, sps_bytes);
    data[sps_bytes + 5] = 1;
    memcpy(data + sps_bytes + 6, pps, pps_bytes);
    decoded = ff_h2645_packet_split(&packet, data, sps_bytes + pps_bytes + 6,
                                    codec, 0, 0, AV_CODEC_ID_H264, 1);
    result = decoded == AVERROR(ENOMEM) ? PMEDIA_ERROR_MEMORY : PMEDIA_ERROR_FORMAT;
    if (decoded < 0) goto done;
    found = 0;
    for (i = 0; i < packet.nb_nals; i++) {
        nal = &packet.nals[i];
        if (nal->type == 7)
            decoded = ff_h264_decode_seq_parameter_set(&nal->gb, codec, sets, 0);
        else if (nal->type == 8) {
            decoded = ff_h264_decode_picture_parameter_set(&nal->gb, codec, sets, nal->size_bits);
            found = 1;
        } else goto done;
        if (decoded < 0 || get_bits_left(&nal->gb) < 0) {
            result = decoded == AVERROR(ENOMEM) ? PMEDIA_ERROR_MEMORY : PMEDIA_ERROR_FORMAT;
            goto done;
        }
    }
    if (found) {
        for (i = 0; i < MAX_PPS_COUNT; i++) {
            if (sets->pps_list[i] != NULL) {
                *out_id = i;
                result = PMEDIA_OK;
                break;
            }
        }
    }
done:
    ff_h2645_packet_uninit(&packet);
    if (sets != NULL) ff_h264_ps_uninit(sets);
    av_free(sets);
    avcodec_free_context(&codec);
    av_free(data);
    return result;
}

static int pm_ff_validate_raw_slice(const unsigned char *data, int bytes, int pps_id)
{
    H2645NAL nal;
    unsigned char prefix[64 + AV_INPUT_BUFFER_PADDING_SIZE];
    unsigned int slice_type;
    unsigned int reference;
    int result;

    /* Only the first three ue fields are needed for parameter-set identity.
     * Copy a bounded escaped prefix and use upstream RBSP/Golomb primitives;
     * do not parse macroblocks or allocate another full compressed frame. */
    if (pps_id < 0 || bytes < 2 || (data[0] & 128)) return PMEDIA_ERROR_FORMAT;
    if (bytes > 64) bytes = 64;
    memset(prefix, 0, sizeof(prefix));
    memcpy(prefix, data, bytes);
    memset(&nal, 0, sizeof(nal));
    result = ff_h2645_extract_rbsp(prefix, bytes, &nal, 1);
    if (result < 0) {
        av_free(nal.rbsp_buffer);
        return result == AVERROR(ENOMEM) ? PMEDIA_ERROR_MEMORY : PMEDIA_ERROR_FORMAT;
    }
    result = init_get_bits(&nal.gb, nal.data, nal.size * 8);
    if (result >= 0) {
        skip_bits(&nal.gb, 8);
        get_ue_golomb_long(&nal.gb); /* first_mb_in_slice */
        slice_type = get_ue_golomb_long(&nal.gb);
        reference = get_ue_golomb_long(&nal.gb);
        result = get_bits_left(&nal.gb) < 0 || slice_type > 9 || reference != (unsigned int)pps_id ?
            PMEDIA_ERROR_FORMAT : PMEDIA_OK;
    } else result = PMEDIA_ERROR_FORMAT;
    av_free(nal.rbsp_buffer);
    return result;
}

static int pm_ff_validate_raw_h264(pmedia_ffmpeg *context)
{
    AVCodecParameters parameters;
    const unsigned char *first;
    const unsigned char *first_pps;
    unsigned char *padded;
    int first_bytes;
    int first_pps_bytes;
    int start;
    int end;
    int bytes;
    int result;
    int pps_id;
    int next_id;
    pm_position duration;

    /* Inspect the owned bounded input before stream-info decoding. A raw stream
     * has no container timeline and no per-output-frame SPS snapshot. Reject
     * different SPS NALs even if individually supported; identical repeats are
     * safe. This prevents stale framerate and delayed-frame metadata on changes. */
    first = NULL;
    first_bytes = 0;
    first_pps = NULL;
    first_pps_bytes = 0;
    pps_id = -1;
    for (start = 0; start + 3 < context->input_bytes; start++) {
        if (context->input[start] != 0 || context->input[start + 1] != 0 ||
            context->input[start + 2] != 1) continue;
        start += 3;
        end = start;
        while (end + 3 <= context->input_bytes) {
            if (context->input[end] == 0 && context->input[end + 1] == 0 &&
                context->input[end + 2] == 1) break;
            end++;
        }
        if (end + 3 > context->input_bytes) end = context->input_bytes;
        while (end > start && context->input[end - 1] == 0) end--;
        bytes = end - start;
        if (bytes > 0 && (context->input[start] & 31) == 7) {
            if (first != NULL && bytes == first_bytes &&
                memcmp(first, context->input + start, bytes) == 0) continue;
            if (bytes > 4096) return PMEDIA_ERROR_LIMIT;
            padded = (unsigned char *)av_mallocz(bytes + 3 + AV_INPUT_BUFFER_PADDING_SIZE);
            if (padded == NULL) return PMEDIA_ERROR_MEMORY;
            padded[2] = 1;
            memcpy(padded + 3, context->input + start, bytes);
            memset(&parameters, 0, sizeof(parameters));
            parameters.codec_id = AV_CODEC_ID_H264;
            parameters.extradata = padded;
            parameters.extradata_size = bytes + 3;
            duration = 0;
            result = pm_ff_validate_h264(context, &parameters, &duration);
            av_free(padded);
            if (result != PMEDIA_OK) return result;
            if (first != NULL) return PMEDIA_ERROR_UNSUPPORTED;
            first = context->input + start;
            first_bytes = bytes;
            context->raw_h264_duration_us = duration;
        } else if (bytes > 0 && (context->input[start] & 31) == 8) {
            if (first_pps != NULL && bytes == first_pps_bytes &&
                memcmp(first_pps, context->input + start, bytes) == 0) continue;
            result = pm_ff_validate_raw_pps(first, first_bytes, context->input + start, bytes, &next_id);
            if (result != PMEDIA_OK) return result;
            if (first_pps != NULL) return PMEDIA_ERROR_UNSUPPORTED;
            first_pps = context->input + start;
            first_pps_bytes = bytes;
            pps_id = next_id;
        } else if (bytes > 0 && ((context->input[start] & 31) == 1 ||
                                (context->input[start] & 31) == 5)) {
            result = pm_ff_validate_raw_slice(context->input + start, bytes, pps_id);
            if (result != PMEDIA_OK) return result;
        }
    }
    return first != NULL && first_pps != NULL ? PMEDIA_OK : PMEDIA_ERROR_FORMAT;
}

static int pm_ff_vol_read(GetBitContext *bits, int count)
{
    if (get_bits_left(bits) < count) return -1;
    return (int)get_bits(bits, count);
}

static int pm_ff_validate_vol(pmedia_ffmpeg *context,
                             const unsigned char *data, int bytes)
{
    GetBitContext bits;
    int value;
    int version;
    int resolution;
    int increment_bits;
    int width;
    int height;

    /* Only the bounded VOL prefix through the interlace bit is inspected.
     * Field order matches FFmpeg 3.4.14 decode_vol_header; entropy decoding,
     * frame state and all subsequent coding tools remain in FFmpeg. */
    if (init_get_bits(&bits, data, bytes * 8) < 0 ||
        pm_ff_vol_read(&bits, 9) < 0 || (value = pm_ff_vol_read(&bits, 1)) < 0)
        return PMEDIA_ERROR_FORMAT;
    version = 1;
    if (value) {
        version = pm_ff_vol_read(&bits, 4);
        if (version <= 0 || pm_ff_vol_read(&bits, 3) < 0) return PMEDIA_ERROR_FORMAT;
    }
    value = pm_ff_vol_read(&bits, 4);
    if (value < 0) return PMEDIA_ERROR_FORMAT;
    if (value == 15 && pm_ff_vol_read(&bits, 16) < 0) return PMEDIA_ERROR_FORMAT;
    value = pm_ff_vol_read(&bits, 1);
    if (value < 0) return PMEDIA_ERROR_FORMAT;
    if (value) {
        value = pm_ff_vol_read(&bits, 2);
        if (value < 0) return PMEDIA_ERROR_FORMAT;
        if (value != 1) return PMEDIA_ERROR_UNSUPPORTED;
        if (pm_ff_vol_read(&bits, 1) < 0 || (value = pm_ff_vol_read(&bits, 1)) < 0)
            return PMEDIA_ERROR_FORMAT;
        if (value && (pm_ff_vol_read(&bits, 15) < 0 || pm_ff_vol_read(&bits, 1) != 1 ||
            pm_ff_vol_read(&bits, 15) < 0 || pm_ff_vol_read(&bits, 1) != 1 ||
            pm_ff_vol_read(&bits, 15) < 0 || pm_ff_vol_read(&bits, 1) != 1 ||
            pm_ff_vol_read(&bits, 14) < 0 || pm_ff_vol_read(&bits, 1) != 1 ||
            pm_ff_vol_read(&bits, 15) < 0 || pm_ff_vol_read(&bits, 1) != 1))
            return PMEDIA_ERROR_FORMAT;
    }
    value = pm_ff_vol_read(&bits, 2);
    if (value < 0) return PMEDIA_ERROR_FORMAT;
    if (value != 0) return PMEDIA_ERROR_UNSUPPORTED;
    if (pm_ff_vol_read(&bits, 1) != 1) return PMEDIA_ERROR_FORMAT;
    resolution = pm_ff_vol_read(&bits, 16);
    if (resolution <= 0 || pm_ff_vol_read(&bits, 1) != 1 ||
        (value = pm_ff_vol_read(&bits, 1)) < 0) return PMEDIA_ERROR_FORMAT;
    increment_bits = 1;
    if (value) {
        value = resolution - 1;
        while (value > 1) { increment_bits++; value >>= 1; }
        if (pm_ff_vol_read(&bits, increment_bits) < 0) return PMEDIA_ERROR_FORMAT;
    }
    if (pm_ff_vol_read(&bits, 1) != 1) return PMEDIA_ERROR_FORMAT;
    width = pm_ff_vol_read(&bits, 13);
    if (width <= 0 || pm_ff_vol_read(&bits, 1) != 1) return PMEDIA_ERROR_FORMAT;
    height = pm_ff_vol_read(&bits, 13);
    if (height <= 0 || pm_ff_vol_read(&bits, 1) != 1) return PMEDIA_ERROR_FORMAT;
    value = pm_ff_vol_read(&bits, 1);
    if (value < 0) return PMEDIA_ERROR_FORMAT;
    if (width > context->max_video_width || height > context->max_video_height)
        return PMEDIA_ERROR_LIMIT;
    return value ? PMEDIA_ERROR_UNSUPPORTED : PMEDIA_OK;
}

static int pm_ff_validate_mpeg4(pmedia_ffmpeg *context,
                               AVCodecParameters *parameters)
{
    const unsigned char *data;
    int bytes;
    int i;
    int end;
    int result;

    /* AV_FIELD_UNKNOWN is not proof that MPEG4 VOL declares progressive video.
     * Inspect every extradata VOL, without consuming packets or callbacks.
     * In-band headers without extradata still have the actual-frame guard. */
    bytes = parameters->extradata_size;
    data = parameters->extradata;
    if (bytes <= 0) return PMEDIA_OK;
    if (data == NULL ||
        (!context->streaming_io && bytes > context->input_bytes) ||
        (context->streaming_io && bytes > 65536)) return PMEDIA_ERROR_FORMAT;
    result = PMEDIA_OK;
    for (i = 0; i + 4 <= bytes; i++) {
        if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1 ||
            data[i + 3] < 0x20 || data[i + 3] > 0x2f) continue;
        end = i + 4;
        while (end + 3 <= bytes) {
            if (data[end] == 0 && data[end + 1] == 0 && data[end + 2] == 1) break;
            end++;
        }
        if (end + 3 > bytes) end = bytes;
        result = pm_ff_validate_vol(context, data + i + 4, end - i - 4);
        if (result != PMEDIA_OK) break;
        i = end - 1;
    }
    return result;
}

static int pm_ff_validate_streams(pmedia_ffmpeg *context,
                                  char *error_text,
                                  int error_text_bytes)
{
    int i;
    AVStream *stream;
    AVCodecParameters *parameters;

    context->video_stream = -1;
    context->audio_stream = -1;
    for (i = 0; i < (int)context->format->nb_streams; i++) {
        stream = context->format->streams[i];
        parameters = stream->codecpar;
        if (parameters->codec_type == AVMEDIA_TYPE_VIDEO &&
            context->video_stream < 0) {
            if (!pm_ff_is_video_supported(parameters->codec_id)) {
                pm_ff_error(error_text, error_text_bytes,
                            "FFmpeg video codec is outside the ARMV4I subset");
                return PMEDIA_ERROR_UNSUPPORTED;
            }
            if (parameters->width <= 0 || parameters->height <= 0 ||
                parameters->width > context->max_video_width ||
                parameters->height > context->max_video_height) {
                pm_ff_error(error_text, error_text_bytes,
                            "software video exceeds the 640x480 limit");
                return PMEDIA_ERROR_LIMIT;
            }
            if (parameters->codec_id == AV_CODEC_ID_H264 &&
                parameters->profile != FF_PROFILE_UNKNOWN &&
                parameters->profile != FF_PROFILE_H264_BASELINE &&
                parameters->profile != FF_PROFILE_H264_CONSTRAINED_BASELINE &&
                parameters->profile != FF_PROFILE_H264_MAIN) {
                pm_ff_error(error_text, error_text_bytes,
                            "H.264 profile is outside the ARMV4I subset");
                return PMEDIA_ERROR_UNSUPPORTED;
            }
            if (parameters->codec_id == AV_CODEC_ID_H264) {
                int header_result;
                header_result = pm_ff_validate_h264(context, parameters, NULL);
                if (header_result != PMEDIA_OK) {
                    pm_ff_error(error_text, error_text_bytes,
                                "H.264 sequence parameters exceed the software subset");
                    return header_result;
                }
            }
            if (parameters->codec_id == AV_CODEC_ID_MPEG4) {
                int header_result;
                header_result = pm_ff_validate_mpeg4(context, parameters);
                if (header_result != PMEDIA_OK) {
                    pm_ff_error(error_text, error_text_bytes,
                                "MPEG-4 VOL exceeds the progressive VGA subset");
                    return header_result;
                }
            }
            if ((parameters->format != AV_PIX_FMT_NONE &&
                 parameters->format != AV_PIX_FMT_YUV420P &&
                 parameters->format != AV_PIX_FMT_YUVJ420P) ||
                (parameters->field_order != AV_FIELD_UNKNOWN &&
                 parameters->field_order != AV_FIELD_PROGRESSIVE)) {
                pm_ff_error(error_text, error_text_bytes,
                            "software video requires progressive 8-bit 4:2:0");
                return PMEDIA_ERROR_UNSUPPORTED;
            }
            context->video_stream = i;
        } else if (parameters->codec_type == AVMEDIA_TYPE_AUDIO &&
                   context->audio_stream < 0) {
            if (!pm_ff_is_audio_supported(parameters->codec_id)) {
                pm_ff_error(error_text, error_text_bytes,
                            "FFmpeg audio codec is outside the ARMV4I subset");
                return PMEDIA_ERROR_UNSUPPORTED;
            }
            if (parameters->channels < 1 ||
                parameters->channels > PMEDIA_FFMPEG_MAX_AUDIO_CHANNELS ||
                parameters->sample_rate <= 0) {
                pm_ff_error(error_text, error_text_bytes,
                            "audio channel layout is outside the ABI subset");
                return PMEDIA_ERROR_UNSUPPORTED;
            }
            if (parameters->codec_id == AV_CODEC_ID_AAC &&
                parameters->profile != FF_PROFILE_UNKNOWN &&
                parameters->profile != FF_PROFILE_AAC_LOW) {
                pm_ff_error(error_text, error_text_bytes,
                            "AAC profile is outside the AAC-LC subset");
                return PMEDIA_ERROR_UNSUPPORTED;
            }
            context->audio_stream = i;
        }
    }
    if (context->video_stream < 0 && context->audio_stream < 0) {
        pm_ff_error(error_text, error_text_bytes, "FFmpeg found no playable stream");
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    return PMEDIA_OK;
}

static int pm_ff_open_decoder(AVFormatContext *format,
                              int stream_index,
                              AVCodecContext **out_codec,
                              char *error_text,
                              int error_text_bytes)
{
    AVStream *stream;
    const AVCodec *decoder;
    AVCodecContext *codec;
    int result;

    if (stream_index < 0) return PMEDIA_OK;
    stream = format->streams[stream_index];
    decoder = avcodec_find_decoder(stream->codecpar->codec_id);
    if (decoder == NULL) {
        pm_ff_error(error_text, error_text_bytes,
                    "FFmpeg decoder is not compiled in");
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    codec = avcodec_alloc_context3(decoder);
    if (codec == NULL) {
        pm_ff_error(error_text, error_text_bytes, "FFmpeg codec allocation failed");
        return PMEDIA_ERROR_MEMORY;
    }
    result = avcodec_parameters_to_context(codec, stream->codecpar);
    if (result < 0) {
        avcodec_free_context(&codec);
        pm_ff_error_code(error_text, error_text_bytes,
                         "FFmpeg codec parameters failed", result);
        return PMEDIA_ERROR_FORMAT;
    }
    codec->thread_count = 1;
    if ((codec->codec_id == AV_CODEC_ID_H264 &&
         (strcmp(format->iformat->name, "h264") == 0 ||
          pm_ff_container(format->iformat->name) == PMEDIA_CONTAINER_MP4)) ||
        (codec->codec_id == AV_CODEC_ID_AAC &&
         pm_ff_container(format->iformat->name) == PMEDIA_CONTAINER_MP4))
        codec->err_recognition = AV_EF_BITSTREAM | AV_EF_BUFFER | AV_EF_EXPLODE;
    result = avcodec_open2(codec, decoder, NULL);
    if (result < 0) {
        avcodec_free_context(&codec);
        pm_ff_error_code(error_text, error_text_bytes,
                         "FFmpeg decoder open failed", result);
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    *out_codec = codec;
    return PMEDIA_OK;
}

static void pm_ff_cleanup(pmedia_ffmpeg *context)
{
    if (context == NULL) return;
    if (context->av_audio != NULL) pm_ff_cleanup(context->av_audio);
    if (context->video_codec != NULL) avcodec_free_context(&context->video_codec);
    if (context->audio_codec != NULL) avcodec_free_context(&context->audio_codec);
    if (context->sync_has_pending_pkt) {
        av_packet_unref(&context->sync_pending_pkt);
        context->sync_has_pending_pkt = 0;
    }
    if (context->sync_video_frame != NULL) av_frame_free(&context->sync_video_frame);
    if (context->frame != NULL) av_frame_free(&context->frame);
    if (context->format != NULL) {
        if (context->opened_format) avformat_close_input(&context->format);
        else avformat_free_context(context->format);
    }
    if (context->io != NULL) {
        /* FFmpeg 3.4 avio_context_free frees only the context.  Probing can
         * replace the original allocation; release the current buffer. */
        av_freep(&context->io->buffer);
        avio_context_free(&context->io);
        context->io_buffer = NULL;
    }
    if (context->io_buffer != NULL) av_free(context->io_buffer);
    if (context->win_buf != NULL) free(context->win_buf);
    if (context->audio_buffer != NULL) free(context->audio_buffer);
    free(context);
}

static int pm_ff_open_internal(const unsigned char *input,
                               int input_bytes,
                               const pm_output_callbacks *output,
                               int max_video_width,
                               int max_video_height,
                               int open_flags,
                               pmedia_ffmpeg **out_context,
                               pm_stream_info *out_info,
                               pm_capabilities *out_capabilities,
                               char *error_text,
                               int error_text_bytes)
{
    pmedia_ffmpeg *context;
    int result;

    if (input == NULL || input_bytes <= 0 || out_context == NULL ||
        out_info == NULL || out_capabilities == NULL) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (max_video_width <= 0) max_video_width = 640;
    if (max_video_height <= 0) max_video_height = 480;
    if (max_video_width > 640) max_video_width = 640;
    if (max_video_height > 480) max_video_height = 480;
    context = (pmedia_ffmpeg *)calloc(1, sizeof(*context));
    if (context == NULL) return PMEDIA_ERROR_MEMORY;
    context->input = input;
    context->input_bytes = input_bytes;
    context->max_video_width = max_video_width;
    context->max_video_height = max_video_height;
    context->open_flags = open_flags;
    context->schedule_video = (open_flags & PMEDIA_OPEN_SCHEDULE_VIDEO) != 0;
    context->video_stream = -1;
    context->audio_stream = -1;
    if (output != NULL) {
        memcpy(&context->output, output, sizeof(*output));
    }
    /* WM6 applications have no stderr console.  Public errors are reported
     * by the DLL; the default stdio logger must not perform host I/O. */
    av_log_set_level(AV_LOG_QUIET);
    av_register_all();
    context->io_buffer = (unsigned char *)av_malloc(PMEDIA_FFMPEG_IO_BYTES);
    if (context->io_buffer == NULL) {
        pm_ff_error(error_text, error_text_bytes, "FFmpeg AVIO allocation failed");
        pm_ff_cleanup(context);
        return PMEDIA_ERROR_MEMORY;
    }
    context->io = avio_alloc_context(context->io_buffer,
                                     PMEDIA_FFMPEG_IO_BYTES,
                                     0,
                                     context,
                                     pm_ff_read,
                                     NULL,
                                     pm_ff_seek);
    if (context->io == NULL) {
        pm_ff_error(error_text, error_text_bytes, "FFmpeg AVIO creation failed");
        pm_ff_cleanup(context);
        return PMEDIA_ERROR_MEMORY;
    }
    context->format = avformat_alloc_context();
    if (context->format == NULL) {
        pm_ff_error(error_text, error_text_bytes, "FFmpeg format allocation failed");
        pm_ff_cleanup(context);
        return PMEDIA_ERROR_MEMORY;
    }
    context->format->pb = context->io;
    context->format->flags |= AVFMT_FLAG_CUSTOM_IO;
    /* Clock mode must not let demux compute_pkt_fields manufacture a zero
     * origin or repair explicit DTS/PTS.  Keep decode-only compatibility;
     * output-level inference may continue only an already known timeline. */
    if (open_flags) context->format->flags |= AVFMT_FLAG_NOFILLIN;
    /* FFmpeg 3.4 otherwise merges packet side data into the payload until
     * the decoder splits it. Mixed mode must inspect changes before send. */
    if (open_flags & PMEDIA_OPEN_SCHEDULE_AV)
        context->format->flags |= AVFMT_FLAG_KEEP_SIDE_DATA;
    result = avformat_open_input(&context->format, NULL, NULL, NULL);
    if (result < 0 || context->format == NULL) {
        pm_ff_error_code(error_text, error_text_bytes,
                         "FFmpeg input format is not recognized", result);
        pm_ff_cleanup(context);
        return PMEDIA_ERROR_FORMAT;
    }
    context->opened_format = 1;
    /* Preserve MOV NEW_EXTRADATA before stream analysis can queue packets.
     * Default mode otherwise hides it in merged payload trailers until send;
     * validating only decoded frames can leak the first interlaced picture. */
    if (pm_ff_container(context->format->iformat->name) == PMEDIA_CONTAINER_MP4)
        context->format->flags |= AVFMT_FLAG_KEEP_SIDE_DATA;
    if (strcmp(context->format->iformat->name, "h264") == 0) {
        result = pm_ff_validate_raw_h264(context);
        if (result != PMEDIA_OK) {
            pm_ff_error(error_text, error_text_bytes,
                        "raw H.264 requires unchanged valid SPS/PPS and defined slice references");
            pm_ff_cleanup(context);
            return result;
        }
    }
    result = avformat_find_stream_info(context->format, NULL);
    if (result < 0) {
        pm_ff_error_code(error_text, error_text_bytes,
                         "FFmpeg stream information failed", result);
        pm_ff_cleanup(context);
        return PMEDIA_ERROR_FORMAT;
    }
    pm_ff_fill_base_info(context, out_info, out_capabilities);
    result = pm_ff_validate_streams(context, error_text, error_text_bytes);
    if (result != PMEDIA_OK) {
        pm_ff_cleanup(context);
        return result;
    }
    result = pm_ff_open_decoder(context->format, context->video_stream,
                                &context->video_codec,
                                error_text, error_text_bytes);
    if (result != PMEDIA_OK) {
        pm_ff_cleanup(context);
        return result;
    }
    result = pm_ff_open_decoder(context->format, context->audio_stream,
                                &context->audio_codec,
                                error_text, error_text_bytes);
    if (result != PMEDIA_OK) {
        pm_ff_cleanup(context);
        return result;
    }
    context->frame = av_frame_alloc();
    if (context->frame == NULL) {
        pm_ff_error(error_text, error_text_bytes, "FFmpeg frame allocation failed");
        pm_ff_cleanup(context);
        return PMEDIA_ERROR_MEMORY;
    }
    out_capabilities->soft_audio_available = context->audio_stream >= 0;
    out_capabilities->soft_video_available = context->video_stream >= 0;
    out_capabilities->requires_seek = 0;
    *out_context = context;
    return PMEDIA_OK;
}

int pmedia_ffmpeg_open(const unsigned char *input,
                       int input_bytes,
                       const pm_output_callbacks *output,
                       int max_video_width,
                       int max_video_height,
                       int open_flags,
                       pmedia_ffmpeg **out_context,
                       pm_stream_info *out_info,
                       pm_capabilities *out_capabilities,
                       char *error_text,
                       int error_text_bytes)
{
    if (out_context != NULL) *out_context = NULL;
    return pm_ff_open_internal(input, input_bytes, output,
                               max_video_width, max_video_height,
                               open_flags,
                               out_context, out_info, out_capabilities,
                               error_text, error_text_bytes);
}

int pmedia_ffmpeg_probe(const unsigned char *input,
                        int input_bytes,
                        pm_stream_info *out_info,
                        pm_capabilities *out_capabilities,
                        char *error_text,
                        int error_text_bytes)
{
    pmedia_ffmpeg *context;
    int result;

    context = NULL;
    result = pm_ff_open_internal(input, input_bytes, NULL, 640, 480, 0,
                                 &context, out_info, out_capabilities,
                                 error_text, error_text_bytes);
    if (context != NULL) pm_ff_cleanup(context);
    return result;
}

static int pm_ff_open_streaming_internal(const pm_source_callbacks *source,
                                         const pm_output_callbacks *output,
                                         int max_video_width,
                                         int max_video_height,
                                         pmedia_ffmpeg **out_context,
                                         pm_stream_info *out_info,
                                         pm_capabilities *out_capabilities,
                                         char *error_text,
                                         int error_text_bytes)
{
    pmedia_ffmpeg *context;
    pm_position pos;
    int result;
    int container;

    if (source == NULL || source->read == NULL || out_context == NULL ||
        out_info == NULL || out_capabilities == NULL) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (max_video_width <= 0) max_video_width = 640;
    if (max_video_height <= 0) max_video_height = 480;
    if (max_video_width > 640) max_video_width = 640;
    if (max_video_height > 480) max_video_height = 480;

    context = (pmedia_ffmpeg *)calloc(1, sizeof(*context));
    if (context == NULL) return PMEDIA_ERROR_MEMORY;
    context->streaming_io = 1;
    memcpy(&context->source, source, sizeof(*source));
    context->stream_size = (pm_position)-1;
    context->stream_min_prefetch = PMEDIA_FFMPEG_STREAM_PREFETCH_INIT;
    context->max_video_width = max_video_width;
    context->max_video_height = max_video_height;
    context->open_flags = PMEDIA_OPEN_STREAMING_IO;
    context->video_stream = -1;
    context->audio_stream = -1;
    if (output != NULL) {
        memcpy(&context->output, output, sizeof(*output));
    }

    if (context->source.seek != NULL) {
        pos = 0;
        result = context->source.seek(context->source.context, 0, PMEDIA_SEEK_SET, &pos);
        if (result != PMEDIA_OK || pos != 0) {
            pm_ff_error(error_text, error_text_bytes,
                        "streaming source cannot be rewound to start");
            pm_ff_cleanup(context);
            return PMEDIA_ERROR_NOT_SEEKABLE;
        }
        context->source_seekable = 1;
        context->source_pos = 0;
    }
    if (context->source.size_callback != NULL) {
        pm_position sz;
        sz = -1;
        if (context->source.size_callback(context->source.context, &sz) == PMEDIA_OK && sz >= 0) {
            context->stream_size = sz;
        }
    } else if (context->source_seekable && context->source.seek != NULL) {
        pm_position end_pos;
        end_pos = 0;
        if (context->source.seek(context->source.context, 0, PMEDIA_SEEK_END, &end_pos) == PMEDIA_OK &&
            end_pos >= 0) {
            pos = 0;
            if (context->source.seek(context->source.context, 0, PMEDIA_SEEK_SET, &pos) != PMEDIA_OK ||
                pos != 0) {
                pm_ff_error(error_text, error_text_bytes, "streaming source rewind failed");
                pm_ff_cleanup(context);
                return PMEDIA_ERROR_NOT_SEEKABLE;
            }
            context->stream_size = end_pos;
            context->source_pos = 0;
        }
    }

    result = pm_ff_stream_grow_win(context, PMEDIA_FFMPEG_STREAM_WIN_DEFAULT);
    if (result != PMEDIA_OK) {
        pm_ff_error(error_text, error_text_bytes, "streaming window allocation failed");
        pm_ff_cleanup(context);
        return result;
    }

    av_log_set_level(AV_LOG_QUIET);
    av_register_all();
    context->io_buffer = (unsigned char *)av_malloc(PMEDIA_FFMPEG_STREAM_IO_BYTES);
    if (context->io_buffer == NULL) {
        pm_ff_error(error_text, error_text_bytes, "FFmpeg streaming AVIO allocation failed");
        pm_ff_cleanup(context);
        return PMEDIA_ERROR_MEMORY;
    }
    context->io = avio_alloc_context(context->io_buffer,
                                     PMEDIA_FFMPEG_STREAM_IO_BYTES,
                                     0,
                                     context,
                                     pm_ff_stream_read,
                                     NULL,
                                     pm_ff_stream_seek);
    if (context->io == NULL) {
        pm_ff_error(error_text, error_text_bytes, "FFmpeg streaming AVIO creation failed");
        pm_ff_cleanup(context);
        return PMEDIA_ERROR_MEMORY;
    }
    if (!context->source_seekable) {
        context->io->seekable = 0;
    }
    context->format = avformat_alloc_context();
    if (context->format == NULL) {
        pm_ff_error(error_text, error_text_bytes, "FFmpeg format allocation failed");
        pm_ff_cleanup(context);
        return PMEDIA_ERROR_MEMORY;
    }
    context->format->pb = context->io;
    context->format->flags |= AVFMT_FLAG_CUSTOM_IO;
    /* Cap probe/analyze sizes to keep open fast and bounded on large files. */
    context->format->probesize = 262144;
    context->format->max_analyze_duration = 2000000;

    result = avformat_open_input(&context->format, NULL, NULL, NULL);
    if (result < 0 || context->format == NULL || context->stream_would_block) {
        if (context->stream_would_block) {
            if (context->format != NULL) context->opened_format = 1;
            pm_ff_error(error_text, error_text_bytes, "streaming source would block during open");
            pm_ff_cleanup(context);
            return PMEDIA_WOULD_BLOCK;
        }
        if (context->stream_io_error != 0) {
            int io_err;
            io_err = context->stream_io_error;
            pm_ff_error(error_text, error_text_bytes, "streaming source I/O error during open");
            pm_ff_cleanup(context);
            return io_err;
        }
        pm_ff_error_code(error_text, error_text_bytes,
                         "FFmpeg streaming input format is not recognized", result);
        pm_ff_cleanup(context);
        return PMEDIA_ERROR_FORMAT;
    }
    context->opened_format = 1;
    container = pm_ff_container(context->format->iformat->name);
    if (container == PMEDIA_CONTAINER_MP4) {
        context->format->flags |= AVFMT_FLAG_KEEP_SIDE_DATA;
    }
    result = avformat_find_stream_info(context->format, NULL);
    if (result < 0 || context->stream_would_block) {
        if (context->stream_would_block) {
            pm_ff_error(error_text, error_text_bytes, "streaming source would block during analysis");
            pm_ff_cleanup(context);
            return PMEDIA_WOULD_BLOCK;
        }
        if (context->stream_io_error != 0) {
            int io_err;
            io_err = context->stream_io_error;
            pm_ff_error(error_text, error_text_bytes, "streaming source I/O error during analysis");
            pm_ff_cleanup(context);
            return io_err;
        }
        pm_ff_error_code(error_text, error_text_bytes,
                         "FFmpeg streaming stream information failed", result);
        pm_ff_cleanup(context);
        return PMEDIA_ERROR_FORMAT;
    }
    pm_ff_fill_base_info(context, out_info, out_capabilities);
    result = pm_ff_validate_streams(context, error_text, error_text_bytes);
    if (result != PMEDIA_OK) {
        pm_ff_cleanup(context);
        return result;
    }
    result = pm_ff_open_decoder(context->format, context->video_stream,
                                &context->video_codec,
                                error_text, error_text_bytes);
    if (result != PMEDIA_OK) {
        pm_ff_cleanup(context);
        return result;
    }
    result = pm_ff_open_decoder(context->format, context->audio_stream,
                                &context->audio_codec,
                                error_text, error_text_bytes);
    if (result != PMEDIA_OK) {
        pm_ff_cleanup(context);
        return result;
    }
    context->frame = av_frame_alloc();
    if (context->frame == NULL) {
        pm_ff_error(error_text, error_text_bytes, "FFmpeg frame allocation failed");
        pm_ff_cleanup(context);
        return PMEDIA_ERROR_MEMORY;
    }
    out_capabilities->soft_audio_available = context->audio_stream >= 0;
    out_capabilities->soft_video_available = context->video_stream >= 0;
    out_capabilities->requires_seek = (container == PMEDIA_CONTAINER_MP4 ||
                                       container == PMEDIA_CONTAINER_AVI) ? 1 : 0;
    *out_context = context;
    return PMEDIA_OK;
}

int pmedia_ffmpeg_open_streaming(const pm_source_callbacks *source,
                                 const pm_output_callbacks *output,
                                 int max_video_width,
                                 int max_video_height,
                                 pmedia_ffmpeg **out_context,
                                 pm_stream_info *out_info,
                                 pm_capabilities *out_capabilities,
                                 char *error_text,
                                 int error_text_bytes)
{
    if (out_context != NULL) *out_context = NULL;
    return pm_ff_open_streaming_internal(source, output,
                                         max_video_width, max_video_height,
                                         out_context, out_info, out_capabilities,
                                         error_text, error_text_bytes);
}

int pmedia_ffmpeg_probe_streaming(const pm_source_callbacks *source,
                                  pm_stream_info *out_info,
                                  pm_capabilities *out_capabilities,
                                  char *error_text,
                                  int error_text_bytes)
{
    pmedia_ffmpeg *context;
    int result;

    context = NULL;
    result = pm_ff_open_streaming_internal(source, NULL, 640, 480,
                                           &context, out_info, out_capabilities,
                                           error_text, error_text_bytes);
    if (context != NULL) pm_ff_cleanup(context);
    return result;
}

void pmedia_ffmpeg_close(pmedia_ffmpeg *context)
{
    pm_ff_cleanup(context);
}

int pmedia_ffmpeg_schedule_video(pmedia_ffmpeg *context)
{
    int container;
    if (context == NULL) return PMEDIA_ERROR_ARGUMENT;
    container = pm_ff_container(context->format->iformat->name);
    if (context->format->nb_streams != 1 || context->video_codec == NULL ||
        context->audio_codec != NULL || context->output.video == NULL ||
        (container != PMEDIA_CONTAINER_MP4 && container != PMEDIA_CONTAINER_AVI &&
         container != PMEDIA_CONTAINER_FLV)) return PMEDIA_ERROR_UNSUPPORTED;
    context->schedule_video = 1;
    return PMEDIA_OK;
}

int pmedia_ffmpeg_schedule_audio(pmedia_ffmpeg *context)
{
    const char *name;
    if (context == NULL) return PMEDIA_ERROR_ARGUMENT;
    name = context->format->iformat->name;
    if (context->format->nb_streams != 1 || context->video_codec != NULL ||
        context->audio_codec == NULL || context->output.audio == NULL ||
        !((strcmp(name, "aac") == 0 && context->audio_codec->codec_id == AV_CODEC_ID_AAC) ||
          (strcmp(name, "mp3") == 0 && context->audio_codec->codec_id == AV_CODEC_ID_MP3)))
        return PMEDIA_ERROR_UNSUPPORTED;
    context->schedule_audio = 1;
    return PMEDIA_OK;
}

static int pm_ff_capture_mixed_audio(void *opaque, const pm_audio_block *block)
{
    pmedia_ffmpeg *context;
    context = (pmedia_ffmpeg *)opaque;
    if (context->audio_pending) return PMEDIA_ERROR_STATE;
    context->pending_audio = *block;
    context->audio_pending = 1;
    return PMEDIA_OK;
}

int pmedia_ffmpeg_schedule_av(pmedia_ffmpeg *context)
{
    pmedia_ffmpeg *audio;
    pm_stream_info info;
    pm_capabilities capabilities;
    pm_output_callbacks output;
    int result;

    if (context == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (context->format->nb_streams != 2 ||
        pm_ff_container(context->format->iformat->name) != PMEDIA_CONTAINER_MP4 ||
        context->video_codec == NULL || context->audio_codec == NULL ||
        context->video_codec->codec_id != AV_CODEC_ID_H264 ||
        context->audio_codec->codec_id != AV_CODEC_ID_AAC ||
        context->output.video == NULL || context->output.audio == NULL ||
        context->av_audio != NULL) return PMEDIA_ERROR_UNSUPPORTED;
    memset(&output, 0, sizeof(output));
    output.size = sizeof(output);
    output.context = context;
    output.audio = pm_ff_capture_mixed_audio;
    memset(&info, 0, sizeof(info));
    memset(&capabilities, 0, sizeof(capabilities));
    audio = NULL;
    /* Independent read cursors share immutable owned input. No interleave
     * packet queue or duplicate source cache is needed. Commit only after
     * both cursors/decoders have been prepared successfully. */
    result = pm_ff_open_internal(context->input, context->input_bytes, &output,
                                 context->max_video_width, context->max_video_height,
                                 PMEDIA_OPEN_SCHEDULE_AV, &audio, &info,
                                 &capabilities, NULL, 0);
    if (result != PMEDIA_OK) return result;
    avcodec_free_context(&context->audio_codec);
    if (context->audio_stream >= 0)
        context->format->streams[context->audio_stream]->discard = AVDISCARD_ALL;
    context->audio_stream = -1;
    context->audio_drained = 1;
    avcodec_free_context(&audio->video_codec);
    if (audio->video_stream >= 0)
        audio->format->streams[audio->video_stream]->discard = AVDISCARD_ALL;
    audio->video_stream = -1;
    audio->video_drained = 1;
    audio->mixed_audio = 1;
    context->av_audio = audio;
    context->schedule_av = 1;
    return PMEDIA_OK;
}

int pmedia_ffmpeg_enable_sync_av(pmedia_ffmpeg *context,
                                 pmedia_ffmpeg_master_clock_fn clock_fn,
                                 void *clock_opaque)
{
    if (context == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (context->sync_video_frame == NULL) {
        context->sync_video_frame = av_frame_alloc();
        if (context->sync_video_frame == NULL) return PMEDIA_ERROR_MEMORY;
    }
    context->sync_av = 1;
    context->sync_clock_fn = clock_fn;
    context->sync_clock_opaque = clock_opaque;
    context->sync_video_pending = 0;
    context->sync_audio_pending = 0;
    context->sync_has_pending_pkt = 0;
    context->sync_clock_anchored = 0;
    context->sync_clock_anchor_us = 0;
    context->sync_pts_anchor_us = 0;
    context->sync_skip_nonref = 0;
    context->sync_v_in_flight = 0;
    memset(&context->sync_stats, 0, sizeof(context->sync_stats));
    context->sync_stats.size = sizeof(context->sync_stats);
    context->sync_stats.last_video_pts_us = (pm_position)-1;
    return PMEDIA_OK;
}

int pmedia_ffmpeg_get_sync_stats(const pmedia_ffmpeg *context,
                                 pm_sync_stats *out_stats)
{
    if (context == NULL || out_stats == NULL ||
        out_stats->size < sizeof(*out_stats)) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (!context->sync_av) return PMEDIA_ERROR_UNSUPPORTED;
    memcpy(out_stats, &context->sync_stats, sizeof(*out_stats));
    out_stats->size = sizeof(*out_stats);
    return PMEDIA_OK;
}

static int pm_ff_clip_sample(int sample)
{
    if (sample < -32768) return -32768;
    if (sample > 32767) return 32767;
    return sample;
}

static int pm_ff_float_sample(float value)
{
    if (value <= -1.0f) return -32768;
    if (value >= 1.0f) return 32767;
    return pm_ff_clip_sample((int)(value * 32767.0f));
}

static int pm_ff_convert_audio(pmedia_ffmpeg *context, int *out_bytes)
{
    enum AVSampleFormat format;
    int samples;
    int channels;
    int i;
    int sample;
    int bytes;
    const unsigned char *packed;
    const unsigned char *plane;
    short *destination;
    float *float_plane;
    int32_t *long_plane;

    format = (enum AVSampleFormat)context->frame->format;
    samples = context->frame->nb_samples;
    channels = context->frame->channels;
    if (channels < 1 || channels > PMEDIA_FFMPEG_MAX_AUDIO_CHANNELS ||
        samples < 1 || samples > PMEDIA_FFMPEG_MAX_AUDIO_SAMPLES) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    bytes = samples * channels * (int)sizeof(short);
    if (bytes > context->audio_buffer_bytes) {
        unsigned char *grown;
        grown = (unsigned char *)realloc(context->audio_buffer, (size_t)bytes);
        if (grown == NULL) return PMEDIA_ERROR_MEMORY;
        context->audio_buffer = grown;
        context->audio_buffer_bytes = bytes;
    }
    destination = (short *)context->audio_buffer;
    switch (format) {
    case AV_SAMPLE_FMT_S16:
        memcpy(destination, context->frame->data[0], (size_t)bytes);
        break;
    case AV_SAMPLE_FMT_S16P:
        if (channels == 1) {
            memcpy(destination, context->frame->extended_data[0], (size_t)bytes);
        } else {
            const short *p0 = (const short *)context->frame->extended_data[0];
            const short *p1 = (const short *)context->frame->extended_data[1];
            for (i = 0; i < samples; i++) {
                destination[i * 2] = p0[i];
                destination[i * 2 + 1] = p1[i];
            }
        }
        break;
    case AV_SAMPLE_FMT_FLT:
        float_plane = (float *)context->frame->data[0];
        for (i = 0; i < samples * channels; i++) {
            destination[i] = (short)pm_ff_float_sample(float_plane[i]);
        }
        break;
    case AV_SAMPLE_FMT_FLTP:
        {
            const PositronAccelVTable *vt = PositronAccel_GetVTable();
            if (vt != NULL && vt->pcm_fltp_to_s16le != NULL) {
                vt->pcm_fltp_to_s16le(destination,
                        (const float *)context->frame->extended_data[0],
                        channels == 2 ? (const float *)context->frame->extended_data[1] : NULL,
                        samples, channels);
                break;
            }
        }
        if (channels == 1) {
            float_plane = (float *)context->frame->extended_data[0];
            for (i = 0; i < samples; i++) {
                destination[i] = (short)pm_ff_float_sample(float_plane[i]);
            }
        } else {
            const float *f0 = (const float *)context->frame->extended_data[0];
            const float *f1 = (const float *)context->frame->extended_data[1];
            for (i = 0; i < samples; i++) {
                destination[i * 2] = (short)pm_ff_float_sample(f0[i]);
                destination[i * 2 + 1] = (short)pm_ff_float_sample(f1[i]);
            }
        }
        break;
    case AV_SAMPLE_FMT_U8:
        packed = context->frame->data[0];
        for (i = 0; i < samples * channels; i++) {
            destination[i] = (short)(((int)packed[i] - 128) * 256);
        }
        break;
    case AV_SAMPLE_FMT_U8P:
        if (channels == 1) {
            plane = context->frame->extended_data[0];
            for (i = 0; i < samples; i++) {
                destination[i] = (short)(((int)plane[i] - 128) * 256);
            }
        } else {
            const unsigned char *u0 = context->frame->extended_data[0];
            const unsigned char *u1 = context->frame->extended_data[1];
            for (i = 0; i < samples; i++) {
                destination[i * 2] = (short)(((int)u0[i] - 128) * 256);
                destination[i * 2 + 1] = (short)(((int)u1[i] - 128) * 256);
            }
        }
        break;
    case AV_SAMPLE_FMT_S32:
        long_plane = (int32_t *)context->frame->data[0];
        for (i = 0; i < samples * channels; i++) {
            sample = (int)(long_plane[i] >> 16);
            destination[i] = (short)pm_ff_clip_sample(sample);
        }
        break;
    case AV_SAMPLE_FMT_S32P:
        if (channels == 1) {
            long_plane = (int32_t *)context->frame->extended_data[0];
            for (i = 0; i < samples; i++) {
                sample = (int)(long_plane[i] >> 16);
                destination[i] = (short)pm_ff_clip_sample(sample);
            }
        } else {
            const int32_t *l0 = (const int32_t *)context->frame->extended_data[0];
            const int32_t *l1 = (const int32_t *)context->frame->extended_data[1];
            for (i = 0; i < samples; i++) {
                destination[i * 2] = (short)pm_ff_clip_sample((int)(l0[i] >> 16));
                destination[i * 2 + 1] = (short)pm_ff_clip_sample((int)(l1[i] >> 16));
            }
        }
        break;
    default:
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    *out_bytes = bytes;
    return PMEDIA_OK;
}

static int pm_ff_deliver_video(pmedia_ffmpeg *context)
{
    int result;
    pm_video_frame *frame;

    frame = &context->pending_video;
    if (frame->pts_us < 0) {
        context->clock_error = "scheduled video requires a nonnegative presentation timestamp";
        return PMEDIA_ERROR_FORMAT;
    }
    if (context->clock_anchored && frame->pts_us < context->last_pts_us) {
        context->clock_error = "scheduled video presentation timestamp moved backward";
        return PMEDIA_ERROR_FORMAT;
    }
    if (!context->clock_anchored) {
        context->clock_anchor_us = context->pump_clock_us;
        context->pts_anchor_us = frame->pts_us;
        context->clock_anchored = 1;
    }
    /* Nonnegative ordered differences avoid signed addition/overflow, even
     * when the host clock is close to INT64_MAX.  Never drop a late frame. */
    if (frame->pts_us - context->pts_anchor_us >
        context->pump_clock_us - context->clock_anchor_us) return PMEDIA_WOULD_BLOCK;
    context->last_pts_us = frame->pts_us;
    context->video_pending = 0;
    result = context->output.video(context->output.context, frame);
    if (result < 0) return PMEDIA_ERROR_CALLBACK;
    return result == PMEDIA_CALLBACK_STOP ? PMEDIA_CALLBACK_STOP : PMEDIA_OK;
}

static int pm_ff_emit_video(pmedia_ffmpeg *context)
{
    AVStream *stream;
    pm_video_frame frame;
    int callback_result;
    AVRational frame_time;
    int64_t timestamp;

    if (context->frame->format != AV_PIX_FMT_YUV420P &&
        context->frame->format != AV_PIX_FMT_YUVJ420P) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if (context->frame->interlaced_frame ||
        (context->video_codec->codec_id == AV_CODEC_ID_H264 &&
         context->video_codec->profile != FF_PROFILE_UNKNOWN &&
         context->video_codec->profile != FF_PROFILE_H264_BASELINE &&
         context->video_codec->profile != FF_PROFILE_H264_CONSTRAINED_BASELINE &&
         context->video_codec->profile != FF_PROFILE_H264_MAIN)) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if (context->frame->width <= 0 || context->frame->height <= 0 ||
        context->frame->width > context->max_video_width ||
        context->frame->height > context->max_video_height) {
        return PMEDIA_ERROR_LIMIT;
    }
    memset(&frame, 0, sizeof(frame));
    frame.size = sizeof(frame);
    frame.format = PMEDIA_PIXEL_I420;
    frame.width = context->frame->width;
    frame.height = context->frame->height;
    frame.stride[0] = context->frame->linesize[0];
    frame.stride[1] = context->frame->linesize[1];
    frame.stride[2] = context->frame->linesize[2];
    frame.plane[0] = context->frame->data[0];
    frame.plane[1] = context->frame->data[1];
    frame.plane[2] = context->frame->data[2];
    stream = context->format->streams[context->video_stream];
    timestamp = av_frame_get_best_effort_timestamp(context->frame);
    frame.pts_us = pm_ff_timestamp(timestamp, stream->time_base);
    frame.duration_us = 0;
    /* Raw H.264 uses the validated immutable SPS nominal two-tick interval;
     * absent timing stays zero, never the raw demuxer's default 25 fps. */
    if (strcmp(context->format->iformat->name, "h264") == 0) {
        frame.duration_us = context->raw_h264_duration_us;
    } else if (context->frame->pkt_duration > 0) {
        frame.duration_us = pm_ff_timestamp(context->frame->pkt_duration,
                                            stream->time_base);
    } else if (stream->avg_frame_rate.num > 0 && stream->avg_frame_rate.den > 0) {
        frame_time.num = stream->avg_frame_rate.den;
        frame_time.den = stream->avg_frame_rate.num;
        frame.duration_us = pm_ff_timestamp(1, frame_time);
    } else if ((context->schedule_video || context->schedule_av) && context->video_codec->codec_id == AV_CODEC_ID_H264 &&
               context->video_codec->framerate.num > 0 && context->video_codec->framerate.den > 0) {
        /* NOFILLIN also removes computed packet duration.  For container AVC,
         * the decoder's SPS timing gives a nominal interval, not a PTS origin
         * or VFR/SEI timing.  Never use the raw demuxer's guessed rate here. */
        frame_time.num = context->video_codec->framerate.den;
        frame_time.den = context->video_codec->framerate.num;
        frame.duration_us = pm_ff_timestamp(1, frame_time);
    }
    /* MPEG-PS can drain a final reordered frame without an explicit PTS.
     * Continue only a known presentation timeline; never invent an origin,
     * replace an explicit discontinuity or carry this state across seek. */
    if (timestamp == AV_NOPTS_VALUE && context->video_next_pts_valid) {
        frame.pts_us = context->video_next_pts_us;
        frame.flags |= PMEDIA_FRAME_PTS_INFERRED;
    }
    context->video_next_pts_valid = 0;
    if (frame.pts_us >= 0 && frame.duration_us > 0 &&
        frame.pts_us <= INT64_MAX - frame.duration_us) {
        context->video_next_pts_us = frame.pts_us + frame.duration_us;
        context->video_next_pts_valid = 1;
    }
    if (context->frame->key_frame) frame.flags |= PMEDIA_FRAME_KEY;
    if (context->frame->format == AV_PIX_FMT_YUVJ420P ||
        context->frame->color_range == AVCOL_RANGE_JPEG) {
        frame.flags |= PMEDIA_FRAME_FULL_RANGE;
    }
    if (context->schedule_av) {
        if (frame.pts_us < 0 || (context->mixed_pts_valid && frame.pts_us < context->mixed_last_pts)) {
            context->clock_error = "mixed video requires nonnegative nondecreasing presentation timestamps";
            return PMEDIA_ERROR_FORMAT;
        }
        context->mixed_pts_valid = 1;
        context->mixed_last_pts = frame.pts_us;
        context->pending_video = frame;
        context->video_pending = 1;
        return PMEDIA_OK;
    }
    if (context->schedule_video) {
        context->pending_video = frame;
        context->video_pending = 1;
        return pm_ff_deliver_video(context);
    }
    if (context->output.video == NULL) return PMEDIA_OK;
    callback_result = context->output.video(context->output.context, &frame);
    if (callback_result < 0) return PMEDIA_ERROR_CALLBACK;
    if (callback_result == PMEDIA_CALLBACK_STOP) return PMEDIA_CALLBACK_STOP;
    return PMEDIA_OK;
}

static int pm_ff_deliver_audio(pmedia_ffmpeg *context)
{
    int result;
    pm_audio_block *block;
    block = &context->pending_audio;
    if (!context->clock_anchored) {
        context->clock_anchor_us = context->pump_clock_us;
        context->clock_anchored = 1;
    }
    if (block->pts_us > context->pump_clock_us - context->clock_anchor_us)
        return PMEDIA_WOULD_BLOCK;
    result = context->output.audio(context->output.context, block);
    if (result == PMEDIA_WOULD_BLOCK) return PMEDIA_WOULD_BLOCK;
    if (result < 0) return PMEDIA_ERROR_CALLBACK;
    context->audio_samples += block->samples;
    context->audio_pending = 0;
    return result == PMEDIA_CALLBACK_STOP ? PMEDIA_CALLBACK_STOP : PMEDIA_OK;
}

static int pm_ff_emit_audio(pmedia_ffmpeg *context)
{
    AVStream *stream;
    pm_audio_block block;
    int bytes;
    int callback_result;
    int result;

    if (context->audio_codec->codec_id == AV_CODEC_ID_AAC &&
        context->audio_codec->profile != FF_PROFILE_UNKNOWN &&
        context->audio_codec->profile != FF_PROFILE_AAC_LOW) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    result = pm_ff_convert_audio(context, &bytes);
    if (result != PMEDIA_OK) return result;
    memset(&block, 0, sizeof(block));
    block.size = sizeof(block);
    block.data = context->audio_buffer;
    block.bytes = bytes;
    block.samples = context->frame->nb_samples;
    block.sample_rate = context->frame->sample_rate > 0 ?
                        context->frame->sample_rate : context->audio_codec->sample_rate;
    block.channels = context->frame->channels;
    stream = context->format->streams[context->audio_stream];
    block.pts_us = pm_ff_timestamp(av_frame_get_best_effort_timestamp(context->frame),
                                   stream->time_base);
    if (context->mixed_audio) {
        if (block.pts_us < 0 || (context->mixed_pts_valid && block.pts_us < context->mixed_last_pts)) {
            context->clock_error = "mixed audio requires nonnegative nondecreasing presentation timestamps";
            return PMEDIA_ERROR_FORMAT;
        }
        if (block.sample_rate <= 0 ||
            (context->audio_rate && (context->audio_rate != block.sample_rate ||
                                    context->audio_channels != block.channels))) {
            context->clock_error = "mixed audio sample format changed";
            return PMEDIA_ERROR_FORMAT;
        }
        context->audio_rate = block.sample_rate;
        context->audio_channels = block.channels;
        context->mixed_pts_valid = 1;
        context->mixed_last_pts = block.pts_us;
    } else if (block.pts_us < 0) block.pts_us = 0;
    block.duration_us = block.sample_rate > 0 ?
        ((pm_position)block.samples * 1000000) / block.sample_rate : 0;
    if (context->schedule_audio) {
        /* Raw audio has a sample timeline, not a container presentation clock.
         * Use decoder output AFTER priming/gapless trimming; never pad/drop
         * samples to follow a synthesized demux timestamp. */
        if (block.sample_rate <= 0 ||
            (context->audio_rate && (context->audio_rate != block.sample_rate ||
                                     context->audio_channels != block.channels))) {
            context->clock_error = "scheduled audio sample format changed";
            return PMEDIA_ERROR_FORMAT;
        }
        if (context->audio_samples > ((((pm_position)0x7fffffff << 32) |
                                      0xffffffffUL) / 1000000) - block.samples)
            return PMEDIA_ERROR_LIMIT;
        context->audio_rate = block.sample_rate;
        context->audio_channels = block.channels;
        block.pts_us = context->audio_samples * 1000000 / block.sample_rate;
        context->pending_audio = block;
        context->audio_pending = 1;
        return pm_ff_deliver_audio(context);
    }
    if (context->sync_av) {
        context->pending_audio = block;
        context->sync_audio_pending = 1;
        if (context->output.audio == NULL) {
            context->sync_audio_pending = 0;
            return PMEDIA_OK;
        }
        callback_result = context->output.audio(context->output.context,
                                                &context->pending_audio);
        if (callback_result == PMEDIA_WOULD_BLOCK) return PMEDIA_WOULD_BLOCK;
        if (callback_result < 0) return PMEDIA_ERROR_CALLBACK;
        context->sync_audio_pending = 0;
        if (callback_result == PMEDIA_CALLBACK_STOP) return PMEDIA_CALLBACK_STOP;
        return PMEDIA_OK;
    }
    if (context->output.audio == NULL) return PMEDIA_OK;
    callback_result = context->output.audio(context->output.context, &block);
    if (callback_result < 0) return PMEDIA_ERROR_CALLBACK;
    if (callback_result == PMEDIA_CALLBACK_STOP) return PMEDIA_CALLBACK_STOP;
    return PMEDIA_OK;
}

static int pm_ff_receive(pmedia_ffmpeg *context,
                         AVCodecContext *codec,
                         int is_video,
                         int *out_emitted,
                         int *out_drained)
{
    int result;
    int is_mp4_h264;
    int is_mp4_aac;

    *out_emitted = 0;
    *out_drained = 0;
    if (codec == NULL) return PMEDIA_OK;
    is_mp4_h264 = is_video && codec->codec_id == AV_CODEC_ID_H264 &&
                  pm_ff_container(context->format->iformat->name) == PMEDIA_CONTAINER_MP4;
    is_mp4_aac = !is_video && codec->codec_id == AV_CODEC_ID_AAC &&
                 pm_ff_container(context->format->iformat->name) == PMEDIA_CONTAINER_MP4;
    av_frame_unref(context->frame);
    result = avcodec_receive_frame(codec, context->frame);
    if (result == 0) {
        if ((context->frame->decode_error_flags || (context->frame->flags & AV_FRAME_FLAG_CORRUPT))) {
            if (is_video && (strcmp(context->format->iformat->name, "h264") == 0 || is_mp4_h264)) {
                if (is_mp4_h264) context->clock_error = "MP4 H.264 sample decoding failed";
                return PMEDIA_ERROR_FORMAT;
            }
            if (is_mp4_aac) {
                context->clock_error = "MP4 AAC sample decoding failed";
                return PMEDIA_ERROR_FORMAT;
            }
        }
        *out_emitted = 1;
        return is_video ? pm_ff_emit_video(context) : pm_ff_emit_audio(context);
    }
    if (result == AVERROR_EOF) {
        *out_drained = 1;
        return PMEDIA_OK;
    }
    if (result == AVERROR(EAGAIN)) return PMEDIA_OK;
    if (result == AVERROR_INVALIDDATA && !is_video && context->nonzero_seeked &&
        !is_mp4_aac && context->audio_packets_read < 16) {
        context->audio_packets_read++;
        return PMEDIA_OK;
    }
    if (is_mp4_h264) context->clock_error = "MP4 H.264 sample decoding failed";
    else if (is_mp4_aac) context->clock_error = "MP4 AAC sample decoding failed";
    return PMEDIA_ERROR_FORMAT;
}

static int pm_ff_send_flush(pmedia_ffmpeg *context,
                            AVCodecContext *codec,
                            int *sent)
{
    int result;
    if (codec == NULL || *sent) return PMEDIA_OK;
    result = avcodec_send_packet(codec, NULL);
    if (result < 0 && result != AVERROR_EOF && result != AVERROR(EAGAIN)) {
        if (pm_ff_container(context->format->iformat->name) == PMEDIA_CONTAINER_MP4) {
            if (codec == context->video_codec && codec->codec_id == AV_CODEC_ID_H264) {
                context->clock_error = "MP4 H.264 sample decoding failed";
            } else if (codec == context->audio_codec && codec->codec_id == AV_CODEC_ID_AAC) {
                context->clock_error = "MP4 AAC sample decoding failed";
            }
        }
        return PMEDIA_ERROR_FORMAT;
    }
    if (!(context->open_flags & PMEDIA_OPEN_SCHEDULE_AV) || result != AVERROR(EAGAIN)) *sent = 1;
    return PMEDIA_OK;
}

const char *pmedia_ffmpeg_clock_error(pmedia_ffmpeg *context)
{
    return context == NULL ? NULL : context->clock_error;
}

static int pm_ff_mp4_video_sample_truncated(const pmedia_ffmpeg *context)
{
    AVStream *vstream;
    const AVIndexEntry *entry;
    int64_t limit_bytes;

    if (context == NULL || context->nonzero_seeked || context->video_stream < 0 ||
        context->video_codec == NULL || context->video_codec->codec_id != AV_CODEC_ID_H264 ||
        pm_ff_container(context->format->iformat->name) != PMEDIA_CONTAINER_MP4) {
        return 0;
    }
    limit_bytes = context->streaming_io ? (int64_t)context->stream_size : (int64_t)context->input_bytes;
    if (limit_bytes < 0) return 0;
    vstream = context->format->streams[context->video_stream];
    if (vstream == NULL || context->video_packets_read >= vstream->nb_index_entries) {
        return 0;
    }
    entry = &vstream->index_entries[context->video_packets_read];
    return entry->size > 0 &&
           (entry->pos < 0 || entry->pos > limit_bytes ||
            entry->size > limit_bytes - entry->pos);
}

static int pm_ff_mp4_audio_sample_truncated(const pmedia_ffmpeg *context)
{
    AVStream *astream;
    const AVIndexEntry *entry;
    int64_t limit_bytes;

    if (context == NULL || context->nonzero_seeked || context->audio_stream < 0 ||
        context->audio_codec == NULL || context->audio_codec->codec_id != AV_CODEC_ID_AAC ||
        pm_ff_container(context->format->iformat->name) != PMEDIA_CONTAINER_MP4) {
        return 0;
    }
    limit_bytes = context->streaming_io ? (int64_t)context->stream_size : (int64_t)context->input_bytes;
    if (limit_bytes < 0) return 0;
    astream = context->format->streams[context->audio_stream];
    if (astream == NULL || context->audio_packets_read >= astream->nb_index_entries) {
        return 0;
    }
    entry = &astream->index_entries[context->audio_packets_read];
    return entry->size > 0 &&
           (entry->pos < 0 || entry->pos > limit_bytes ||
            entry->size > limit_bytes - entry->pos);
}

static int pm_ff_stream_prepare_read(pmedia_ffmpeg *context)
{
    pm_position cur_pos;
    int container;

    if (!context->streaming_io) return PMEDIA_OK;
    container = pm_ff_container(context->format->iformat->name);
    if (context->source_seekable && container == PMEDIA_CONTAINER_MP4 && !context->nonzero_seeked) {
        /* Prefetch the next MP4 sample(s) into the window BEFORE calling
         * av_read_frame so mov_read_packet never hits EAGAIN/eof_reached
         * mid-sample and skips a sample index. */
        const AVIndexEntry *v_entry;
        const AVIndexEntry *a_entry;
        const AVIndexEntry *chosen;

        v_entry = NULL;
        a_entry = NULL;
        if (context->video_stream >= 0) {
            AVStream *vs;
            vs = context->format->streams[context->video_stream];
            if (vs != NULL && context->video_packets_read < vs->nb_index_entries) {
                v_entry = &vs->index_entries[context->video_packets_read];
            }
        }
        if (context->audio_stream >= 0) {
            AVStream *as;
            as = context->format->streams[context->audio_stream];
            if (as != NULL && context->audio_packets_read < as->nb_index_entries) {
                a_entry = &as->index_entries[context->audio_packets_read];
            }
        }
        chosen = NULL;
        if (v_entry != NULL && a_entry != NULL) {
            chosen = v_entry->pos <= a_entry->pos ? v_entry : a_entry;
        } else if (v_entry != NULL) {
            chosen = v_entry;
        } else if (a_entry != NULL) {
            chosen = a_entry;
        }
        if (chosen != NULL && chosen->size > 0 && chosen->pos >= 0) {
            if (chosen->size > PMEDIA_STREAMING_MAX_PACKET_BYTES) {
                context->clock_error = "streaming MP4 sample exceeds 512 KiB";
                return PMEDIA_ERROR_LIMIT;
            }
            return pm_ff_stream_fill_seekable(context, (pm_position)chosen->pos, chosen->size);
        }
        return PMEDIA_OK;
    }
    if (context->source_seekable) {
        cur_pos = (pm_position)avio_tell(context->io);
        if (context->stream_size >= 0 && cur_pos >= context->stream_size) {
            return PMEDIA_OK;
        }
        return pm_ff_stream_fill_seekable(context, cur_pos, 1);
    }
    cur_pos = (pm_position)avio_tell(context->io);
    return pm_ff_stream_fill_forward(context, cur_pos, context->stream_min_prefetch);
}

static int pm_ff_decode_pump(pmedia_ffmpeg *context,
                       pm_position clock_us,
                       int budget_us)
{
    int loop;
    int result;
    int emitted;
    int drained;
    int work_limit;
    AVPacket packet;
    AVCodecContext *codec;
    uint8_t *new_config;
    int new_config_bytes;

    if (context == NULL) return PMEDIA_ERROR_ARGUMENT;
    context->pump_clock_us = clock_us;
    /* Keep the decoded AVFrame alive while waiting: do not receive/unref,
     * demux or decode another packet.  Metadata is prepared exactly once. */
    if (context->video_pending && !context->schedule_av) return pm_ff_deliver_video(context);
    if (context->audio_pending && !context->schedule_av) return pm_ff_deliver_audio(context);
    work_limit = budget_us <= 0 ? 1 : budget_us / 1000;
    if (work_limit < 1) work_limit = 1;
    if (work_limit > 64) work_limit = 64;
    for (loop = 0; loop < work_limit; loop++) {
        if (!context->video_drained) {
            result = pm_ff_receive(context, context->video_codec, 1,
                                   &emitted, &drained);
            if (result != PMEDIA_OK) return result;
            if (emitted) return PMEDIA_OK;
            if (drained) context->video_drained = 1;
        }
        if (!context->audio_drained) {
            result = pm_ff_receive(context, context->audio_codec, 0,
                                   &emitted, &drained);
            if (result != PMEDIA_OK) return result;
            if (emitted) return PMEDIA_OK;
            if (drained) context->audio_drained = 1;
        }
        if (context->input_eof) {
            result = pm_ff_send_flush(context, context->video_codec,
                                      &context->video_flush_sent);
            if (result != PMEDIA_OK) return result;
            result = pm_ff_send_flush(context, context->audio_codec,
                                      &context->audio_flush_sent);
            if (result != PMEDIA_OK) return result;
            if ((context->video_codec == NULL || context->video_drained) &&
                (context->audio_codec == NULL || context->audio_drained)) {
                return PMEDIA_EOF;
            }
            continue;
        }
        {
            pm_position saved_avio_pos;
            saved_avio_pos = 0;
            if (context->streaming_io) {
                saved_avio_pos = (pm_position)avio_tell(context->io);
                result = pm_ff_stream_prepare_read(context);
                if (result != PMEDIA_OK) return result;
                context->stream_would_block = 0;
                context->stream_io_error = 0;
            }
            av_init_packet(&packet);
            packet.data = NULL;
            packet.size = 0;
            result = av_read_frame(context->format, &packet);
            if (result >= 0 && context->streaming_io && context->stream_would_block) {
                /* Partial avio_read hit WOULD_BLOCK after returning >0 bytes;
                 * clear sticky eof_reached/error so subsequent reads continue. */
                context->stream_would_block = 0;
                context->io->eof_reached = 0;
                context->io->error = 0;
            }
            if (result < 0) {
                av_packet_unref(&packet);
                if (context->streaming_io && context->stream_would_block) {
                    context->stream_would_block = 0;
                    context->io->eof_reached = 0;
                    context->io->error = 0;
                    if (context->source_seekable) {
                        avio_seek(context->io, (int64_t)saved_avio_pos, SEEK_SET);
                    } else {
                        context->io->buf_ptr = context->io->buffer;
                        context->io->buf_end = context->io->buffer;
                        context->io->pos = (int64_t)saved_avio_pos;
                        context->logical_pos = saved_avio_pos;
                        if (context->stream_min_prefetch < PMEDIA_STREAMING_MAX_PACKET_BYTES) {
                            context->stream_min_prefetch *= 2;
                            if (context->stream_min_prefetch > PMEDIA_STREAMING_MAX_PACKET_BYTES) {
                                context->stream_min_prefetch = PMEDIA_STREAMING_MAX_PACKET_BYTES;
                            }
                        }
                    }
                    return PMEDIA_WOULD_BLOCK;
                }
                if (context->streaming_io && context->stream_io_error != 0) {
                    context->clock_error = "streaming source read failed";
                    return context->stream_io_error;
                }
                if (pm_ff_mp4_video_sample_truncated(context)) {
                    context->clock_error = "MP4 H.264 sample is truncated";
                    return PMEDIA_ERROR_FORMAT;
                }
                if (pm_ff_mp4_audio_sample_truncated(context)) {
                    context->clock_error = "MP4 AAC sample is truncated";
                    return PMEDIA_ERROR_FORMAT;
                }
                if (result != AVERROR_EOF) {
                    if (pm_ff_container(context->format->iformat->name) == PMEDIA_CONTAINER_MP4)
                        context->clock_error = "MP4 sample read failed or truncated";
                    return PMEDIA_ERROR_FORMAT;
                }
                context->input_eof = 1;
                continue;
            }
        }
        if (context->streaming_io && packet.size > PMEDIA_STREAMING_MAX_PACKET_BYTES) {
            av_packet_unref(&packet);
            context->clock_error = "streaming compressed packet exceeds 512 KiB";
            return PMEDIA_ERROR_LIMIT;
        }
        if ((context->open_flags & PMEDIA_OPEN_SCHEDULE_AV) &&
            packet.size > PMEDIA_SCHEDULE_AV_PACKET_BYTES) {
            av_packet_unref(&packet);
            context->clock_error = "mixed compressed packet exceeds 256 KiB";
            return PMEDIA_ERROR_LIMIT;
        }
        codec = NULL;
        if (packet.stream_index == context->video_stream) {
            codec = context->video_codec;
            context->video_packets_read++;
        } else if (packet.stream_index == context->audio_stream) {
            codec = context->audio_codec;
            context->audio_packets_read++;
        }
        if (codec != NULL) {
            if (codec == context->audio_codec && codec->codec_id == AV_CODEC_ID_AAC &&
                pm_ff_container(context->format->iformat->name) == PMEDIA_CONTAINER_MP4 &&
                ((packet.flags & AV_PKT_FLAG_CORRUPT) || packet.data == NULL || packet.size <= 0)) {
                context->clock_error = "MP4 AAC sample is truncated or corrupt";
                av_packet_unref(&packet);
                return PMEDIA_ERROR_FORMAT;
            }
            result = pm_ff_validate_mp4_config(context, codec, &packet);
            if (result != PMEDIA_OK) {
                context->clock_error = "MP4 H.264 avcC change validation failed";
                av_packet_unref(&packet);
                return result;
            }
            result = pm_ff_validate_mp4_sps(context, codec, &packet);
            if (result != PMEDIA_OK) {
                if (context->clock_error == NULL)
                    context->clock_error = "MP4 in-band H.264 SPS validation failed";
                av_packet_unref(&packet);
                return result;
            }
            /* The pinned AAC decoder ignores NEW_EXTRADATA. Reject changed
             * MOV sample descriptions before decoding under stale config;
             * byte-identical repetitions are harmless. Legacy stays intact. */
            if (context->mixed_audio) {
                new_config = av_packet_get_side_data(&packet, AV_PKT_DATA_NEW_EXTRADATA,
                                                     &new_config_bytes);
                if (new_config != NULL && (new_config_bytes != codec->extradata_size ||
                    new_config_bytes < 0 || codec->extradata == NULL ||
                    memcmp(new_config, codec->extradata, (size_t)new_config_bytes) != 0)) {
                    av_packet_unref(&packet);
                    context->clock_error = "mixed audio codec configuration changed";
                    return PMEDIA_ERROR_FORMAT;
                }
            }
            result = avcodec_send_packet(codec, &packet);
            /* Receive was drained to EAGAIN immediately before send. The
             * send/receive contract forbids both sides returning EAGAIN.
             * Do not silently discard an unaccepted packet in this mode. */
            if (result == AVERROR(EAGAIN) && (context->open_flags & PMEDIA_OPEN_SCHEDULE_AV)) {
                av_packet_unref(&packet);
                return PMEDIA_ERROR_STATE;
            }
            if (result < 0 && result != AVERROR(EAGAIN)) {
                if (pm_ff_container(context->format->iformat->name) == PMEDIA_CONTAINER_MP4) {
                    if (codec == context->video_codec && codec->codec_id == AV_CODEC_ID_H264) {
                        context->clock_error = "MP4 H.264 sample decoding failed";
                    } else if (codec == context->audio_codec && codec->codec_id == AV_CODEC_ID_AAC) {
                        context->clock_error = "MP4 AAC sample decoding failed";
                    }
                }
                av_packet_unref(&packet);
                return PMEDIA_ERROR_FORMAT;
            }
        }
        av_packet_unref(&packet);
    }
    return PMEDIA_OK;
}

static int pm_ff_pump_av(pmedia_ffmpeg *context, pm_position clock_us, int budget_us)
{
    int result;
    int audio_first;
    pm_position pts;

    if (!context->video_pending && !context->av_video_done) {
        result = pm_ff_decode_pump(context, clock_us, budget_us / 2);
        if (result < 0) return result;
        if (result == PMEDIA_EOF) context->av_video_done = 1;
    }
    if (!context->audio_pending && !context->av_audio_done) {
        result = pm_ff_decode_pump(context->av_audio, clock_us, budget_us / 2);
        if (result < 0) {
            context->clock_error = context->av_audio->clock_error;
            return result;
        }
        if (result == PMEDIA_EOF) context->av_audio_done = 1;
    }
    /* Need both stream frontiers before selecting a globally ordered head.
     * Decoding cannot replace either borrowed pending output buffer. */
    if ((!context->video_pending && !context->av_video_done) ||
        (!context->audio_pending && !context->av_audio_done)) return PMEDIA_OK;
    if (!context->clock_anchored) {
        if (!context->video_pending || !context->audio_pending) {
            context->clock_error = "mixed scheduling requires initial audio and video frames";
            return PMEDIA_ERROR_FORMAT;
        }
        context->pts_anchor_us = context->pending_video.pts_us < context->pending_audio.pts_us ?
                                 context->pending_video.pts_us : context->pending_audio.pts_us;
        context->clock_anchor_us = clock_us;
        context->clock_anchored = 1;
    }
    if (!context->video_pending && !context->audio_pending) return PMEDIA_EOF;
    audio_first = context->audio_pending && (!context->video_pending ||
                   context->pending_audio.pts_us <= context->pending_video.pts_us);
    pts = audio_first ? context->pending_audio.pts_us : context->pending_video.pts_us;
    if (pts - context->pts_anchor_us > clock_us - context->clock_anchor_us)
        return PMEDIA_WOULD_BLOCK;
    result = audio_first ? context->output.audio(context->output.context, &context->pending_audio) :
                          context->output.video(context->output.context, &context->pending_video);
    if (result == PMEDIA_WOULD_BLOCK) return result;
    if (result < 0) return PMEDIA_ERROR_CALLBACK;
    if (audio_first) context->audio_pending = 0;
    else context->video_pending = 0;
    return result == PMEDIA_CALLBACK_STOP ? PMEDIA_CALLBACK_STOP : PMEDIA_OK;
}

static pm_position pm_ff_sync_master_clock(pmedia_ffmpeg *context,
                                           pm_position video_pts_us)
{
    pm_position master_us;

    if (context->sync_clock_fn != NULL &&
        context->sync_clock_fn(context->sync_clock_opaque, &master_us)) {
        context->sync_stats.master_clock_us = master_us;
        return master_us;
    }
    if (!context->sync_clock_anchored) {
        context->sync_clock_anchor_us = context->pump_clock_us;
        context->sync_pts_anchor_us = video_pts_us >= 0 ? video_pts_us : 0;
        context->sync_clock_anchored = 1;
    }
    master_us = context->sync_pts_anchor_us +
                (context->pump_clock_us - context->sync_clock_anchor_us);
    context->sync_stats.master_clock_us = master_us;
    return master_us;
}

static int pm_ff_sync_try_deliver_audio(pmedia_ffmpeg *context)
{
    int res;

    if (!context->sync_audio_pending) return PMEDIA_OK;
    if (context->output.audio == NULL) {
        context->sync_audio_pending = 0;
        return PMEDIA_OK;
    }
    res = context->output.audio(context->output.context, &context->pending_audio);
    if (res == PMEDIA_WOULD_BLOCK) return PMEDIA_WOULD_BLOCK;
    if (res < 0) return PMEDIA_ERROR_CALLBACK;
    context->sync_audio_pending = 0;
    return res == PMEDIA_CALLBACK_STOP ? PMEDIA_CALLBACK_STOP : PMEDIA_OK;
}

static int pm_ff_sync_try_deliver_video(pmedia_ffmpeg *context, int *out_acted)
{
    pm_video_frame *frame;
    pm_position master_us;
    pm_position diff_us;
    int wait_ms;
    int res;

    *out_acted = 0;
    if (!context->sync_video_pending) return PMEDIA_OK;
    frame = &context->sync_pending_video;
    if (frame->pts_us >= 0) {
        master_us = pm_ff_sync_master_clock(context, frame->pts_us);
        diff_us = frame->pts_us - master_us;
        context->sync_stats.last_video_pts_us = frame->pts_us;
        context->sync_stats.last_av_diff_us = diff_us;
        if (diff_us > 15000) {
            wait_ms = (int)((diff_us - 10000) / 1000);
            if (wait_ms < 1) wait_ms = 1;
            if (wait_ms > 50) wait_ms = 50;
            context->sync_stats.suggested_wait_ms = wait_ms;
            return PMEDIA_WOULD_BLOCK;
        }
        context->sync_stats.suggested_wait_ms = 0;
        if (diff_us < -40000) {
            if (diff_us < -250000 && context->video_codec != NULL &&
                !context->sync_skip_nonref) {
                context->video_codec->skip_frame = AVDISCARD_NONREF;
                context->sync_skip_nonref = 1;
                context->sync_v_in_flight = 0;
            }
            context->sync_video_pending = 0;
            av_frame_unref(context->sync_video_frame);
            context->sync_stats.frames_dropped_render++;
            *out_acted = 1;
            return PMEDIA_OK;
        }
        if (context->sync_skip_nonref && context->video_codec != NULL) {
            context->video_codec->skip_frame = AVDISCARD_DEFAULT;
            context->sync_skip_nonref = 0;
            context->sync_v_in_flight = 0;
        }
    } else {
        context->sync_stats.suggested_wait_ms = 0;
    }

    context->sync_video_pending = 0;
    context->sync_stats.frames_presented++;
    *out_acted = 1;
    res = PMEDIA_OK;
    if (context->output.video != NULL) {
        res = context->output.video(context->output.context, frame);
    }
    av_frame_unref(context->sync_video_frame);
    if (res < 0) return PMEDIA_ERROR_CALLBACK;
    return res == PMEDIA_CALLBACK_STOP ? PMEDIA_CALLBACK_STOP : PMEDIA_OK;
}

static int pm_ff_prepare_sync_video(pmedia_ffmpeg *context)
{
    AVFrame *avf;
    AVStream *stream;
    pm_video_frame *frame;
    AVRational frame_time;
    int64_t timestamp;

    avf = context->sync_video_frame;
    if (avf->format != AV_PIX_FMT_YUV420P &&
        avf->format != AV_PIX_FMT_YUVJ420P) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if (avf->interlaced_frame ||
        (context->video_codec->codec_id == AV_CODEC_ID_H264 &&
         context->video_codec->profile != FF_PROFILE_UNKNOWN &&
         context->video_codec->profile != FF_PROFILE_H264_BASELINE &&
         context->video_codec->profile != FF_PROFILE_H264_CONSTRAINED_BASELINE &&
         context->video_codec->profile != FF_PROFILE_H264_MAIN)) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if (avf->width <= 0 || avf->height <= 0 ||
        avf->width > context->max_video_width ||
        avf->height > context->max_video_height) {
        return PMEDIA_ERROR_LIMIT;
    }
    frame = &context->sync_pending_video;
    memset(frame, 0, sizeof(*frame));
    frame->size = sizeof(*frame);
    frame->format = PMEDIA_PIXEL_I420;
    frame->width = avf->width;
    frame->height = avf->height;
    frame->stride[0] = avf->linesize[0];
    frame->stride[1] = avf->linesize[1];
    frame->stride[2] = avf->linesize[2];
    frame->plane[0] = avf->data[0];
    frame->plane[1] = avf->data[1];
    frame->plane[2] = avf->data[2];
    stream = context->format->streams[context->video_stream];
    timestamp = av_frame_get_best_effort_timestamp(avf);
    frame->pts_us = pm_ff_timestamp(timestamp, stream->time_base);
    frame->duration_us = 0;
    if (strcmp(context->format->iformat->name, "h264") == 0) {
        frame->duration_us = context->raw_h264_duration_us;
    } else if (avf->pkt_duration > 0) {
        frame->duration_us = pm_ff_timestamp(avf->pkt_duration, stream->time_base);
    } else if (stream->avg_frame_rate.num > 0 && stream->avg_frame_rate.den > 0) {
        frame_time.num = stream->avg_frame_rate.den;
        frame_time.den = stream->avg_frame_rate.num;
        frame->duration_us = pm_ff_timestamp(1, frame_time);
    }
    if (timestamp == AV_NOPTS_VALUE && context->video_next_pts_valid) {
        frame->pts_us = context->video_next_pts_us;
        frame->flags |= PMEDIA_FRAME_PTS_INFERRED;
    }
    context->video_next_pts_valid = 0;
    if (frame->pts_us >= 0 && frame->duration_us > 0 &&
        frame->pts_us <= INT64_MAX - frame->duration_us) {
        context->video_next_pts_us = frame->pts_us + frame->duration_us;
        context->video_next_pts_valid = 1;
    }
    if (avf->key_frame) frame->flags |= PMEDIA_FRAME_KEY;
    if (avf->format == AV_PIX_FMT_YUVJ420P ||
        avf->color_range == AVCOL_RANGE_JPEG) {
        frame->flags |= PMEDIA_FRAME_FULL_RANGE;
    }
    context->sync_video_pending = 1;
    return PMEDIA_OK;
}

static int pm_ff_receive_sync_video(pmedia_ffmpeg *context,
                                    int *out_got,
                                    int *out_drained)
{
    int result;
    int is_mp4_h264;

    *out_got = 0;
    *out_drained = 0;
    if (context->video_codec == NULL) return PMEDIA_OK;
    is_mp4_h264 = context->video_codec->codec_id == AV_CODEC_ID_H264 &&
                  pm_ff_container(context->format->iformat->name) == PMEDIA_CONTAINER_MP4;
    av_frame_unref(context->sync_video_frame);
    result = avcodec_receive_frame(context->video_codec, context->sync_video_frame);
    if (result == 0) {
        if (context->sync_v_in_flight > 0) context->sync_v_in_flight--;
        if ((context->sync_video_frame->decode_error_flags ||
             (context->sync_video_frame->flags & AV_FRAME_FLAG_CORRUPT)) &&
            (strcmp(context->format->iformat->name, "h264") == 0 || is_mp4_h264)) {
            if (is_mp4_h264) context->clock_error = "MP4 H.264 sample decoding failed";
            return PMEDIA_ERROR_FORMAT;
        }
        *out_got = 1;
        return pm_ff_prepare_sync_video(context);
    }
    if (result == AVERROR_EOF) {
        *out_drained = 1;
        return PMEDIA_OK;
    }
    if (result == AVERROR(EAGAIN)) {
        if (context->sync_skip_nonref &&
            context->sync_v_in_flight > context->video_codec->has_b_frames + 1) {
            context->sync_stats.frames_dropped_decode++;
            context->sync_v_in_flight--;
        }
        return PMEDIA_OK;
    }
    if (is_mp4_h264) context->clock_error = "MP4 H.264 sample decoding failed";
    return PMEDIA_ERROR_FORMAT;
}

static int pm_ff_pump_sync_av(pmedia_ffmpeg *context,
                              pm_position clock_us,
                              int budget_us)
{
    int loop;
    int result;
    int acted;
    int emitted;
    int drained;
    int work_limit;
    AVPacket packet;
    AVCodecContext *codec;

    if (context == NULL) return PMEDIA_ERROR_ARGUMENT;
    context->pump_clock_us = clock_us;

    if (context->sync_audio_pending) {
        result = pm_ff_sync_try_deliver_audio(context);
        if (result < 0 || result == PMEDIA_CALLBACK_STOP) return result;
        if (result == PMEDIA_OK) {
            context->sync_stats.suggested_wait_ms = 0;
            return PMEDIA_OK;
        }
    }
    if (context->sync_video_pending) {
        acted = 0;
        result = pm_ff_sync_try_deliver_video(context, &acted);
        if (result < 0 || result == PMEDIA_CALLBACK_STOP) return result;
        if (result == PMEDIA_OK && acted) {
            context->sync_stats.suggested_wait_ms = 0;
            return PMEDIA_OK;
        }
    }

    work_limit = budget_us <= 0 ? 8 : budget_us / 1000;
    if (work_limit < 1) work_limit = 1;
    if (work_limit > 64) work_limit = 64;

    for (loop = 0; loop < work_limit; loop++) {
        if (!context->sync_video_pending && !context->video_drained &&
            context->video_codec != NULL) {
            emitted = 0;
            drained = 0;
            result = pm_ff_receive_sync_video(context, &emitted, &drained);
            if (result != PMEDIA_OK) return result;
            if (emitted) {
                acted = 0;
                result = pm_ff_sync_try_deliver_video(context, &acted);
                if (result < 0 || result == PMEDIA_CALLBACK_STOP) return result;
                if (result == PMEDIA_OK && acted) return PMEDIA_OK;
                if (context->audio_codec == NULL || context->audio_drained ||
                    context->sync_audio_pending) {
                    return PMEDIA_WOULD_BLOCK;
                }
            } else if (drained) {
                context->video_drained = 1;
            }
        }
        if (!context->sync_audio_pending && !context->audio_drained &&
            context->audio_codec != NULL) {
            emitted = 0;
            drained = 0;
            result = pm_ff_receive(context, context->audio_codec, 0,
                                   &emitted, &drained);
            if (result < 0 || result == PMEDIA_CALLBACK_STOP) return result;
            if (emitted) {
                if (result == PMEDIA_WOULD_BLOCK) {
                    if (context->sync_video_pending ||
                        context->video_codec == NULL || context->video_drained) {
                        if (context->sync_stats.suggested_wait_ms <= 0) {
                            context->sync_stats.suggested_wait_ms = 10;
                        }
                        return PMEDIA_WOULD_BLOCK;
                    }
                    continue;
                }
                context->sync_stats.suggested_wait_ms = 0;
                return PMEDIA_OK;
            }
            if (drained) context->audio_drained = 1;
        }
        if (context->sync_has_pending_pkt) {
            codec = NULL;
            if (context->sync_pending_pkt.stream_index == context->video_stream) {
                codec = context->video_codec;
            } else if (context->sync_pending_pkt.stream_index == context->audio_stream) {
                codec = context->audio_codec;
            }
            if (codec == NULL) {
                av_packet_unref(&context->sync_pending_pkt);
                context->sync_has_pending_pkt = 0;
                continue;
            }
            result = avcodec_send_packet(codec, &context->sync_pending_pkt);
            if (result == AVERROR(EAGAIN)) {
                if (context->sync_stats.suggested_wait_ms <= 0) {
                    context->sync_stats.suggested_wait_ms = 10;
                }
                return PMEDIA_WOULD_BLOCK;
            }
            av_packet_unref(&context->sync_pending_pkt);
            context->sync_has_pending_pkt = 0;
            if (result < 0) {
                if (result == AVERROR_INVALIDDATA && context->nonzero_seeked &&
                    codec == context->audio_codec &&
                    pm_ff_container(context->format->iformat->name) != PMEDIA_CONTAINER_MP4 &&
                    context->audio_packets_read < 16) {
                    context->audio_packets_read++;
                    continue;
                }
                return PMEDIA_ERROR_FORMAT;
            }
            if (codec == context->video_codec && context->sync_skip_nonref) {
                context->sync_v_in_flight++;
            }
            continue;
        }
        if (context->sync_audio_pending &&
            (context->video_codec == NULL || context->video_drained ||
             context->sync_video_pending)) {
            if (context->sync_stats.suggested_wait_ms <= 0) {
                context->sync_stats.suggested_wait_ms = 10;
            }
            return PMEDIA_WOULD_BLOCK;
        }
        if (context->sync_video_pending &&
            (context->audio_codec == NULL || context->audio_drained)) {
            return PMEDIA_WOULD_BLOCK;
        }
        if (context->input_eof) {
            if (!context->sync_video_pending) {
                result = pm_ff_send_flush(context, context->video_codec,
                                          &context->video_flush_sent);
                if (result != PMEDIA_OK) return result;
            }
            if (!context->sync_audio_pending) {
                result = pm_ff_send_flush(context, context->audio_codec,
                                          &context->audio_flush_sent);
                if (result != PMEDIA_OK) return result;
            }
            if ((context->video_codec == NULL || context->video_drained) &&
                (context->audio_codec == NULL || context->audio_drained) &&
                !context->sync_video_pending && !context->sync_audio_pending) {
                return PMEDIA_EOF;
            }
            if ((context->video_codec == NULL || context->video_drained || context->sync_video_pending) &&
                (context->audio_codec == NULL || context->audio_drained || context->sync_audio_pending)) {
                return PMEDIA_WOULD_BLOCK;
            }
            continue;
        }
        {
            pm_position saved_avio_pos;
            saved_avio_pos = 0;
            if (context->streaming_io) {
                saved_avio_pos = (pm_position)avio_tell(context->io);
                result = pm_ff_stream_prepare_read(context);
                if (result != PMEDIA_OK) return result;
                context->stream_would_block = 0;
                context->stream_io_error = 0;
            }
            av_init_packet(&packet);
            packet.data = NULL;
            packet.size = 0;
            result = av_read_frame(context->format, &packet);
            if (result >= 0 && context->streaming_io && context->stream_would_block) {
                /* Partial avio_read hit WOULD_BLOCK after returning >0 bytes;
                 * clear sticky eof_reached/error so subsequent reads continue. */
                context->stream_would_block = 0;
                context->io->eof_reached = 0;
                context->io->error = 0;
            }
            if (result < 0) {
                av_packet_unref(&packet);
                if (context->streaming_io && context->stream_would_block) {
                    context->stream_would_block = 0;
                    context->io->eof_reached = 0;
                    context->io->error = 0;
                    if (context->source_seekable) {
                        avio_seek(context->io, (int64_t)saved_avio_pos, SEEK_SET);
                    } else {
                        context->io->buf_ptr = context->io->buffer;
                        context->io->buf_end = context->io->buffer;
                        context->io->pos = (int64_t)saved_avio_pos;
                        context->logical_pos = saved_avio_pos;
                        if (context->stream_min_prefetch < PMEDIA_STREAMING_MAX_PACKET_BYTES) {
                            context->stream_min_prefetch *= 2;
                            if (context->stream_min_prefetch > PMEDIA_STREAMING_MAX_PACKET_BYTES) {
                                context->stream_min_prefetch = PMEDIA_STREAMING_MAX_PACKET_BYTES;
                            }
                        }
                    }
                    return PMEDIA_WOULD_BLOCK;
                }
                if (context->streaming_io && context->stream_io_error != 0) {
                    context->clock_error = "streaming source read failed";
                    return context->stream_io_error;
                }
                if (pm_ff_mp4_video_sample_truncated(context)) {
                    context->clock_error = "MP4 H.264 sample is truncated";
                    return PMEDIA_ERROR_FORMAT;
                }
                if (pm_ff_mp4_audio_sample_truncated(context)) {
                    context->clock_error = "MP4 AAC sample is truncated";
                    return PMEDIA_ERROR_FORMAT;
                }
                if (result != AVERROR_EOF) {
                    if (pm_ff_container(context->format->iformat->name) == PMEDIA_CONTAINER_MP4)
                        context->clock_error = "MP4 sample read failed or truncated";
                    return PMEDIA_ERROR_FORMAT;
                }
                context->input_eof = 1;
                continue;
            }
        }
        if (context->streaming_io && packet.size > PMEDIA_STREAMING_MAX_PACKET_BYTES) {
            av_packet_unref(&packet);
            context->clock_error = "streaming compressed packet exceeds 512 KiB";
            return PMEDIA_ERROR_LIMIT;
        }
        codec = NULL;
        if (packet.stream_index == context->video_stream) {
            codec = context->video_codec;
            context->video_packets_read++;
        } else if (packet.stream_index == context->audio_stream) {
            codec = context->audio_codec;
            context->audio_packets_read++;
        }
        if (codec != NULL) {
            if (codec == context->audio_codec && codec->codec_id == AV_CODEC_ID_AAC &&
                pm_ff_container(context->format->iformat->name) == PMEDIA_CONTAINER_MP4 &&
                ((packet.flags & AV_PKT_FLAG_CORRUPT) || packet.data == NULL || packet.size <= 0)) {
                context->clock_error = "MP4 AAC sample is truncated or corrupt";
                av_packet_unref(&packet);
                return PMEDIA_ERROR_FORMAT;
            }
            result = pm_ff_validate_mp4_config(context, codec, &packet);
            if (result != PMEDIA_OK) {
                context->clock_error = "MP4 H.264 avcC change validation failed";
                av_packet_unref(&packet);
                return result;
            }
            result = pm_ff_validate_mp4_sps(context, codec, &packet);
            if (result != PMEDIA_OK) {
                if (context->clock_error == NULL)
                    context->clock_error = "MP4 in-band H.264 SPS validation failed";
                av_packet_unref(&packet);
                return result;
            }
            if (codec == context->video_codec && context->sync_skip_nonref) {
                int skip_pkt;
                skip_pkt = 0;
#ifdef AV_PKT_FLAG_DISPOSABLE
                if ((packet.flags & AV_PKT_FLAG_DISPOSABLE) != 0) {
                    skip_pkt = 1;
                } else
#endif
                if (codec->codec_id == AV_CODEC_ID_MJPEG) {
                    AVStream *vs;
                    int64_t raw_ts;
                    pm_position pkt_pts;
                    pm_position master_us;
                    vs = context->format->streams[context->video_stream];
                    raw_ts = packet.pts != AV_NOPTS_VALUE ? packet.pts : packet.dts;
                    pkt_pts = pm_ff_timestamp(raw_ts, vs->time_base);
                    if (pkt_pts >= 0) {
                        master_us = pm_ff_sync_master_clock(context, pkt_pts);
                        if (pkt_pts < master_us - 250000) skip_pkt = 1;
                    }
                }
                if (skip_pkt) {
                    context->sync_stats.frames_dropped_decode++;
                    av_packet_unref(&packet);
                    continue;
                }
            }
            result = avcodec_send_packet(codec, &packet);
            if (result == AVERROR(EAGAIN)) {
                av_packet_move_ref(&context->sync_pending_pkt, &packet);
                context->sync_has_pending_pkt = 1;
                if (context->sync_video_pending || context->sync_audio_pending) {
                    if (context->sync_stats.suggested_wait_ms <= 0) {
                        context->sync_stats.suggested_wait_ms = 10;
                    }
                    return PMEDIA_WOULD_BLOCK;
                }
                continue;
            }
            if (result < 0) {
                if (result == AVERROR_INVALIDDATA && context->nonzero_seeked &&
                    codec == context->audio_codec &&
                    pm_ff_container(context->format->iformat->name) != PMEDIA_CONTAINER_MP4 &&
                    context->audio_packets_read < 16) {
                    context->audio_packets_read++;
                    av_packet_unref(&packet);
                    continue;
                }
                if (pm_ff_container(context->format->iformat->name) == PMEDIA_CONTAINER_MP4) {
                    if (codec == context->video_codec && codec->codec_id == AV_CODEC_ID_H264) {
                        context->clock_error = "MP4 H.264 sample decoding failed";
                    } else if (codec == context->audio_codec && codec->codec_id == AV_CODEC_ID_AAC) {
                        context->clock_error = "MP4 AAC sample decoding failed";
                    }
                }
                av_packet_unref(&packet);
                return PMEDIA_ERROR_FORMAT;
            }
            if (codec == context->video_codec && context->sync_skip_nonref) {
                context->sync_v_in_flight++;
            }
        }
        av_packet_unref(&packet);
    }
    return PMEDIA_OK;
}

int pmedia_ffmpeg_pump(pmedia_ffmpeg *context, pm_position clock_us, int budget_us)
{
    if (context == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (context->sync_av) return pm_ff_pump_sync_av(context, clock_us, budget_us);
    return context->schedule_av ? pm_ff_pump_av(context, clock_us, budget_us) :
                                 pm_ff_decode_pump(context, clock_us, budget_us);
}

static int pm_ff_restart_cached(pmedia_ffmpeg *context)
{
    pmedia_ffmpeg *replacement;
    pmedia_ffmpeg previous;
    pm_stream_info info;
    pm_capabilities capabilities;
    int result;

    /* AAC flush does not reset all synthesis/PNS history in the pinned codec.
     * MOV seek(0) can also skip the negative-PTS priming packet. Reopen the
     * already-owned memory input, retaining the initial demux packet queue.
     * Raw H.264 also needs this path: it has no timestamp seek index.
     * Prepare everything before committing; no output/source callbacks run. */
    replacement = NULL;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    memset(&capabilities, 0, sizeof(capabilities));
    capabilities.size = sizeof(capabilities);
    result = pm_ff_open_internal(context->input, context->input_bytes,
                                 &context->output, context->max_video_width,
                                 context->max_video_height, context->open_flags, &replacement,
                                 &info, &capabilities, NULL, 0);
    if (result != PMEDIA_OK) return result;
    if (context->schedule_audio || context->schedule_av) {
        result = context->schedule_av ? pmedia_ffmpeg_schedule_av(replacement) :
                                       pmedia_ffmpeg_schedule_audio(replacement);
        if (result != PMEDIA_OK) {
            pm_ff_cleanup(replacement);
            return result;
        }
    }
    if (context->sync_av) {
        result = pmedia_ffmpeg_enable_sync_av(replacement,
                                              context->sync_clock_fn,
                                              context->sync_clock_opaque);
        if (result != PMEDIA_OK) {
            pm_ff_cleanup(replacement);
            return result;
        }
        replacement->sync_stats.frames_presented = context->sync_stats.frames_presented;
        replacement->sync_stats.frames_dropped_render = context->sync_stats.frames_dropped_render;
        replacement->sync_stats.frames_dropped_decode = context->sync_stats.frames_dropped_decode;
    }
    previous = *context;
    *context = *replacement;
    *replacement = previous;
    /* Custom AVIO callbacks must follow the stable live context address. */
    context->io->opaque = context;
    replacement->io->opaque = replacement;
    if (context->av_audio != NULL) context->av_audio->output.context = context;
    if (replacement->av_audio != NULL) replacement->av_audio->output.context = replacement;
    pm_ff_cleanup(replacement);
    return PMEDIA_OK;
}

int pmedia_ffmpeg_seek(pmedia_ffmpeg *context, pm_position position_us)
{
    AVCodecContext *replacement_audio;
    int result;
    if (context == NULL || position_us < 0) return PMEDIA_ERROR_ARGUMENT;
    if (context->streaming_io) {
        if (!context->source_seekable) return PMEDIA_ERROR_NOT_SEEKABLE;
        replacement_audio = NULL;
        /* Recreate AAC/AMR decoder cleanly on seek without needing a full-file
         * memory copy, clearing synthesis/PNS/prediction history. */
        if (context->audio_codec != NULL &&
            (context->audio_codec->codec_id == AV_CODEC_ID_AAC ||
             context->audio_codec->codec_id == AV_CODEC_ID_AMR_NB ||
             context->audio_codec->codec_id == AV_CODEC_ID_AMR_WB)) {
            result = pm_ff_open_decoder(context->format, context->audio_stream,
                                        &replacement_audio, NULL, 0);
            if (result != PMEDIA_OK) return result;
        }
        context->io->eof_reached = 0;
        context->io->error = 0;
        context->source_eof = 0;
        context->stream_would_block = 0;
        context->stream_io_error = 0;
        result = av_seek_frame(context->format, -1, (int64_t)position_us,
                               AVSEEK_FLAG_BACKWARD);
        if (result < 0) {
            if (replacement_audio != NULL) avcodec_free_context(&replacement_audio);
            return PMEDIA_ERROR_NOT_SEEKABLE;
        }
        /* Do NOT call avformat_flush() after av_seek_frame(): av_seek_frame()
         * already calls ff_read_frame_flush() before updating st->cur_dts, so
         * flushing again wipes st->cur_dts to AV_NOPTS_VALUE and resets raw
         * ADTS/MP3 timestamps back to 0! */
        av_frame_unref(context->frame);
        if (context->video_codec != NULL) avcodec_flush_buffers(context->video_codec);
        if (replacement_audio != NULL) {
            avcodec_free_context(&context->audio_codec);
            context->audio_codec = replacement_audio;
        } else if (context->audio_codec != NULL) {
            avcodec_flush_buffers(context->audio_codec);
        }
        context->input_eof = 0;
        context->video_flush_sent = 0;
        context->audio_flush_sent = 0;
        context->video_drained = 0;
        context->audio_drained = 0;
        context->video_packets_read = 0;
        context->audio_packets_read = 0;
        context->nonzero_seeked = (position_us != 0);
        context->video_next_pts_valid = 0;
        if (context->sync_av) {
            context->sync_video_pending = 0;
            context->sync_audio_pending = 0;
            if (context->sync_video_frame != NULL) av_frame_unref(context->sync_video_frame);
            if (context->sync_has_pending_pkt) {
                av_packet_unref(&context->sync_pending_pkt);
                context->sync_has_pending_pkt = 0;
            }
            context->sync_clock_anchored = 0;
            context->sync_clock_anchor_us = 0;
            context->sync_pts_anchor_us = 0;
            context->sync_skip_nonref = 0;
            context->sync_v_in_flight = 0;
            if (context->video_codec != NULL) {
                context->video_codec->skip_frame = AVDISCARD_DEFAULT;
            }
            context->sync_stats.master_clock_us = 0;
            context->sync_stats.last_video_pts_us = (pm_position)-1;
            context->sync_stats.last_av_diff_us = 0;
            context->sync_stats.suggested_wait_ms = 0;
        }
        return PMEDIA_OK;
    }
    if (context->schedule_video || context->schedule_audio || context->schedule_av) {
        if (position_us != 0) return PMEDIA_ERROR_NOT_SEEKABLE;
        return pm_ff_restart_cached(context);
    }
    if (strcmp(context->format->iformat->name, "h264") == 0) {
        if (position_us != 0) return PMEDIA_ERROR_NOT_SEEKABLE;
        return pm_ff_restart_cached(context);
    }
    if (position_us == 0 && context->audio_codec != NULL &&
        context->audio_codec->codec_id == AV_CODEC_ID_AAC)
        return pm_ff_restart_cached(context);
    replacement_audio = NULL;
    /* The pinned native AMR decoders have no flush callback.  Flushing their
     * packet queues leaves prediction/synthesis history from the old position.
     * Prepare a fresh decoder before seeking so an allocation/open failure does
     * not disturb the current decoder or demuxer position. */
    if (context->audio_codec != NULL &&
        (context->audio_codec->codec_id == AV_CODEC_ID_AMR_NB ||
         context->audio_codec->codec_id == AV_CODEC_ID_AMR_WB)) {
        result = pm_ff_open_decoder(context->format, context->audio_stream,
                                    &replacement_audio, NULL, 0);
        if (result != PMEDIA_OK) return result;
    }
    result = av_seek_frame(context->format, -1, (int64_t)position_us,
                           AVSEEK_FLAG_BACKWARD);
    if (result < 0) {
        if (replacement_audio != NULL) avcodec_free_context(&replacement_audio);
        return PMEDIA_ERROR_NOT_SEEKABLE;
    }
    av_frame_unref(context->frame);
    if (context->video_codec != NULL) avcodec_flush_buffers(context->video_codec);
    if (replacement_audio != NULL) {
        avcodec_free_context(&context->audio_codec);
        context->audio_codec = replacement_audio;
    } else if (context->audio_codec != NULL) {
        avcodec_flush_buffers(context->audio_codec);
    }
    context->input_eof = 0;
    context->video_flush_sent = 0;
    context->audio_flush_sent = 0;
    context->video_drained = 0;
    context->audio_drained = 0;
    context->video_packets_read = 0;
    context->audio_packets_read = 0;
    context->nonzero_seeked = (position_us != 0);
    context->video_next_pts_valid = 0;
    if (context->sync_av) {
        context->sync_video_pending = 0;
        context->sync_audio_pending = 0;
        if (context->sync_video_frame != NULL) av_frame_unref(context->sync_video_frame);
        if (context->sync_has_pending_pkt) {
            av_packet_unref(&context->sync_pending_pkt);
            context->sync_has_pending_pkt = 0;
        }
        context->sync_clock_anchored = 0;
        context->sync_clock_anchor_us = 0;
        context->sync_pts_anchor_us = 0;
        context->sync_skip_nonref = 0;
        context->sync_v_in_flight = 0;
        if (context->video_codec != NULL) {
            context->video_codec->skip_frame = AVDISCARD_DEFAULT;
        }
        context->sync_stats.master_clock_us = 0;
        context->sync_stats.last_video_pts_us = (pm_position)-1;
        context->sync_stats.last_av_diff_us = 0;
        context->sync_stats.suggested_wait_ms = 0;
    }
    return PMEDIA_OK;
}
