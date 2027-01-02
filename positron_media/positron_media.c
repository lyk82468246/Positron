#include "positron_media.h"

#include <stdlib.h>
#include <string.h>

#ifdef PMEDIA_HAS_FFMPEG
#include "positron_media_ffmpeg.h"
#endif
#include "pmedia_waveout.h"
#include "positron_accel_loader.h"

#define PMEDIA_INPUT_LIMIT (16 * 1024 * 1024)
#define PMEDIA_READ_CHUNK (32 * 1024)
#define PMEDIA_AUDIO_FRAMES 2048
#define PMEDIA_ERROR_TEXT 256

extern int pmedia_system_probe(void);

typedef struct pm_session_impl {
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_output_callbacks user_output;
    pm_stream_info info;
    pm_capabilities capabilities;
    int backend;
    int paused;
    int stopped;
    int decode_failed;
    int eof_sent;
    int decoder_eof;
    int schedule_video;
    int schedule_audio;
    int schedule_av;
    int audio_waveout;
    int sync_av;
    int volume;
    int muted;
    int waveout_sink_error;
    char waveout_sink_error_text[PMEDIA_ERROR_TEXT];
    pm_sync_stats sync_stats;
    int audio_pending;
    int audio_clock_anchored;
    pm_position audio_clock_anchor_us;
    pm_audio_block pending_audio;
    int clock_valid;
    int resume_clock;
    pm_position last_clock_us;
    pm_position elapsed_us;
    int source_seekable;
    int streaming_io;
    unsigned char *input;
    int input_bytes;
    int audio_data_offset;
    int audio_data_bytes;
    int audio_cursor;
    int audio_total_frames;
    pm_position audio_data_offset_64;
    pm_position audio_data_bytes_64;
    pm_position audio_cursor_64;
    pm_position audio_total_frames_64;
    pm_position stream_file_size;
    int format_tag;
    int block_align;
    int samples_per_block;
    unsigned char *audio_buffer;
    int audio_buffer_bytes;
    unsigned char *stream_chunk_buffer;
    int stream_chunk_capacity;
    int stream_chunk_fill;
    int stream_skip_frames;
    pmedia_waveout *waveout;
    int waveout_active;
    pmedia_waveout_sink *waveout_sink;
    void *ffmpeg;
    int ffmpeg_active;
    char error_text[PMEDIA_ERROR_TEXT];
} pm_session_impl;

static void pm_zero(void *memory, int bytes)
{
    memset(memory, 0, (size_t)bytes);
}

static unsigned int pm_le16(const unsigned char *p)
{
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8);
}

static unsigned long pm_le32(const unsigned char *p)
{
    return (unsigned long)p[0] |
           ((unsigned long)p[1] << 8) |
           ((unsigned long)p[2] << 16) |
           ((unsigned long)p[3] << 24);
}

static int pm_fourcc(const unsigned char *p, char a, char b, char c, char d)
{
    return p[0] == (unsigned char)a && p[1] == (unsigned char)b &&
           p[2] == (unsigned char)c && p[3] == (unsigned char)d;
}

static void pm_set_error(pm_session_impl *session, int error, const char *message)
{
    int length;
    const pm_output_callbacks *cb;

    if (session == NULL) {
        return;
    }
    if (message == NULL) {
        message = "media error";
    }
    length = (int)strlen(message);
    if (length >= PMEDIA_ERROR_TEXT) {
        length = PMEDIA_ERROR_TEXT - 1;
    }
    memcpy(session->error_text, message, (size_t)length);
    session->error_text[length] = '\0';
    cb = session->audio_waveout ? &session->user_output : &session->output;
    if (cb->error != NULL) {
        cb->error(cb->context, error, session->error_text);
    }
    if (cb->event != NULL) {
        cb->event(cb->context, PMEDIA_EVENT_ERROR, error);
    }
}

static void pm_emit(pm_session_impl *session, int event, int value)
{
    const pm_output_callbacks *cb;
    if (session == NULL) return;
    cb = session->audio_waveout ? &session->user_output : &session->output;
    if (cb->event != NULL) {
        cb->event(cb->context, event, value);
    }
}

static int pm_sync_clock_query(void *opaque, pm_position *out_clock_us)
{
    pm_session_impl *session;

    session = (pm_session_impl *)opaque;
    if (session == NULL || out_clock_us == NULL) return 0;
    if (session->audio_waveout && session->waveout_sink != NULL) {
        if (pmedia_waveout_sink_get_clock_us(session->waveout_sink,
                                             out_clock_us) == PMEDIA_OK) {
            return 1;
        }
    }
    return 0;
}

static int pm_waveout_bridge_audio(void *opaque, const pm_audio_block *block)
{
    pm_session_impl *session;
    int cb_res;
    int sink_res;

    session = (pm_session_impl *)opaque;
    if (session == NULL || block == NULL) return -1;
    if (session->sync_av && session->waveout_sink != NULL &&
        !pmedia_waveout_sink_has_free_slot(session->waveout_sink)) {
        return PMEDIA_WOULD_BLOCK;
    }
    cb_res = PMEDIA_OK;
    if (session->user_output.audio != NULL) {
        cb_res = session->user_output.audio(session->user_output.context, block);
        if (cb_res < 0 || cb_res == PMEDIA_WOULD_BLOCK) {
            return cb_res;
        }
    }
    session->waveout_sink_error = 0;
    session->waveout_sink_error_text[0] = '\0';
    sink_res = pmedia_waveout_sink_write(session->waveout_sink, block,
                                         session->volume, session->muted,
                                         session->waveout_sink_error_text,
                                         sizeof(session->waveout_sink_error_text));
    if (sink_res < 0) {
        session->waveout_sink_error = sink_res;
        return -1;
    }
    if (cb_res == PMEDIA_CALLBACK_STOP) {
        (void)pmedia_waveout_sink_pause(session->waveout_sink);
        return PMEDIA_CALLBACK_STOP;
    }
    return PMEDIA_OK;
}

static int pm_waveout_bridge_video(void *opaque, const pm_video_frame *frame)
{
    pm_session_impl *session;
    session = (pm_session_impl *)opaque;
    if (session == NULL) return -1;
    if (session->user_output.video == NULL) return PMEDIA_OK;
    return session->user_output.video(session->user_output.context, frame);
}

static void pm_waveout_bridge_event(void *opaque, int event, int value)
{
    pm_session_impl *session;
    session = (pm_session_impl *)opaque;
    if (session != NULL && session->user_output.event != NULL) {
        session->user_output.event(session->user_output.context, event, value);
    }
}

static void pm_waveout_bridge_error(void *opaque, int error, const char *message)
{
    pm_session_impl *session;
    session = (pm_session_impl *)opaque;
    if (session != NULL && session->user_output.error != NULL) {
        session->user_output.error(session->user_output.context, error, message);
    }
}

static int pm_copy_source(pm_source_callbacks *destination,
                          const pm_source_callbacks *source)
{
    if (destination == NULL || source == NULL || source->read == NULL ||
        (source->size != 0 && source->size < sizeof(*source))) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    pm_zero(destination, (int)sizeof(*destination));
    memcpy(destination, source, sizeof(*destination));
    if (destination->size == 0) {
        destination->size = sizeof(*destination);
    }
    return PMEDIA_OK;
}

static void pm_copy_output(pm_output_callbacks *destination,
                           const pm_output_callbacks *output)
{
    pm_zero(destination, (int)sizeof(*destination));
    if (output != NULL) {
        memcpy(destination, output, sizeof(*destination));
        if (destination->size == 0) {
            destination->size = sizeof(*destination);
        }
    }
}

static int pm_source_seek_start(pm_session_impl *session)
{
    pm_position position;
    int result;

    if (session->source.seek == NULL) {
        session->source_seekable = 0;
        return PMEDIA_OK;
    }
    position = 0;
    result = session->source.seek(session->source.context,
                                  0,
                                  PMEDIA_SEEK_SET,
                                  &position);
    if (result != PMEDIA_OK || position != 0) {
        session->source_seekable = 0;
        return PMEDIA_ERROR_NOT_SEEKABLE;
    }
    session->source_seekable = 1;
    return PMEDIA_OK;
}

static int pm_load_input(pm_session_impl *session)
{
    unsigned char *buffer;
    int capacity;
    int total;
    int result;
    int got;

    result = pm_source_seek_start(session);
    if (result != PMEDIA_OK) {
        pm_set_error(session, result, "source cannot be rewound for media open");
        return result;
    }

    if (session->source.size_callback != NULL) {
        pm_position known_size;
        known_size = -1;
        if (session->source.size_callback(session->source.context, &known_size) == PMEDIA_OK &&
            known_size > (pm_position)PMEDIA_INPUT_LIMIT) {
            pm_set_error(session, PMEDIA_ERROR_LIMIT,
                         "media input exceeds the fixed memory limit");
            return PMEDIA_ERROR_LIMIT;
        }
    }

    capacity = PMEDIA_READ_CHUNK;
    buffer = (unsigned char *)malloc((size_t)capacity);
    if (buffer == NULL) {
        pm_set_error(session, PMEDIA_ERROR_MEMORY, "media input allocation failed");
        return PMEDIA_ERROR_MEMORY;
    }
    total = 0;
    for (;;) {
        if (total == capacity) {
            unsigned char *grown;
            int next_capacity;

            if (capacity >= PMEDIA_INPUT_LIMIT) {
                free(buffer);
                pm_set_error(session, PMEDIA_ERROR_LIMIT,
                             "media input exceeds the fixed memory limit");
                return PMEDIA_ERROR_LIMIT;
            }
            next_capacity = capacity * 2;
            if (next_capacity > PMEDIA_INPUT_LIMIT) {
                next_capacity = PMEDIA_INPUT_LIMIT;
            }
            grown = (unsigned char *)realloc(buffer, (size_t)next_capacity);
            if (grown == NULL) {
                free(buffer);
                pm_set_error(session, PMEDIA_ERROR_MEMORY, "media input growth failed");
                return PMEDIA_ERROR_MEMORY;
            }
            buffer = grown;
            capacity = next_capacity;
        }
        got = 0;
        result = session->source.read(session->source.context,
                                      buffer + total,
                                      capacity - total,
                                      &got);
        if (got < 0 || got > capacity - total) {
            free(buffer);
            pm_set_error(session, PMEDIA_ERROR_IO, "source returned an invalid read length");
            return PMEDIA_ERROR_IO;
        }
        total += got;
        if (result == PMEDIA_WOULD_BLOCK) {
            free(buffer);
            pm_set_error(session, PMEDIA_WOULD_BLOCK, "source would block during open");
            return PMEDIA_WOULD_BLOCK;
        }
        if (result != PMEDIA_OK && result != PMEDIA_EOF) {
            free(buffer);
            pm_set_error(session, PMEDIA_ERROR_IO, "source read failed during open");
            return PMEDIA_ERROR_IO;
        }
        if (result == PMEDIA_OK && got == 0) {
            free(buffer);
            pm_set_error(session, PMEDIA_WOULD_BLOCK, "source made no progress during open");
            return PMEDIA_WOULD_BLOCK;
        }
        if (result == PMEDIA_EOF) {
            break;
        }
    }
    session->input = buffer;
    session->input_bytes = total;
    return PMEDIA_OK;
}

static int pm_find_riff_chunk(const unsigned char *data,
                              int bytes,
                              const char *fourcc,
                              int *out_offset,
                              int *out_size)
{
    int offset;
    unsigned long chunk_size;

    if (bytes < 12 || !pm_fourcc(data, 'R', 'I', 'F', 'F')) {
        return PMEDIA_ERROR_FORMAT;
    }
    offset = 12;
    while (offset + 8 <= bytes) {
        if (data[offset] == (unsigned char)fourcc[0] &&
            data[offset + 1] == (unsigned char)fourcc[1] &&
            data[offset + 2] == (unsigned char)fourcc[2] &&
            data[offset + 3] == (unsigned char)fourcc[3]) {
            chunk_size = pm_le32(data + offset + 4);
            if (chunk_size > (unsigned long)(bytes - offset - 8)) {
                return PMEDIA_ERROR_FORMAT;
            }
            *out_offset = offset + 8;
            *out_size = (int)chunk_size;
            return PMEDIA_OK;
        }
        chunk_size = pm_le32(data + offset + 4);
        if (chunk_size > (unsigned long)(bytes - offset - 8)) {
            return PMEDIA_ERROR_FORMAT;
        }
        offset += 8 + (int)chunk_size + ((chunk_size & 1UL) != 0 ? 1 : 0);
    }
    return PMEDIA_ERROR_FORMAT;
}

static int pm_parse_wav(pm_session_impl *session)
{
    int fmt_offset;
    int fmt_bytes;
    int data_offset;
    int data_bytes;
    unsigned int channels;
    unsigned int rate;
    unsigned int bits;
    unsigned int block_align;
    unsigned int samples_per_block;
    unsigned int tag;
    unsigned long riff_size;
    unsigned long fact_frames;
    unsigned long chunk_bytes;
    int riff_bytes;
    int fact_offset;
    int fact_bytes;
    int offset;
    int channel;

    if (session->input_bytes < 12 ||
        !pm_fourcc(session->input, 'R', 'I', 'F', 'F') ||
        !pm_fourcc(session->input + 8, 'W', 'A', 'V', 'E')) {
        return PMEDIA_ERROR_FORMAT;
    }
    riff_size = pm_le32(session->input + 4);
    if (riff_size < 4 || riff_size > (unsigned long)(session->input_bytes - 8))
        return PMEDIA_ERROR_FORMAT;
    riff_bytes = (int)riff_size + 8;
    if (pm_find_riff_chunk(session->input, riff_bytes, "fmt ",
                           &fmt_offset, &fmt_bytes) != PMEDIA_OK ||
        fmt_bytes < 16 ||
        pm_find_riff_chunk(session->input, riff_bytes, "data",
                           &data_offset, &data_bytes) != PMEDIA_OK) {
        return PMEDIA_ERROR_FORMAT;
    }
    tag = pm_le16(session->input + fmt_offset);
    channels = pm_le16(session->input + fmt_offset + 2);
    rate = pm_le32(session->input + fmt_offset + 4);
    block_align = pm_le16(session->input + fmt_offset + 12);
    bits = pm_le16(session->input + fmt_offset + 14);
    samples_per_block = 0;
    if (tag == 0x0011U && fmt_bytes >= 20) {
        samples_per_block = pm_le16(session->input + fmt_offset + 18);
    }
    if ((tag != 1U && tag != 0x0011U) || channels == 0 || channels > 2 ||
        rate == 0 || block_align == 0 || data_bytes <= 0) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if (tag == 1U && (bits != 8U && bits != 16U)) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if (tag == 1U && (block_align != channels * (bits / 8U) ||
        data_bytes % (int)block_align != 0 || rate > 2147483647UL)) {
        return PMEDIA_ERROR_FORMAT;
    }
    if (tag == 0x0011U) {
        /* This bounded decoder accepts complete 4-bit WAV IMA blocks.  Stereo
         * payload consists of alternating four-byte groups per channel. */
        if (bits != 4U || fmt_bytes < 20 || rate > 2147483647UL ||
            pm_le16(session->input + fmt_offset + 16) < 2U ||
            pm_le16(session->input + fmt_offset + 16) > (unsigned int)(fmt_bytes - 18) ||
            block_align < channels * 4U ||
            (block_align - channels * 4U) % (channels * 4U) != 0 ||
            samples_per_block != 1U + (block_align - channels * 4U) * 2U / channels ||
            data_bytes % (int)block_align != 0) return PMEDIA_ERROR_FORMAT;
        if (samples_per_block > PMEDIA_AUDIO_FRAMES) return PMEDIA_ERROR_LIMIT;
        /* Distinguish an absent optional fact from a damaged RIFF walk, even
         * when the bad chunk follows data (which the required searches stop at). */
        offset = 12;
        while (offset < riff_bytes) {
            if (riff_bytes - offset < 8) return PMEDIA_ERROR_FORMAT;
            chunk_bytes = pm_le32(session->input + offset + 4);
            if (chunk_bytes > (unsigned long)(riff_bytes - offset - 8))
                return PMEDIA_ERROR_FORMAT;
            offset += 8 + (int)chunk_bytes;
            if (chunk_bytes & 1UL) {
                if (offset >= riff_bytes) return PMEDIA_ERROR_FORMAT;
                offset++;
            }
        }
        for (offset = data_offset; offset < data_offset + data_bytes; offset += block_align) {
            for (channel = 0; channel < (int)channels; channel++) {
                if (session->input[offset + channel * 4 + 2] > 88 ||
                    session->input[offset + channel * 4 + 3] != 0)
                    return PMEDIA_ERROR_FORMAT;
            }
        }
    }

    session->format_tag = (int)tag;
    session->block_align = (int)block_align;
    session->samples_per_block = (int)samples_per_block;
    session->audio_data_offset = data_offset;
    session->audio_data_bytes = data_bytes;
    session->info.container = PMEDIA_CONTAINER_WAV;
    session->info.audio_codec = tag == 1U ? PMEDIA_CODEC_PCM : PMEDIA_CODEC_IMA_ADPCM;
    session->info.has_audio = 1;
    session->info.sample_rate = (int)rate;
    session->info.channels = (int)channels;
    session->info.bits_per_sample = (int)bits;
    session->info.file_size = session->input_bytes;
    if (tag == 1U) {
        session->audio_total_frames = data_bytes / (int)(channels * (bits / 8U));
    } else {
        session->audio_total_frames =
            (data_bytes / (int)block_align) * (int)samples_per_block;
        if (pm_find_riff_chunk(session->input, riff_bytes, "fact",
                              &fact_offset, &fact_bytes) == PMEDIA_OK) {
            if (fact_bytes < 4) return PMEDIA_ERROR_FORMAT;
            fact_frames = pm_le32(session->input + fact_offset);
            if (fact_frames == 0 || fact_frames > (unsigned long)session->audio_total_frames)
                return PMEDIA_ERROR_FORMAT;
            session->audio_total_frames = (int)fact_frames;
        }
    }
    session->info.duration_us =
        ((__int64)session->audio_total_frames * (__int64)1000000) / (__int64)rate;
    return PMEDIA_OK;
}

static int pm_is_adts(const unsigned char *data, int bytes)
{
    return bytes >= 2 && data[0] == 0xff && (data[1] & 0xf6) == 0xf0;
}

static void pm_set_masks(pm_session_impl *session)
{
    unsigned int container_bit;
    unsigned int codec_bit;

    container_bit = session->info.container > 0 && session->info.container < 31 ?
                    1U << (session->info.container - 1) : 0;
    codec_bit = session->info.audio_codec > 0 && session->info.audio_codec < 31 ?
                1U << (session->info.audio_codec - 1) : 0;
    if (session->info.video_codec > 0 && session->info.video_codec < 31) {
        codec_bit |= 1U << (session->info.video_codec - 1);
    }
    session->capabilities.container_mask = container_bit;
    session->capabilities.codec_mask = codec_bit;
}

static int pm_parse_input(pm_session_impl *session)
{
    int result;

    pm_zero(&session->info, (int)sizeof(session->info));
    session->info.size = sizeof(session->info);
    if (session->input_bytes >= 12 &&
        pm_fourcc(session->input, 'R', 'I', 'F', 'F') &&
        pm_fourcc(session->input + 8, 'W', 'A', 'V', 'E')) {
        result = pm_parse_wav(session);
        if (result != PMEDIA_OK) {
            return result;
        }
    } else if (session->input_bytes >= 12 &&
               pm_fourcc(session->input, 'R', 'I', 'F', 'F') &&
               pm_fourcc(session->input + 8, 'A', 'V', 'I', ' ')) {
        session->info.container = PMEDIA_CONTAINER_AVI;
        session->info.file_size = session->input_bytes;
    } else if (session->input_bytes >= 8 &&
               (pm_fourcc(session->input + 4, 'f', 't', 'y', 'p') ||
                pm_fourcc(session->input + 4, 's', 't', 'y', 'p'))) {
        session->info.container = PMEDIA_CONTAINER_MP4;
        session->info.file_size = session->input_bytes;
    } else if (session->input_bytes >= 4 &&
               pm_fourcc(session->input, 'F', 'L', 'V', 1)) {
        session->info.container = PMEDIA_CONTAINER_FLV;
        session->info.file_size = session->input_bytes;
    } else if (session->input_bytes >= 5 &&
               pm_fourcc(session->input, '#', '!', 'A', 'M') &&
               (session->input[4] == '\n' || session->input[4] == 'W')) {
        session->info.container = PMEDIA_CONTAINER_AMR;
        session->info.audio_codec = PMEDIA_CODEC_AMR_NB;
        session->info.has_audio = 1;
        session->info.file_size = session->input_bytes;
    } else if (pm_is_adts(session->input, session->input_bytes)) {
        session->info.container = PMEDIA_CONTAINER_RAW;
        session->info.audio_codec = PMEDIA_CODEC_AAC_LC;
        session->info.has_audio = 1;
        session->info.file_size = session->input_bytes;
    } else if (session->input_bytes >= 4 &&
               session->input[0] == 0 && session->input[1] == 0 &&
               session->input[2] == 1 && session->input[3] == 0x67) {
        session->info.container = PMEDIA_CONTAINER_RAW;
        session->info.video_codec = PMEDIA_CODEC_H264;
        session->info.has_video = 1;
        session->info.file_size = session->input_bytes;
    } else if (session->input_bytes >= 189 &&
               ((session->input[0] == 0 && session->input[1] == 0 &&
                 session->input[2] == 1 && session->input[3] == 0xba) ||
                (session->input[0] == 0x47 && session->input[188] == 0x47))) {
        session->info.container = session->input[0] == 0x47 ?
                                  PMEDIA_CONTAINER_MPEG_TS : PMEDIA_CONTAINER_MPEG_PS;
        session->info.file_size = session->input_bytes;
    } else if (session->input_bytes >= 3 &&
               pm_fourcc(session->input, 'I', 'D', '3', 0)) {
        session->info.container = PMEDIA_CONTAINER_RAW;
        session->info.audio_codec = PMEDIA_CODEC_MP3;
        session->info.has_audio = 1;
        session->info.file_size = session->input_bytes;
    } else {
        return PMEDIA_ERROR_FORMAT;
    }

    pm_zero(&session->capabilities, (int)sizeof(session->capabilities));
    session->capabilities.size = sizeof(session->capabilities);
    session->capabilities.abi_version = PMEDIA_ABI_VERSION;
    session->capabilities.native_graph_available = pmedia_system_probe();
    session->capabilities.native_callback_source_available = 0;
    session->capabilities.soft_audio_available =
        session->info.container == PMEDIA_CONTAINER_WAV && session->info.has_audio;
    session->capabilities.soft_video_available = 0;
    /* The current soft paths retain a bounded memory copy, so they do not
     * require a seekable host source.  Native graph playback will advertise
     * its own requirement when a callback-backed source filter is added. */
    session->capabilities.requires_seek = 0;
    session->capabilities.max_video_width = 640;
    session->capabilities.max_video_height = 480;
    pm_set_masks(session);
    return PMEDIA_OK;
}

static int pm_probe_source(const pm_source_callbacks *source,
                           pm_probe_info *out_info)
{
    pm_session_impl probe;
    pm_position original_position;
    pm_position restored_position;
    int restore_position;
    int result;

    pm_zero(&probe, (int)sizeof(probe));
    result = pm_copy_source(&probe.source, source);
    if (result != PMEDIA_OK) {
        return result;
    }
    original_position = 0;
    restore_position = source->tell != NULL &&
                      source->tell(source->context, &original_position) == PMEDIA_OK;
    pm_copy_output(&probe.output, NULL);
    result = pm_load_input(&probe);
    if (result == PMEDIA_OK) {
        result = pm_parse_input(&probe);
    }
#ifdef PMEDIA_HAS_FFMPEG
    if (probe.input != NULL &&
        !((result == PMEDIA_ERROR_FORMAT || result == PMEDIA_ERROR_LIMIT) && probe.input_bytes >= 12 &&
          pm_fourcc(probe.input, 'R', 'I', 'F', 'F') &&
          pm_fourcc(probe.input + 8, 'W', 'A', 'V', 'E')) &&
        (result != PMEDIA_OK || probe.info.container != PMEDIA_CONTAINER_WAV)) {
        pm_stream_info ff_info;
        pm_capabilities ff_capabilities;
        char ff_error[PMEDIA_ERROR_TEXT];
        int ff_result;

        pm_zero(&ff_info, (int)sizeof(ff_info));
        pm_zero(&ff_capabilities, (int)sizeof(ff_capabilities));
        pm_zero(ff_error, (int)sizeof(ff_error));
        ff_result = pmedia_ffmpeg_probe(probe.input, probe.input_bytes,
                                        &ff_info, &ff_capabilities,
                                        ff_error, sizeof(ff_error));
        result = ff_result;
        if (ff_result == PMEDIA_OK) {
            memcpy(&probe.info, &ff_info, sizeof(ff_info));
            memcpy(&probe.capabilities, &ff_capabilities,
                   sizeof(ff_capabilities));
            result = PMEDIA_OK;
        }
    }
#endif
    if (probe.input != NULL) {
        free(probe.input);
    }
    if (restore_position && source->seek != NULL) {
        restored_position = original_position;
        if (source->seek(source->context, original_position, PMEDIA_SEEK_SET,
                         &restored_position) != PMEDIA_OK ||
            restored_position != original_position) {
            result = PMEDIA_ERROR_NOT_SEEKABLE;
        }
    }
    if (result == PMEDIA_OK && out_info != NULL) {
        pm_zero(out_info, (int)sizeof(*out_info));
        out_info->size = sizeof(*out_info);
        memcpy(&out_info->stream, &probe.info, sizeof(probe.info));
        memcpy(&out_info->capabilities, &probe.capabilities, sizeof(probe.capabilities));
    }
    return result;
}

static int pm_ima_clip(int value)
{
    if (value < -32768) {
        return -32768;
    }
    if (value > 32767) {
        return 32767;
    }
    return value;
}

static int pm_decode_ima_block(pm_session_impl *session,
                               const unsigned char *block,
                               int block_bytes,
                               short *output,
                               int output_capacity_frames)
{
    static const int index_table[16] = {
        -1, -1, -1, -1, 2, 4, 6, 8,
        -1, -1, -1, -1, 2, 4, 6, 8
    };
    static const int step_table[89] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28,
        31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
        118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337,
        371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
        1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749,
        3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132,
        7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
        18500, 20350, 22385, 24623, 27086, 29794, 32767
    };
    int channels;
    int header_bytes;
    int bytes_per_channel;
    int channel;
    int i;
    int nibble;
    int step;
    int difference;
    int predictor[2];
    int index[2];
    int sample;
    int frames;

    channels = session->info.channels;
    header_bytes = channels * 4;
    if (channels < 1 || channels > 2 || block_bytes < header_bytes ||
        session->block_align < header_bytes || output_capacity_frames < 1) {
        return PMEDIA_ERROR_FORMAT;
    }
    bytes_per_channel = (block_bytes - header_bytes) / channels;
    frames = 1 + bytes_per_channel * 2;
    if (frames != session->samples_per_block) return PMEDIA_ERROR_FORMAT;
    if (frames > output_capacity_frames) return PMEDIA_ERROR_LIMIT;
    for (channel = 0; channel < channels; channel++) {
        predictor[channel] = (short)pm_le16(block + channel * 4);
        index[channel] = block[channel * 4 + 2];
        if (index[channel] > 88 || block[channel * 4 + 3] != 0)
            return PMEDIA_ERROR_FORMAT;
        output[channel] = (short)predictor[channel];
    }
    for (i = 1; i < frames; i++) {
        for (channel = 0; channel < channels; channel++) {
            int byte_index;
            int channel_nibble;

            byte_index = (i - 1) / 2;
            channel_nibble = (i - 1) & 1;
            nibble = block[header_bytes + (byte_index / 4) * channels * 4 +
                           channel * 4 + byte_index % 4];
            if (channel_nibble == 0) {
                nibble &= 0x0f;
            } else {
                nibble >>= 4;
            }
            sample = predictor[channel];
            step = step_table[index[channel]];
            difference = ((2 * (nibble & 7) + 1) * step) >> 3;
            if (nibble & 8) sample -= difference;
            else sample += difference;
            sample = pm_ima_clip(sample);
            predictor[channel] = sample;
            output[i * channels + channel] = (short)sample;
            index[channel] += index_table[nibble];
            if (index[channel] < 0) index[channel] = 0;
            if (index[channel] > 88) index[channel] = 88;
        }
    }
    return frames;
}

static int pm_deliver_pcm(pm_session_impl *session)
{
    int result;
    pm_audio_block *block;
    block = &session->pending_audio;
    if (!session->audio_clock_anchored) {
        session->audio_clock_anchor_us = session->elapsed_us;
        session->audio_clock_anchored = 1;
    }
    if (block->pts_us > session->elapsed_us - session->audio_clock_anchor_us)
        return PMEDIA_WOULD_BLOCK;
    result = session->output.audio(session->output.context, block);
    if (result == PMEDIA_WOULD_BLOCK) return PMEDIA_WOULD_BLOCK;
    if (result < 0) {
        session->decode_failed = 1;
        pm_set_error(session, PMEDIA_ERROR_CALLBACK, "audio callback failed");
        return PMEDIA_ERROR_CALLBACK;
    }
    session->audio_cursor += block->samples;
    session->audio_pending = 0;
    if (result == PMEDIA_CALLBACK_STOP) session->paused = 1;
    return PMEDIA_OK;
}

static int pm_output_pcm(pm_session_impl *session, int frames)
{
    const unsigned char *input;
    int channels;
    int bits;
    int frame_bytes;
    int i;
    int channel;
    short *samples;
    pm_audio_block block;
    int callback_result;

    channels = session->info.channels;
    bits = session->info.bits_per_sample;
    samples = (short *)session->audio_buffer;
    input = session->input + session->audio_data_offset +
            session->audio_cursor * channels * (bits / 8);
    frame_bytes = channels * (bits / 8);
    if (session->format_tag == 1) {
        if (bits == 16) {
            memcpy(samples, input, (size_t)(frames * frame_bytes));
        } else {
            for (i = 0; i < frames; i++) {
                for (channel = 0; channel < channels; channel++) {
                    samples[i * channels + channel] =
                        (short)(((int)input[i * frame_bytes + channel] - 128) * 256);
                }
            }
        }
    } else {
        int block_offset;
        int block_bytes;
        int skip_frames;
        int decoded_frames;
        block_offset = session->audio_data_offset +
                       (session->audio_cursor / session->samples_per_block) * session->block_align;
        block_bytes = session->block_align;
        if (block_offset + block_bytes > session->audio_data_offset + session->audio_data_bytes) {
            block_bytes = session->audio_data_offset + session->audio_data_bytes - block_offset;
        }
        decoded_frames = pm_decode_ima_block(session, session->input + block_offset,
                                             block_bytes, samples, PMEDIA_AUDIO_FRAMES);
        if (decoded_frames < 1) return decoded_frames;
        skip_frames = session->audio_cursor % session->samples_per_block;
        if (frames > decoded_frames - skip_frames) frames = decoded_frames - skip_frames;
        if (skip_frames > 0)
            memmove(samples, samples + skip_frames * channels,
                    (size_t)(frames * channels * sizeof(short)));
    }
    pm_zero(&block, (int)sizeof(block));
    block.size = sizeof(block);
    block.data = session->audio_buffer;
    block.bytes = frames * channels * (int)sizeof(short);
    block.samples = frames;
    block.sample_rate = session->info.sample_rate;
    block.channels = channels;
    block.pts_us = ((__int64)session->audio_cursor * (__int64)1000000) /
                   (__int64)session->info.sample_rate;
    block.duration_us = ((__int64)frames * (__int64)1000000) /
                        (__int64)session->info.sample_rate;
    if (session->schedule_audio) {
        session->pending_audio = block;
        session->audio_pending = 1;
        return pm_deliver_pcm(session);
    }
    if (session->output.audio != NULL) {
        callback_result = session->output.audio(session->output.context, &block);
        if (callback_result < 0) {
            pm_set_error(session, PMEDIA_ERROR_CALLBACK, "audio callback failed");
            return PMEDIA_ERROR_CALLBACK;
        }
        if (callback_result == PMEDIA_CALLBACK_STOP) {
            session->paused = 1;
        }
    }
    session->audio_cursor += frames;
    if (session->audio_cursor > session->audio_total_frames) {
        session->audio_cursor = session->audio_total_frames;
    }
    return PMEDIA_OK;
}

static int pm_stream_read_exact(const pm_source_callbacks *source,
                                unsigned char *dst,
                                int bytes,
                                pm_position *io_pos)
{
    int filled;
    int got;
    int result;

    filled = 0;
    while (filled < bytes) {
        got = 0;
        result = source->read(source->context, dst + filled, bytes - filled, &got);
        if (got < 0 || got > bytes - filled) {
            return PMEDIA_ERROR_IO;
        }
        filled += got;
        if (io_pos != NULL) *io_pos += got;
        if (result == PMEDIA_WOULD_BLOCK || (result == PMEDIA_OK && got == 0)) {
            return PMEDIA_WOULD_BLOCK;
        }
        if (result != PMEDIA_OK && result != PMEDIA_EOF) {
            return PMEDIA_ERROR_IO;
        }
        if (result == PMEDIA_EOF && filled < bytes) {
            return PMEDIA_ERROR_FORMAT;
        }
    }
    return PMEDIA_OK;
}

static int pm_stream_skip_bytes(const pm_source_callbacks *source,
                                int seekable,
                                pm_position bytes,
                                pm_position *io_pos)
{
    unsigned char scratch[4096];
    pm_position target;
    pm_position actual;
    pm_position left;
    int chunk;
    int result;

    if (bytes <= 0) return PMEDIA_OK;
    if (seekable && source->seek != NULL) {
        target = *io_pos + bytes;
        actual = 0;
        result = source->seek(source->context, target, PMEDIA_SEEK_SET, &actual);
        if (result != PMEDIA_OK || actual != target) {
            return PMEDIA_ERROR_NOT_SEEKABLE;
        }
        *io_pos = target;
        return PMEDIA_OK;
    }
    if (bytes > (pm_position)(256 * 1024)) {
        return PMEDIA_ERROR_LIMIT;
    }
    left = bytes;
    while (left > 0) {
        chunk = left > (pm_position)sizeof(scratch) ? (int)sizeof(scratch) : (int)left;
        result = pm_stream_read_exact(source, scratch, chunk, io_pos);
        if (result != PMEDIA_OK) return result;
        left -= chunk;
    }
    return PMEDIA_OK;
}

static int pm_parse_wav_streaming(pm_session_impl *session, int probe_only)
{
    unsigned char header[12];
    unsigned char chunk_hdr[8];
    unsigned char fmt_buf[64];
    unsigned char fact_buf[4];
    unsigned long riff_size;
    unsigned long chunk_size;
    unsigned long fact_frames;
    unsigned int tag;
    unsigned int channels;
    unsigned int rate;
    unsigned int block_align;
    unsigned int bits;
    unsigned int samples_per_block;
    pm_position pos;
    pm_position riff_end;
    pm_position data_offset;
    pm_position data_bytes;
    pm_position file_size;
    pm_position actual;
    int have_fmt;
    int have_data;
    int have_fact;
    int chunks_seen;
    int fmt_bytes;
    int result;
    pm_position skip;

    pm_zero(&session->info, (int)sizeof(session->info));
    session->info.size = sizeof(session->info);
    result = pm_source_seek_start(session);
    if (result != PMEDIA_OK) return result;

    file_size = (pm_position)-1;
    if (session->source.size_callback != NULL) {
        pm_position sz;
        sz = -1;
        if (session->source.size_callback(session->source.context, &sz) == PMEDIA_OK && sz >= 0) {
            file_size = sz;
        }
    } else if (session->source_seekable && session->source.seek != NULL) {
        pm_position end_pos;
        end_pos = 0;
        if (session->source.seek(session->source.context, 0, PMEDIA_SEEK_END, &end_pos) == PMEDIA_OK &&
            end_pos >= 0) {
            actual = 0;
            if (session->source.seek(session->source.context, 0, PMEDIA_SEEK_SET, &actual) != PMEDIA_OK ||
                actual != 0) {
                return PMEDIA_ERROR_NOT_SEEKABLE;
            }
            file_size = end_pos;
        }
    }
    session->stream_file_size = file_size;

    pos = 0;
    result = pm_stream_read_exact(&session->source, header, 12, &pos);
    if (result != PMEDIA_OK) return result;
    if (!pm_fourcc(header, 'R', 'I', 'F', 'F') ||
        !pm_fourcc(header + 8, 'W', 'A', 'V', 'E')) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    session->info.container = PMEDIA_CONTAINER_WAV;
    riff_size = pm_le32(header + 4);
    if (riff_size < 4) return PMEDIA_ERROR_FORMAT;
    riff_end = (pm_position)riff_size + 8;
    if (file_size >= 0 && riff_end > file_size) {
        return PMEDIA_ERROR_FORMAT;
    }

    have_fmt = 0;
    have_data = 0;
    have_fact = 0;
    fact_frames = 0;
    tag = 0;
    channels = 0;
    rate = 0;
    block_align = 0;
    bits = 0;
    samples_per_block = 0;
    data_offset = 0;
    data_bytes = 0;
    fmt_bytes = 0;
    chunks_seen = 0;

    while (pos < riff_end && chunks_seen < 64) {
        if (riff_end - pos < 8) return PMEDIA_ERROR_FORMAT;
        result = pm_stream_read_exact(&session->source, chunk_hdr, 8, &pos);
        if (result != PMEDIA_OK) return result;
        chunk_size = pm_le32(chunk_hdr + 4);
        if ((pm_position)chunk_size > riff_end - pos) {
            return PMEDIA_ERROR_FORMAT;
        }
        chunks_seen++;
        if (pm_fourcc(chunk_hdr, 'f', 'm', 't', ' ')) {
            int read_len;
            if (chunk_size < 16 || chunk_size > 4096) return PMEDIA_ERROR_FORMAT;
            read_len = chunk_size > (unsigned long)sizeof(fmt_buf) ?
                       (int)sizeof(fmt_buf) : (int)chunk_size;
            result = pm_stream_read_exact(&session->source, fmt_buf, read_len, &pos);
            if (result != PMEDIA_OK) return result;
            if (chunk_size > (unsigned long)read_len) {
                result = pm_stream_skip_bytes(&session->source, session->source_seekable,
                                              (pm_position)chunk_size - read_len, &pos);
                if (result != PMEDIA_OK) return result;
            }
            fmt_bytes = (int)chunk_size;
            tag = pm_le16(fmt_buf);
            channels = pm_le16(fmt_buf + 2);
            rate = pm_le32(fmt_buf + 4);
            block_align = pm_le16(fmt_buf + 12);
            bits = pm_le16(fmt_buf + 14);
            samples_per_block = (tag == 0x0011U && read_len >= 20) ? pm_le16(fmt_buf + 18) : 0;
            have_fmt = 1;
        } else if (pm_fourcc(chunk_hdr, 'f', 'a', 'c', 't')) {
            if (chunk_size < 4 || chunk_size > 4096) return PMEDIA_ERROR_FORMAT;
            result = pm_stream_read_exact(&session->source, fact_buf, 4, &pos);
            if (result != PMEDIA_OK) return result;
            if (chunk_size > 4) {
                result = pm_stream_skip_bytes(&session->source, session->source_seekable,
                                              (pm_position)chunk_size - 4, &pos);
                if (result != PMEDIA_OK) return result;
            }
            fact_frames = pm_le32(fact_buf);
            have_fact = 1;
        } else if (pm_fourcc(chunk_hdr, 'd', 'a', 't', 'a')) {
            data_offset = pos;
            data_bytes = (pm_position)chunk_size;
            have_data = 1;
            if (!session->source_seekable) {
                /* Cannot rewind past data on a forward-only stream. */
                break;
            }
            result = pm_stream_skip_bytes(&session->source, 1, data_bytes, &pos);
            if (result != PMEDIA_OK) return result;
        } else {
            result = pm_stream_skip_bytes(&session->source, session->source_seekable,
                                          (pm_position)chunk_size, &pos);
            if (result != PMEDIA_OK) return result;
        }
        if ((chunk_size & 1UL) != 0) {
            if (pos >= riff_end) return PMEDIA_ERROR_FORMAT;
            skip = 1;
            result = pm_stream_skip_bytes(&session->source, session->source_seekable, skip, &pos);
            if (result != PMEDIA_OK) return result;
        }
    }

    if (!have_fmt || !have_data) return PMEDIA_ERROR_FORMAT;
    if ((tag != 1U && tag != 0x0011U) || channels == 0 || channels > 2 ||
        rate == 0 || block_align == 0 || data_bytes <= 0) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if (tag == 1U && (bits != 8U && bits != 16U)) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if (tag == 1U && (block_align != channels * (bits / 8U) ||
        (data_bytes % (pm_position)block_align) != 0 || rate > 2147483647UL)) {
        return PMEDIA_ERROR_FORMAT;
    }
    if (tag == 0x0011U) {
        if (bits != 4U || fmt_bytes < 20 || rate > 2147483647UL ||
            pm_le16(fmt_buf + 16) < 2U ||
            pm_le16(fmt_buf + 16) > (unsigned int)(fmt_bytes - 18) ||
            block_align < channels * 4U ||
            (block_align - channels * 4U) % (channels * 4U) != 0 ||
            samples_per_block != 1U + (block_align - channels * 4U) * 2U / channels ||
            (data_bytes % (pm_position)block_align) != 0) {
            return PMEDIA_ERROR_FORMAT;
        }
        if (samples_per_block > PMEDIA_AUDIO_FRAMES) return PMEDIA_ERROR_LIMIT;
    }

    session->format_tag = (int)tag;
    session->block_align = (int)block_align;
    session->samples_per_block = (int)samples_per_block;
    session->audio_data_offset_64 = data_offset;
    session->audio_data_bytes_64 = data_bytes;
    session->audio_cursor_64 = 0;
    session->info.container = PMEDIA_CONTAINER_WAV;
    session->info.audio_codec = tag == 1U ? PMEDIA_CODEC_PCM : PMEDIA_CODEC_IMA_ADPCM;
    session->info.has_audio = 1;
    session->info.sample_rate = (int)rate;
    session->info.channels = (int)channels;
    session->info.bits_per_sample = (int)bits;
    session->info.file_size = file_size >= 0 ? file_size : riff_end;
    if (tag == 1U) {
        session->audio_total_frames_64 = data_bytes / (pm_position)(channels * (bits / 8U));
    } else {
        session->audio_total_frames_64 =
            (data_bytes / (pm_position)block_align) * (pm_position)samples_per_block;
        if (have_fact) {
            if (fact_frames == 0 || (pm_position)fact_frames > session->audio_total_frames_64) {
                return PMEDIA_ERROR_FORMAT;
            }
            session->audio_total_frames_64 = (pm_position)fact_frames;
        }
    }
    session->info.duration_us =
        (session->audio_total_frames_64 * (__int64)1000000) / (__int64)rate;

    pm_zero(&session->capabilities, (int)sizeof(session->capabilities));
    session->capabilities.size = sizeof(session->capabilities);
    session->capabilities.abi_version = PMEDIA_ABI_VERSION;
    session->capabilities.native_graph_available = pmedia_system_probe();
    session->capabilities.native_callback_source_available = 0;
    session->capabilities.soft_audio_available = 1;
    session->capabilities.soft_video_available = 0;
    session->capabilities.requires_seek = 0;
    session->capabilities.max_video_width = 640;
    session->capabilities.max_video_height = 480;
    pm_set_masks(session);

    if (!probe_only && session->source_seekable && session->source.seek != NULL) {
        actual = 0;
        result = session->source.seek(session->source.context, data_offset,
                                      PMEDIA_SEEK_SET, &actual);
        if (result != PMEDIA_OK || actual != data_offset) {
            return PMEDIA_ERROR_NOT_SEEKABLE;
        }
    }
    return PMEDIA_OK;
}

static int pm_probe_source_streaming(const pm_source_callbacks *source,
                                     pm_probe_info *out_info)
{
    pm_session_impl probe;
    pm_position original_position;
    pm_position restored_position;
    int restore_position;
    int result;
    int try_wav;

    pm_zero(&probe, (int)sizeof(probe));
    result = pm_copy_source(&probe.source, source);
    if (result != PMEDIA_OK) return result;
    original_position = 0;
    restore_position = source->tell != NULL &&
                       source->tell(source->context, &original_position) == PMEDIA_OK;
    pm_copy_output(&probe.output, NULL);

    /* On forward-only sources with FFmpeg compiled in, let FFmpeg probe directly
     * so we never consume the first 12 bytes without a way to rewind. */
#ifdef PMEDIA_HAS_FFMPEG
    try_wav = (source->seek != NULL);
#else
    try_wav = 1;
#endif
    result = PMEDIA_ERROR_UNSUPPORTED;
    if (try_wav) {
        result = pm_parse_wav_streaming(&probe, 1);
    }
#ifdef PMEDIA_HAS_FFMPEG
    if (result == PMEDIA_ERROR_UNSUPPORTED && probe.info.container != PMEDIA_CONTAINER_WAV) {
        pm_stream_info ff_info;
        pm_capabilities ff_capabilities;
        char ff_error[PMEDIA_ERROR_TEXT];
        int ff_result;

        pm_zero(&ff_info, (int)sizeof(ff_info));
        pm_zero(&ff_capabilities, (int)sizeof(ff_capabilities));
        pm_zero(ff_error, (int)sizeof(ff_error));
        ff_result = pmedia_ffmpeg_probe_streaming(&probe.source,
                                                  &ff_info, &ff_capabilities,
                                                  ff_error, sizeof(ff_error));
        result = ff_result;
        if (ff_result == PMEDIA_OK) {
            memcpy(&probe.info, &ff_info, sizeof(ff_info));
            memcpy(&probe.capabilities, &ff_capabilities, sizeof(ff_capabilities));
        }
    }
#endif
    if (restore_position && source->seek != NULL) {
        restored_position = original_position;
        if (source->seek(source->context, original_position, PMEDIA_SEEK_SET,
                         &restored_position) != PMEDIA_OK ||
            restored_position != original_position) {
            result = PMEDIA_ERROR_NOT_SEEKABLE;
        }
    }
    if (result == PMEDIA_OK && out_info != NULL) {
        pm_zero(out_info, (int)sizeof(*out_info));
        out_info->size = sizeof(*out_info);
        memcpy(&out_info->stream, &probe.info, sizeof(probe.info));
        memcpy(&out_info->capabilities, &probe.capabilities, sizeof(probe.capabilities));
    }
    return result;
}

static void pm_free_failed_session(pm_session_impl *session)
{
    if (session == NULL) return;
    if (session->waveout_sink != NULL) {
        pmedia_waveout_sink_close(session->waveout_sink);
        session->waveout_sink = NULL;
    }
    if (session->stream_chunk_buffer != NULL) free(session->stream_chunk_buffer);
    if (session->audio_buffer != NULL) free(session->audio_buffer);
    if (session->input != NULL) free(session->input);
    free(session);
}

static int pm_pump_wav_streaming(pm_session_impl *session)
{
    pm_position remaining;
    int frames;
    int channels;
    int bits;
    int frame_bytes;
    int need_bytes;
    int got;
    int read_res;
    int i;
    int channel;
    short *samples;
    pm_audio_block block;
    int callback_result;

    remaining = session->audio_total_frames_64 - session->audio_cursor_64;
    if (remaining <= 0) {
        if (session->audio_waveout && session->waveout_sink != NULL) {
            (void)pmedia_waveout_sink_flush(session->waveout_sink,
                                            session->waveout_sink_error_text,
                                            sizeof(session->waveout_sink_error_text));
            if (pmedia_waveout_sink_is_busy(session->waveout_sink)) {
                session->decoder_eof = 1;
                return PMEDIA_WOULD_BLOCK;
            }
        }
        if (!session->eof_sent) {
            session->eof_sent = 1;
            pm_emit(session, PMEDIA_EVENT_EOF, 0);
        }
        return PMEDIA_EOF;
    }

    channels = session->info.channels;
    bits = session->info.bits_per_sample;
    frame_bytes = channels * (bits / 8);
    if (session->format_tag == 1) {
        frames = remaining > PMEDIA_AUDIO_FRAMES ? PMEDIA_AUDIO_FRAMES : (int)remaining;
        need_bytes = frames * frame_bytes;
    } else {
        frames = session->samples_per_block;
        need_bytes = session->block_align;
    }
    if (need_bytes > session->stream_chunk_capacity) {
        session->decode_failed = 1;
        pm_set_error(session, PMEDIA_ERROR_LIMIT, "WAV streaming chunk exceeds buffer capacity");
        return PMEDIA_ERROR_LIMIT;
    }

    while (session->stream_chunk_fill < need_bytes) {
        got = 0;
        read_res = session->source.read(session->source.context,
                                        session->stream_chunk_buffer + session->stream_chunk_fill,
                                        need_bytes - session->stream_chunk_fill,
                                        &got);
        if (got < 0 || got > need_bytes - session->stream_chunk_fill) {
            session->decode_failed = 1;
            pm_set_error(session, PMEDIA_ERROR_IO, "source returned an invalid read length");
            return PMEDIA_ERROR_IO;
        }
        session->stream_chunk_fill += got;
        if (read_res == PMEDIA_WOULD_BLOCK || (read_res == PMEDIA_OK && got == 0)) {
            return PMEDIA_WOULD_BLOCK;
        }
        if (read_res != PMEDIA_OK && read_res != PMEDIA_EOF) {
            session->decode_failed = 1;
            pm_set_error(session, PMEDIA_ERROR_IO, "streaming WAV source read failed");
            return PMEDIA_ERROR_IO;
        }
        if (read_res == PMEDIA_EOF && session->stream_chunk_fill < need_bytes) {
            if (session->format_tag == 1 && session->stream_chunk_fill >= frame_bytes) {
                frames = session->stream_chunk_fill / frame_bytes;
                need_bytes = frames * frame_bytes;
                break;
            }
            session->decode_failed = 1;
            pm_set_error(session, PMEDIA_ERROR_FORMAT, "streaming WAV input is truncated");
            return PMEDIA_ERROR_FORMAT;
        }
    }

    samples = (short *)session->audio_buffer;
    if (session->format_tag == 1) {
        if (bits == 16) {
            memcpy(samples, session->stream_chunk_buffer, (size_t)need_bytes);
        } else {
            for (i = 0; i < frames; i++) {
                for (channel = 0; channel < channels; channel++) {
                    samples[i * channels + channel] =
                        (short)(((int)session->stream_chunk_buffer[i * frame_bytes + channel] - 128) * 256);
                }
            }
        }
    } else {
        int decoded_frames;
        int skip_frames;
        decoded_frames = pm_decode_ima_block(session, session->stream_chunk_buffer,
                                             need_bytes, samples, PMEDIA_AUDIO_FRAMES);
        if (decoded_frames < 1) {
            session->decode_failed = 1;
            pm_set_error(session, decoded_frames, "streaming WAV IMA block decode failed");
            return decoded_frames;
        }
        skip_frames = session->stream_skip_frames;
        session->stream_skip_frames = 0;
        if (skip_frames >= decoded_frames) {
            session->decode_failed = 1;
            pm_set_error(session, PMEDIA_ERROR_FORMAT, "streaming WAV IMA skip out of range");
            return PMEDIA_ERROR_FORMAT;
        }
        frames = decoded_frames - skip_frames;
        if ((pm_position)frames > remaining) frames = (int)remaining;
        if (skip_frames > 0) {
            memmove(samples, samples + skip_frames * channels,
                    (size_t)(frames * channels * sizeof(short)));
        }
    }
    session->stream_chunk_fill = 0;

    pm_zero(&block, (int)sizeof(block));
    block.size = sizeof(block);
    block.data = session->audio_buffer;
    block.bytes = frames * channels * (int)sizeof(short);
    block.samples = frames;
    block.sample_rate = session->info.sample_rate;
    block.channels = channels;
    block.pts_us = (session->audio_cursor_64 * (__int64)1000000) /
                   (__int64)session->info.sample_rate;
    block.duration_us = ((__int64)frames * (__int64)1000000) /
                        (__int64)session->info.sample_rate;
    if (session->output.audio != NULL) {
        callback_result = session->output.audio(session->output.context, &block);
        if (callback_result < 0) {
            int err_code;
            const char *err_msg;
            err_code = (session->audio_waveout && session->waveout_sink_error < 0)
                       ? session->waveout_sink_error : PMEDIA_ERROR_CALLBACK;
            err_msg = (session->audio_waveout && session->waveout_sink_error < 0 &&
                       session->waveout_sink_error_text[0] != '\0')
                      ? session->waveout_sink_error_text : "audio callback failed";
            session->decode_failed = 1;
            pm_set_error(session, err_code, err_msg);
            return err_code;
        }
        if (callback_result == PMEDIA_CALLBACK_STOP) {
            session->paused = 1;
        }
    }
    session->audio_cursor_64 += frames;
    if (session->audio_cursor_64 > session->audio_total_frames_64) {
        session->audio_cursor_64 = session->audio_total_frames_64;
    }
    return PMEDIA_OK;
}

PMEDIA_API unsigned long pm_abi_version(void)
{
    return PMEDIA_ABI_VERSION;
}

PMEDIA_API int pm_probe(const pm_source_callbacks *source, pm_probe_info *out_info)
{
    if (out_info == NULL || out_info->size < sizeof(*out_info)) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    return pm_probe_source(source, out_info);
}

PMEDIA_API int pm_probe_ex(const pm_source_callbacks *source,
                           unsigned long flags,
                           pm_probe_info *out_info)
{
    if (out_info == NULL || out_info->size < sizeof(*out_info)) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (flags == 0) {
        return pm_probe_source(source, out_info);
    }
    if (flags == PMEDIA_OPEN_STREAMING_IO) {
        return pm_probe_source_streaming(source, out_info);
    }
    return PMEDIA_ERROR_ARGUMENT;
}

PMEDIA_API int pm_open(const pm_source_callbacks *source,
            const pm_open_options *options,
            const pm_output_callbacks *output,
            pm_session *out_session)
{
    pm_session_impl *session;
    int requested_backend;
    int result;
    int max_video_width;
    int max_video_height;

    if (out_session == NULL || *out_session != NULL || source == NULL) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (options != NULL && options->size < sizeof(*options)) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (options != NULL && (options->flags &
        ~(PMEDIA_OPEN_SCHEDULE_VIDEO | PMEDIA_OPEN_SCHEDULE_AUDIO |
          PMEDIA_OPEN_SCHEDULE_AV | PMEDIA_OPEN_STREAMING_IO |
          PMEDIA_OPEN_AUDIO_WAVEOUT | PMEDIA_OPEN_SYNC_AV)))
        return PMEDIA_ERROR_ARGUMENT;
    if (options != NULL) {
        unsigned long legacy_sched;
        legacy_sched = options->flags & (PMEDIA_OPEN_SCHEDULE_VIDEO |
                                         PMEDIA_OPEN_SCHEDULE_AUDIO |
                                         PMEDIA_OPEN_SCHEDULE_AV);
        if (legacy_sched != 0 &&
            ((legacy_sched & (legacy_sched - 1)) != 0 ||
             (options->flags & (PMEDIA_OPEN_STREAMING_IO |
                                PMEDIA_OPEN_AUDIO_WAVEOUT |
                                PMEDIA_OPEN_SYNC_AV)) != 0)) {
            return PMEDIA_ERROR_ARGUMENT;
        }
    }
    if (options != NULL && (options->flags & PMEDIA_OPEN_SCHEDULE_VIDEO) &&
        (options->backend != PMEDIA_BACKEND_SOFT || output == NULL ||
         output->size < sizeof(*output) || output->video == NULL))
        return PMEDIA_ERROR_ARGUMENT;
    if (options != NULL && (options->flags & PMEDIA_OPEN_SCHEDULE_AUDIO) &&
        (options->backend != PMEDIA_BACKEND_SOFT || output == NULL ||
         output->size < sizeof(*output) || output->audio == NULL))
        return PMEDIA_ERROR_ARGUMENT;
    if (options != NULL && (options->flags & PMEDIA_OPEN_SCHEDULE_AV) &&
        (options->backend != PMEDIA_BACKEND_SOFT || output == NULL ||
         output->size < sizeof(*output) || output->audio == NULL || output->video == NULL))
        return PMEDIA_ERROR_ARGUMENT;
    if (output != NULL && output->size != 0 &&
        output->size < sizeof(*output)) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    session = (pm_session_impl *)calloc(1, sizeof(*session));
    if (session == NULL) {
        return PMEDIA_ERROR_MEMORY;
    }
    result = pm_copy_source(&session->source, source);
    if (result != PMEDIA_OK) {
        free(session);
        return result;
    }
    pm_copy_output(&session->output, output);
    pm_copy_output(&session->user_output, output);
    session->volume = PMEDIA_VOLUME_MAX;
    session->muted = 0;
    session->schedule_video = options != NULL &&
                             (options->flags & PMEDIA_OPEN_SCHEDULE_VIDEO) != 0;
    session->schedule_audio = options != NULL &&
                             (options->flags & PMEDIA_OPEN_SCHEDULE_AUDIO) != 0;
    session->schedule_av = options != NULL &&
                          (options->flags & PMEDIA_OPEN_SCHEDULE_AV) != 0;
    session->streaming_io = options != NULL &&
                           (options->flags & PMEDIA_OPEN_STREAMING_IO) != 0;
    session->audio_waveout = options != NULL &&
                            (options->flags & PMEDIA_OPEN_AUDIO_WAVEOUT) != 0;
    session->sync_av = options != NULL &&
                      (options->flags & PMEDIA_OPEN_SYNC_AV) != 0;
    session->sync_stats.size = sizeof(session->sync_stats);
    session->sync_stats.last_video_pts_us = (pm_position)-1;
    requested_backend = options == NULL ? PMEDIA_BACKEND_AUTO : options->backend;
    if (requested_backend == PMEDIA_BACKEND_NONE) {
        requested_backend = PMEDIA_BACKEND_AUTO;
    }
    if (requested_backend < PMEDIA_BACKEND_AUTO || requested_backend > PMEDIA_BACKEND_SOFT) {
        free(session);
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (session->sync_av && requested_backend == PMEDIA_BACKEND_NATIVE) {
        pm_set_error(session, PMEDIA_ERROR_UNSUPPORTED,
                     "A/V sync mode is supported on AUTO/SOFT backends only");
        pm_free_failed_session(session);
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if (session->audio_waveout) {
        if (requested_backend == PMEDIA_BACKEND_NATIVE) {
            pm_set_error(session, PMEDIA_ERROR_UNSUPPORTED,
                         "WaveOut S16LE sink is supported on AUTO/SOFT backends only");
            pm_free_failed_session(session);
            return PMEDIA_ERROR_UNSUPPORTED;
        }
        session->waveout_sink = pmedia_waveout_sink_create();
        if (session->waveout_sink == NULL) {
            free(session);
            return PMEDIA_ERROR_MEMORY;
        }
        session->output.size = sizeof(session->output);
        session->output.context = session;
        session->output.audio = pm_waveout_bridge_audio;
        session->output.video = pm_waveout_bridge_video;
        session->output.event = pm_waveout_bridge_event;
        session->output.error = pm_waveout_bridge_error;
    }
    max_video_width = options == NULL ? 640 : options->max_video_width;
    max_video_height = options == NULL ? 480 : options->max_video_height;
    if (max_video_width <= 0) max_video_width = 640;
    if (max_video_height <= 0) max_video_height = 480;
    if (max_video_width > 640) max_video_width = 640;
    if (max_video_height > 480) max_video_height = 480;

    if (session->streaming_io) {
        int try_wav;
        if (requested_backend == PMEDIA_BACKEND_NATIVE) {
            pm_set_error(session, PMEDIA_ERROR_UNSUPPORTED,
                         "streaming I/O is supported on AUTO/SOFT backends only");
            pm_free_failed_session(session);
            return PMEDIA_ERROR_UNSUPPORTED;
        }
#ifdef PMEDIA_HAS_FFMPEG
        try_wav = (session->source.seek != NULL);
#else
        try_wav = 1;
#endif
        result = PMEDIA_ERROR_UNSUPPORTED;
        if (try_wav) {
            result = pm_parse_wav_streaming(session, 0);
        }
        if (result == PMEDIA_OK) {
            int chunk_cap;
            session->backend = PMEDIA_BACKEND_SOFT;
            session->audio_buffer_bytes = PMEDIA_AUDIO_FRAMES * 2 * (int)sizeof(short);
            session->audio_buffer = (unsigned char *)malloc((size_t)session->audio_buffer_bytes);
            chunk_cap = PMEDIA_AUDIO_FRAMES * 4;
            if (session->block_align > chunk_cap) chunk_cap = session->block_align;
            session->stream_chunk_capacity = chunk_cap;
            session->stream_chunk_buffer = (unsigned char *)malloc((size_t)chunk_cap);
            if (session->audio_buffer == NULL || session->stream_chunk_buffer == NULL) {
                pm_free_failed_session(session);
                return PMEDIA_ERROR_MEMORY;
            }
            if (requested_backend == PMEDIA_BACKEND_AUTO &&
                session->capabilities.native_graph_available) {
                pm_emit(session, PMEDIA_EVENT_BACKEND_FALLBACK, PMEDIA_BACKEND_SOFT);
            }
            pm_emit(session, PMEDIA_EVENT_FORMAT, session->info.container);
            pm_emit(session, PMEDIA_EVENT_OPENED, session->backend);
            *out_session = (pm_session)session;
            return PMEDIA_OK;
        }
        if (session->info.container == PMEDIA_CONTAINER_WAV ||
            result == PMEDIA_ERROR_NOT_SEEKABLE ||
            result == PMEDIA_WOULD_BLOCK ||
            result == PMEDIA_ERROR_IO ||
            result == PMEDIA_ERROR_MEMORY) {
            pm_set_error(session, result, "streaming WAV open failed");
            pm_free_failed_session(session);
            return result;
        }
#ifdef PMEDIA_HAS_FFMPEG
        {
            pmedia_ffmpeg *ffmpeg;
            pm_stream_info ff_info;
            pm_capabilities ff_capabilities;
            char ff_error[PMEDIA_ERROR_TEXT];
            int ff_result;

            ffmpeg = NULL;
            pm_zero(&ff_info, (int)sizeof(ff_info));
            pm_zero(&ff_capabilities, (int)sizeof(ff_capabilities));
            pm_zero(ff_error, (int)sizeof(ff_error));
            ff_result = pmedia_ffmpeg_open_streaming(&session->source,
                                                     &session->output,
                                                     max_video_width,
                                                     max_video_height,
                                                     &ffmpeg, &ff_info, &ff_capabilities,
                                                     ff_error, sizeof(ff_error));
            if (ff_result == PMEDIA_OK && session->sync_av) {
                ff_result = pmedia_ffmpeg_enable_sync_av(ffmpeg,
                                                         pm_sync_clock_query,
                                                         session);
                if (ff_result != PMEDIA_OK) {
                    strcpy(ff_error, "FFmpeg streaming A/V sync initialization failed");
                    pmedia_ffmpeg_close(ffmpeg);
                    ffmpeg = NULL;
                }
            }
            if (ff_result == PMEDIA_OK) {
                ff_capabilities.native_graph_available = pmedia_system_probe();
                ff_capabilities.native_callback_source_available = 0;
                session->info = ff_info;
                session->capabilities = ff_capabilities;
                session->ffmpeg = ffmpeg;
                session->ffmpeg_active = 1;
                session->backend = PMEDIA_BACKEND_SOFT;
                if (requested_backend == PMEDIA_BACKEND_AUTO &&
                    session->capabilities.native_graph_available) {
                    pm_emit(session, PMEDIA_EVENT_BACKEND_FALLBACK, PMEDIA_BACKEND_SOFT);
                }
                pm_emit(session, PMEDIA_EVENT_FORMAT, session->info.container);
                pm_emit(session, PMEDIA_EVENT_OPENED, session->backend);
                *out_session = (pm_session)session;
                return PMEDIA_OK;
            }
            pm_set_error(session, ff_result,
                         ff_error[0] == '\0' ?
                         "FFmpeg streaming backend rejected this stream" : ff_error);
            pm_free_failed_session(session);
            return ff_result;
        }
#else
        pm_set_error(session, PMEDIA_ERROR_UNSUPPORTED,
                     "streaming software decoder is not compiled for this format");
        pm_free_failed_session(session);
        return PMEDIA_ERROR_UNSUPPORTED;
#endif
    }

    result = pm_load_input(session);
    if (result != PMEDIA_OK) {
        pm_free_failed_session(session);
        return result;
    }
    result = pm_parse_input(session);
    if (session->schedule_audio && result == PMEDIA_OK &&
        session->info.container == PMEDIA_CONTAINER_WAV && session->format_tag != 1) {
        pm_set_error(session, PMEDIA_ERROR_UNSUPPORTED,
                     "scheduled audio requires WAV PCM, ADTS AAC-LC or MP3 only");
        pm_free_failed_session(session);
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if ((session->schedule_video || session->schedule_av) && result == PMEDIA_OK &&
        session->info.container == PMEDIA_CONTAINER_WAV) {
        pm_set_error(session, PMEDIA_ERROR_UNSUPPORTED,
                     "scheduled output requires a single video stream in MP4/MOV, AVI or FLV");
        pm_free_failed_session(session);
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if ((result == PMEDIA_ERROR_FORMAT || result == PMEDIA_ERROR_LIMIT) && session->input_bytes >= 12 &&
        pm_fourcc(session->input, 'R', 'I', 'F', 'F') &&
        pm_fourcc(session->input + 8, 'W', 'A', 'V', 'E')) {
        pm_set_error(session, result, "invalid or oversized WAV input");
        pm_free_failed_session(session);
        return result;
    }
    if (requested_backend != PMEDIA_BACKEND_SOFT &&
        !session->audio_waveout &&
        !session->sync_av &&
        result == PMEDIA_OK &&
        session->info.container == PMEDIA_CONTAINER_WAV &&
        session->format_tag == 1) {
        pmedia_waveout *waveout;
        char native_error[PMEDIA_ERROR_TEXT];
        int native_result;

        waveout = NULL;
        pm_zero(native_error, (int)sizeof(native_error));
        native_result = pmedia_waveout_open(
            session->input,
            session->input_bytes,
            session->audio_data_offset,
            session->audio_data_bytes,
            session->info.sample_rate,
            session->info.channels,
            session->info.bits_per_sample,
            session->audio_total_frames,
            &session->output,
            &waveout,
            native_error,
            sizeof(native_error));
        if (native_result == PMEDIA_OK) {
            session->waveout = waveout;
            session->waveout_active = 1;
            session->capabilities.native_waveout_available = 1;
            session->backend = PMEDIA_BACKEND_NATIVE;
            pm_emit(session, PMEDIA_EVENT_FORMAT, session->info.container);
            pm_emit(session, PMEDIA_EVENT_OPENED, session->backend);
            *out_session = (pm_session)session;
            return PMEDIA_OK;
        }
        if (requested_backend == PMEDIA_BACKEND_NATIVE) {
            pm_set_error(session, native_result,
                         native_error[0] == '\0' ?
                         "WaveOut rejected the PCM stream" : native_error);
            free(session->input);
            free(session);
            return native_result;
        }
    }
    if (requested_backend == PMEDIA_BACKEND_NATIVE) {
        if (result != PMEDIA_OK) {
            if (session->input != NULL) free(session->input);
            free(session);
            return result;
        }
        pm_set_error(session, PMEDIA_ERROR_NATIVE,
                     "DirectShow callback source adapter is not available in this build");
        free(session->input);
        free(session);
        return PMEDIA_ERROR_NATIVE;
    }
#ifdef PMEDIA_HAS_FFMPEG
    if (!(result == PMEDIA_OK && session->info.container == PMEDIA_CONTAINER_WAV)) {
        pmedia_ffmpeg *ffmpeg;
        pm_stream_info ff_info;
        pm_capabilities ff_capabilities;
        char ff_error[PMEDIA_ERROR_TEXT];
        int ff_result;

        ffmpeg = NULL;
        pm_zero(&ff_info, (int)sizeof(ff_info));
        pm_zero(&ff_capabilities, (int)sizeof(ff_capabilities));
        pm_zero(ff_error, (int)sizeof(ff_error));
        ff_result = pmedia_ffmpeg_open(session->input, session->input_bytes,
                                       &session->output,
                                       max_video_width, max_video_height,
                                       session->schedule_av ? PMEDIA_OPEN_SCHEDULE_AV : session->schedule_video,
                                       &ffmpeg, &ff_info, &ff_capabilities,
                                       ff_error, sizeof(ff_error));
        if (ff_result == PMEDIA_OK && session->schedule_video) {
            ff_result = pmedia_ffmpeg_schedule_video(ffmpeg);
            if (ff_result != PMEDIA_OK) {
                strcpy(ff_error, "scheduled output requires a single video stream in MP4/MOV, AVI or FLV");
                pmedia_ffmpeg_close(ffmpeg);
                ffmpeg = NULL;
            }
        }
        if (ff_result == PMEDIA_OK && session->schedule_audio) {
            ff_result = pmedia_ffmpeg_schedule_audio(ffmpeg);
            if (ff_result != PMEDIA_OK) {
                strcpy(ff_error, "scheduled audio requires WAV PCM, ADTS AAC-LC or MP3 only");
                pmedia_ffmpeg_close(ffmpeg);
                ffmpeg = NULL;
            }
        }
        if (ff_result == PMEDIA_OK && session->schedule_av) {
            ff_result = pmedia_ffmpeg_schedule_av(ffmpeg);
            if (ff_result != PMEDIA_OK) {
                strcpy(ff_error, "mixed scheduling requires MP4/MOV H.264 and AAC-LC only");
                pmedia_ffmpeg_close(ffmpeg);
                ffmpeg = NULL;
            }
        }
        if (ff_result == PMEDIA_OK && session->sync_av) {
            ff_result = pmedia_ffmpeg_enable_sync_av(ffmpeg,
                                                     pm_sync_clock_query,
                                                     session);
            if (ff_result != PMEDIA_OK) {
                strcpy(ff_error, "FFmpeg A/V sync initialization failed");
                pmedia_ffmpeg_close(ffmpeg);
                ffmpeg = NULL;
            }
        }
        if (ff_result == PMEDIA_OK) {
            ff_capabilities.native_graph_available =
                session->capabilities.native_graph_available;
            ff_capabilities.native_callback_source_available = 0;
            session->info = ff_info;
            session->capabilities = ff_capabilities;
            session->ffmpeg = ffmpeg;
            session->ffmpeg_active = 1;
            session->backend = PMEDIA_BACKEND_SOFT;
            if (requested_backend == PMEDIA_BACKEND_AUTO &&
                session->capabilities.native_graph_available) {
                pm_emit(session, PMEDIA_EVENT_BACKEND_FALLBACK,
                        PMEDIA_BACKEND_SOFT);
            }
            pm_emit(session, PMEDIA_EVENT_FORMAT, session->info.container);
            pm_emit(session, PMEDIA_EVENT_OPENED, session->backend);
            *out_session = (pm_session)session;
            return PMEDIA_OK;
        }
        if (requested_backend == PMEDIA_BACKEND_SOFT || result != PMEDIA_OK) {
            pm_set_error(session, ff_result,
                         ff_error[0] == '\0' ?
                         "FFmpeg software backend rejected this stream" : ff_error);
            pm_free_failed_session(session);
            return ff_result;
        }
    }
#endif
    if (session->schedule_video || session->schedule_av) {
        pm_set_error(session, PMEDIA_ERROR_UNSUPPORTED,
                     "scheduled video backend is not compiled");
        pm_free_failed_session(session);
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if (result != PMEDIA_OK) {
        pm_free_failed_session(session);
        return result;
    }
    if (requested_backend == PMEDIA_BACKEND_SOFT &&
        !session->capabilities.soft_audio_available) {
        pm_set_error(session, PMEDIA_ERROR_UNSUPPORTED,
                     "selected software decoder is not compiled for this stream");
        pm_free_failed_session(session);
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if (requested_backend == PMEDIA_BACKEND_AUTO &&
        session->capabilities.native_graph_available &&
        session->capabilities.native_callback_source_available == 0) {
        pm_emit(session, PMEDIA_EVENT_BACKEND_FALLBACK, PMEDIA_BACKEND_SOFT);
    }
    if (!session->capabilities.soft_audio_available) {
        pm_set_error(session, PMEDIA_ERROR_UNSUPPORTED,
                     "no compiled backend can consume this stream");
        pm_free_failed_session(session);
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    session->backend = PMEDIA_BACKEND_SOFT;
    session->audio_buffer_bytes = PMEDIA_AUDIO_FRAMES * 2 * (int)sizeof(short);
    session->audio_buffer = (unsigned char *)malloc((size_t)session->audio_buffer_bytes);
    if (session->audio_buffer == NULL) {
        pm_free_failed_session(session);
        return PMEDIA_ERROR_MEMORY;
    }
    pm_emit(session, PMEDIA_EVENT_FORMAT, session->info.container);
    pm_emit(session, PMEDIA_EVENT_OPENED, session->backend);
    *out_session = (pm_session)session;
    return PMEDIA_OK;
}

PMEDIA_API int pm_close(pm_session opaque_session)
{
    pm_session_impl *session;

    session = (pm_session_impl *)opaque_session;
    if (session == NULL) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    session->output.audio = NULL;
    session->output.video = NULL;
    session->output.event = NULL;
    session->output.error = NULL;
    session->user_output.audio = NULL;
    session->user_output.video = NULL;
    session->user_output.event = NULL;
    session->user_output.error = NULL;
#ifdef PMEDIA_HAS_FFMPEG
    if (session->ffmpeg_active && session->ffmpeg != NULL) {
        pmedia_ffmpeg_close((pmedia_ffmpeg *)session->ffmpeg);
        session->ffmpeg = NULL;
        session->ffmpeg_active = 0;
    }
#endif
    if (session->waveout_active && session->waveout != NULL) {
        pmedia_waveout_close(session->waveout);
        session->waveout = NULL;
        session->waveout_active = 0;
    }
    if (session->waveout_sink != NULL) {
        pmedia_waveout_sink_close(session->waveout_sink);
        session->waveout_sink = NULL;
    }
    if (session->stream_chunk_buffer != NULL) free(session->stream_chunk_buffer);
    if (session->audio_buffer != NULL) free(session->audio_buffer);
    if (session->input != NULL) free(session->input);
    free(session);
    return PMEDIA_OK;
}

PMEDIA_API int pm_pump(pm_session opaque_session, pm_position clock_us, int budget_us)
{
    pm_session_impl *session;
    int remaining;
    int frames;
    int native_frames;
    int result;

    session = (pm_session_impl *)opaque_session;
    if (session == NULL || budget_us < 0) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (session->stopped || session->decode_failed) {
        return PMEDIA_ERROR_STATE;
    }
    if (session->paused) {
        return PMEDIA_OK;
    }
    if (session->audio_waveout && session->waveout_sink != NULL) {
        result = pmedia_waveout_sink_collect(session->waveout_sink);
        if (result != PMEDIA_OK) {
            session->decode_failed = 1;
            pm_set_error(session, result, "WaveOut sink buffer collection failed");
            return result;
        }
        if (session->decoder_eof) {
            (void)pmedia_waveout_sink_flush(session->waveout_sink,
                                            session->waveout_sink_error_text,
                                            sizeof(session->waveout_sink_error_text));
            if (pmedia_waveout_sink_is_busy(session->waveout_sink)) {
                return PMEDIA_WOULD_BLOCK;
            }
            if (!session->eof_sent) {
                session->eof_sent = 1;
                pm_emit(session, PMEDIA_EVENT_EOF, 0);
            }
            return PMEDIA_EOF;
        }
        if ((!session->sync_av || !session->ffmpeg_active) &&
            !pmedia_waveout_sink_has_free_slot(session->waveout_sink)) {
            return PMEDIA_WOULD_BLOCK;
        }
    }
    if (session->schedule_video || session->schedule_audio ||
        session->schedule_av || session->sync_av) {
        if (clock_us < 0 || (session->clock_valid && clock_us < session->last_clock_us))
            return PMEDIA_ERROR_ARGUMENT;
        if (session->clock_valid && !session->resume_clock)
            /* Telescoping nonnegative deltas, excluding pauses: elapsed
             * never exceeds last_clock - the first active clock. */
            session->elapsed_us += clock_us - session->last_clock_us;
        session->last_clock_us = clock_us;
        session->clock_valid = 1;
        session->resume_clock = 0;
        clock_us = session->elapsed_us;
    }
    if (session->waveout_active && session->waveout != NULL) {
        native_frames = 0;
        if (budget_us > 0 && session->info.sample_rate > 0) {
            pm_position frame_budget;
            frame_budget = ((pm_position)budget_us * session->info.sample_rate) / 1000000;
            native_frames = frame_budget > PMEDIA_AUDIO_FRAMES ?
                            PMEDIA_AUDIO_FRAMES : (int)frame_budget;
            if (native_frames < 1) native_frames = 1;
        }
        result = pmedia_waveout_pump(session->waveout, native_frames);
        if (result == PMEDIA_CALLBACK_STOP) {
            session->paused = 1;
            return PMEDIA_OK;
        }
        if (result == PMEDIA_EOF) {
            if (!session->eof_sent) {
                session->eof_sent = 1;
                pm_emit(session, PMEDIA_EVENT_EOF, 0);
            }
        } else if (result < 0) {
            pm_set_error(session, result, "WaveOut pump failed");
        }
        return result;
    }
#ifdef PMEDIA_HAS_FFMPEG
    if (session->ffmpeg_active && session->ffmpeg != NULL) {
        int ff_result;
        const char *ff_message;
        ff_result = pmedia_ffmpeg_pump((pmedia_ffmpeg *)session->ffmpeg,
                                       clock_us, budget_us);
        if (ff_result == PMEDIA_CALLBACK_STOP) {
            session->paused = 1;
            return PMEDIA_OK;
        }
        if (ff_result == PMEDIA_EOF) {
            if (session->audio_waveout && session->waveout_sink != NULL) {
                (void)pmedia_waveout_sink_flush(session->waveout_sink,
                                                session->waveout_sink_error_text,
                                                sizeof(session->waveout_sink_error_text));
                if (pmedia_waveout_sink_is_busy(session->waveout_sink)) {
                    session->decoder_eof = 1;
                    return PMEDIA_WOULD_BLOCK;
                }
            }
            if (!session->eof_sent) {
                session->eof_sent = 1;
                pm_emit(session, PMEDIA_EVENT_EOF, 0);
            }
        } else if (ff_result < 0) {
            if (session->audio_waveout && session->waveout_sink_error < 0) {
                ff_result = session->waveout_sink_error;
                ff_message = session->waveout_sink_error_text[0] != '\0'
                             ? session->waveout_sink_error_text
                             : "WaveOut sink failed";
                session->decode_failed = 1;
                pm_set_error(session, ff_result, ff_message);
                return ff_result;
            }
            ff_message = pmedia_ffmpeg_clock_error((pmedia_ffmpeg *)session->ffmpeg);
            /* Explicit backend validation failures are terminal even outside
             * clock mode: a rejected SPS packet must never be skipped/retried
             * under stale decoder state. Other legacy error policy stays. */
            if (session->schedule_video || session->schedule_audio || session->schedule_av || ff_message != NULL)
                session->decode_failed = 1;
            if (ff_result == PMEDIA_ERROR_FORMAT && session->info.container == PMEDIA_CONTAINER_RAW &&
                session->info.video_codec == PMEDIA_CODEC_H264)
                session->decode_failed = 1;
            pm_set_error(session, ff_result, ff_message == NULL ? "FFmpeg software pump failed" : ff_message);
        }
        return ff_result;
    }
#endif
    if (session->audio_pending) return pm_deliver_pcm(session);
    if (session->streaming_io) {
        if (session->backend != PMEDIA_BACKEND_SOFT || !session->info.has_audio) {
            return PMEDIA_ERROR_UNSUPPORTED;
        }
        result = pm_pump_wav_streaming(session);
        if (session->sync_av) {
            pm_position master_us;
            if (pm_sync_clock_query(session, &master_us)) {
                session->sync_stats.master_clock_us = master_us;
            } else {
                session->sync_stats.master_clock_us = session->elapsed_us;
            }
        }
        return result;
    }
    if (session->backend != PMEDIA_BACKEND_SOFT || !session->info.has_audio) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    remaining = session->audio_total_frames - session->audio_cursor;
    if (remaining <= 0) {
        if (session->audio_waveout && session->waveout_sink != NULL) {
            (void)pmedia_waveout_sink_flush(session->waveout_sink,
                                            session->waveout_sink_error_text,
                                            sizeof(session->waveout_sink_error_text));
            if (pmedia_waveout_sink_is_busy(session->waveout_sink)) {
                session->decoder_eof = 1;
                return PMEDIA_WOULD_BLOCK;
            }
        }
        if (!session->eof_sent) {
            session->eof_sent = 1;
            pm_emit(session, PMEDIA_EVENT_EOF, 0);
        }
        return PMEDIA_EOF;
    }
    frames = remaining;
    if (frames > PMEDIA_AUDIO_FRAMES) {
        frames = PMEDIA_AUDIO_FRAMES;
    }
    if (session->format_tag == 0x0011) {
        frames = session->samples_per_block;
        if (frames > remaining) frames = remaining;
    }
    result = pm_output_pcm(session, frames);
    if (session->sync_av) {
        pm_position master_us;
        if (pm_sync_clock_query(session, &master_us)) {
            session->sync_stats.master_clock_us = master_us;
        } else {
            session->sync_stats.master_clock_us = session->elapsed_us;
        }
    }
    return result;
}

PMEDIA_API int pm_pause(pm_session opaque_session)
{
    pm_session_impl *session;
    int result;
    session = (pm_session_impl *)opaque_session;
    if (session == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (session->stopped || session->decode_failed) return PMEDIA_ERROR_STATE;
    if (session->waveout_active && session->waveout != NULL) {
        result = pmedia_waveout_pause(session->waveout);
        if (result != PMEDIA_OK) return result;
    }
    if (session->audio_waveout && session->waveout_sink != NULL) {
        result = pmedia_waveout_sink_pause(session->waveout_sink);
        if (result != PMEDIA_OK) return result;
    }
    session->paused = 1;
    return PMEDIA_OK;
}

PMEDIA_API int pm_resume(pm_session opaque_session)
{
    pm_session_impl *session;
    int result;
    session = (pm_session_impl *)opaque_session;
    if (session == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (session->stopped || session->decode_failed) return PMEDIA_ERROR_STATE;
    if (session->waveout_active && session->waveout != NULL) {
        result = pmedia_waveout_resume(session->waveout);
        if (result != PMEDIA_OK) return result;
    }
    if (session->audio_waveout && session->waveout_sink != NULL) {
        result = pmedia_waveout_sink_resume(session->waveout_sink);
        if (result != PMEDIA_OK) return result;
    }
    /* Only a real resume excludes the unobserved pause interval. */
    if (session->paused && (session->schedule_video || session->schedule_audio ||
                            session->schedule_av || session->sync_av))
        session->resume_clock = 1;
    session->paused = 0;
    return PMEDIA_OK;
}

PMEDIA_API int pm_stop(pm_session opaque_session)
{
    pm_session_impl *session;
    int result;
    session = (pm_session_impl *)opaque_session;
    if (session == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (session->stopped) return PMEDIA_OK;
    if (session->waveout_active && session->waveout != NULL) {
        result = pmedia_waveout_stop(session->waveout);
        if (result != PMEDIA_OK) return result;
    }
    if (session->audio_waveout && session->waveout_sink != NULL) {
        result = pmedia_waveout_sink_stop(session->waveout_sink);
        if (result != PMEDIA_OK) return result;
    }
#ifdef PMEDIA_HAS_FFMPEG
    if ((session->schedule_video || session->schedule_audio || session->schedule_av) && session->ffmpeg_active) {
        pmedia_ffmpeg_close((pmedia_ffmpeg *)session->ffmpeg);
        session->ffmpeg = NULL;
        session->ffmpeg_active = 0;
    }
#endif
    if (session->schedule_audio && session->audio_buffer != NULL) {
        free(session->audio_buffer);
        session->audio_buffer = NULL;
        session->audio_pending = 0;
    }
    session->stopped = 1;
    pm_emit(session, PMEDIA_EVENT_STOPPED, 0);
    return PMEDIA_OK;
}

PMEDIA_API int pm_seek(pm_session opaque_session, pm_position position_us)
{
    pm_session_impl *session;
    pm_position frame;
    int result;

    session = (pm_session_impl *)opaque_session;
    if (session == NULL || position_us < 0) return PMEDIA_ERROR_ARGUMENT;
    if (session->stopped || session->decode_failed) return PMEDIA_ERROR_STATE;
    if ((session->schedule_video || session->schedule_audio || session->schedule_av) && position_us != 0)
        return PMEDIA_ERROR_NOT_SEEKABLE;
#ifdef PMEDIA_HAS_FFMPEG
    if (session->ffmpeg_active && session->ffmpeg != NULL) {
        result = pmedia_ffmpeg_seek((pmedia_ffmpeg *)session->ffmpeg, position_us);
        if (result == PMEDIA_OK) {
            if (session->audio_waveout && session->waveout_sink != NULL) {
                (void)pmedia_waveout_sink_reset(session->waveout_sink);
            }
            session->decoder_eof = 0;
            session->eof_sent = 0;
            if (session->schedule_video || session->schedule_audio ||
                session->schedule_av || session->sync_av) {
                session->clock_valid = 0;
                session->resume_clock = 0;
                session->elapsed_us = 0;
            }
            if (session->sync_av) {
                session->sync_stats.master_clock_us = 0;
                session->sync_stats.last_video_pts_us = (pm_position)-1;
                session->sync_stats.last_av_diff_us = 0;
                session->sync_stats.suggested_wait_ms = 0;
            }
        }
        return result;
    }
#endif
    if (session->waveout_active && session->waveout != NULL) {
        result = pmedia_waveout_seek(session->waveout, position_us);
        if (result == PMEDIA_OK) session->eof_sent = 0;
        return result;
    }
    if (session->streaming_io) {
        pm_position target_frame;
        pm_position byte_off;
        pm_position actual;
        int skip_frames;
        int seek_res;

        if (!session->source_seekable || session->source.seek == NULL) {
            return PMEDIA_ERROR_NOT_SEEKABLE;
        }
        if (session->backend != PMEDIA_BACKEND_SOFT || !session->info.has_audio) {
            return PMEDIA_ERROR_NOT_SEEKABLE;
        }
        if (position_us >= session->info.duration_us) {
            target_frame = session->audio_total_frames_64;
        } else {
            target_frame = (position_us * (__int64)session->info.sample_rate) / (__int64)1000000;
            if (target_frame > session->audio_total_frames_64) {
                target_frame = session->audio_total_frames_64;
            }
        }
        if (target_frame >= session->audio_total_frames_64) {
            if (session->audio_waveout && session->waveout_sink != NULL) {
                (void)pmedia_waveout_sink_reset(session->waveout_sink);
            }
            session->audio_cursor_64 = session->audio_total_frames_64;
            session->stream_chunk_fill = 0;
            session->stream_skip_frames = 0;
            session->decoder_eof = 0;
            session->eof_sent = 0;
            return PMEDIA_OK;
        }
        skip_frames = 0;
        if (session->format_tag == 1) {
            byte_off = session->audio_data_offset_64 +
                       target_frame * (pm_position)(session->info.channels * (session->info.bits_per_sample / 8));
        } else {
            pm_position block_idx;
            block_idx = target_frame / (pm_position)session->samples_per_block;
            skip_frames = (int)(target_frame % (pm_position)session->samples_per_block);
            byte_off = session->audio_data_offset_64 + block_idx * (pm_position)session->block_align;
        }
        actual = 0;
        seek_res = session->source.seek(session->source.context, byte_off, PMEDIA_SEEK_SET, &actual);
        if (seek_res != PMEDIA_OK || actual != byte_off) {
            return PMEDIA_ERROR_NOT_SEEKABLE;
        }
        if (session->audio_waveout && session->waveout_sink != NULL) {
            (void)pmedia_waveout_sink_reset(session->waveout_sink);
        }
        session->audio_cursor_64 = target_frame;
        session->stream_chunk_fill = 0;
        session->stream_skip_frames = skip_frames;
        session->decoder_eof = 0;
        session->eof_sent = 0;
        if (session->sync_av) {
            session->clock_valid = 0;
            session->resume_clock = 0;
            session->elapsed_us = 0;
            session->sync_stats.master_clock_us = 0;
            session->sync_stats.last_video_pts_us = (pm_position)-1;
            session->sync_stats.last_av_diff_us = 0;
            session->sync_stats.suggested_wait_ms = 0;
        }
        return PMEDIA_OK;
    }
    if (session->backend != PMEDIA_BACKEND_SOFT || !session->info.has_audio) {
        return PMEDIA_ERROR_NOT_SEEKABLE;
    }
    if (position_us >= session->info.duration_us) frame = session->audio_total_frames;
    else frame = (position_us * (__int64)session->info.sample_rate) / (__int64)1000000;
    if (frame > session->audio_total_frames) frame = session->audio_total_frames;
    if (session->audio_waveout && session->waveout_sink != NULL) {
        (void)pmedia_waveout_sink_reset(session->waveout_sink);
    }
    session->audio_cursor = (int)frame;
    session->decoder_eof = 0;
    session->eof_sent = 0;
    if (session->schedule_audio || session->sync_av) {
        session->audio_pending = 0;
        session->audio_clock_anchored = 0;
        session->clock_valid = 0;
        session->resume_clock = 0;
        session->elapsed_us = 0;
        session->sync_stats.master_clock_us = 0;
        session->sync_stats.last_video_pts_us = (pm_position)-1;
        session->sync_stats.last_av_diff_us = 0;
        session->sync_stats.suggested_wait_ms = 0;
    }
    return PMEDIA_OK;
}

PMEDIA_API int pm_get_stream_info(pm_session opaque_session, pm_stream_info *out_info)
{
    pm_session_impl *session;
    if (opaque_session == NULL || out_info == NULL || out_info->size < sizeof(*out_info)) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    session = (pm_session_impl *)opaque_session;
    memcpy(out_info, &session->info, sizeof(*out_info));
    return PMEDIA_OK;
}

PMEDIA_API int pm_get_capabilities(pm_session opaque_session, pm_capabilities *out_capabilities)
{
    pm_session_impl *session;
    if (opaque_session == NULL || out_capabilities == NULL ||
        out_capabilities->size < sizeof(*out_capabilities)) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    session = (pm_session_impl *)opaque_session;
    memcpy(out_capabilities, &session->capabilities, sizeof(*out_capabilities));
    return PMEDIA_OK;
}

PMEDIA_API int pm_get_backend(pm_session opaque_session)
{
    pm_session_impl *session;
    session = (pm_session_impl *)opaque_session;
    if (session == NULL) return PMEDIA_BACKEND_NONE;
    return session->backend;
}

PMEDIA_API const char *pm_last_error(pm_session opaque_session)
{
    pm_session_impl *session;
    session = (pm_session_impl *)opaque_session;
    if (session == NULL) return "invalid media session";
    return session->error_text;
}

PMEDIA_API int pm_set_volume(pm_session opaque_session, int volume)
{
    pm_session_impl *session;
    session = (pm_session_impl *)opaque_session;
    if (session == NULL || volume < 0 || volume > PMEDIA_VOLUME_MAX) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    session->volume = volume;
    return PMEDIA_OK;
}

PMEDIA_API int pm_get_volume(pm_session opaque_session, int *out_volume)
{
    pm_session_impl *session;
    session = (pm_session_impl *)opaque_session;
    if (session == NULL || out_volume == NULL) return PMEDIA_ERROR_ARGUMENT;
    *out_volume = session->volume;
    return PMEDIA_OK;
}

PMEDIA_API int pm_set_muted(pm_session opaque_session, int muted)
{
    pm_session_impl *session;
    session = (pm_session_impl *)opaque_session;
    if (session == NULL) return PMEDIA_ERROR_ARGUMENT;
    session->muted = muted ? 1 : 0;
    return PMEDIA_OK;
}

PMEDIA_API int pm_get_muted(pm_session opaque_session, int *out_muted)
{
    pm_session_impl *session;
    session = (pm_session_impl *)opaque_session;
    if (session == NULL || out_muted == NULL) return PMEDIA_ERROR_ARGUMENT;
    *out_muted = session->muted;
    return PMEDIA_OK;
}

PMEDIA_API int pm_get_playback_clock_us(pm_session opaque_session,
                                        pm_position *out_clock_us)
{
    pm_session_impl *session;
    session = (pm_session_impl *)opaque_session;
    if (session == NULL || out_clock_us == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (session->stopped || session->decode_failed) return PMEDIA_ERROR_STATE;
    if (session->audio_waveout && session->waveout_sink != NULL) {
        return pmedia_waveout_sink_get_clock_us(session->waveout_sink, out_clock_us);
    }
    if (session->waveout_active && session->waveout != NULL) {
        return pmedia_waveout_get_clock_us(session->waveout, out_clock_us);
    }
    return PMEDIA_ERROR_UNSUPPORTED;
}

static int pm_clamp8_asr8(int v)
{
    int s;
    s = v >> 8;
    if (s < 0) return 0;
    if (s > 255) return 255;
    return s;
}

static void pm_yuv420_to_rgb565_c(unsigned short *dst_rgb565,
                                  int dst_stride_pixels,
                                  const unsigned char *y_plane, int y_stride,
                                  const unsigned char *u_plane, int u_stride,
                                  const unsigned char *v_plane, int v_stride,
                                  int width, int height, int full_range)
{
    int y;
    int x;

    for (y = 0; y < height; y += 2) {
        const unsigned char *y0 = y_plane + y * y_stride;
        const unsigned char *y1 = (y + 1 < height) ? (y0 + y_stride) : NULL;
        const unsigned char *up = u_plane + (y >> 1) * u_stride;
        const unsigned char *vp = v_plane + (y >> 1) * v_stride;
        unsigned short *d0 = dst_rgb565 + y * dst_stride_pixels;
        unsigned short *d1 = (y1 != NULL) ? (d0 + dst_stride_pixels) : NULL;

        for (x = 0; x < width; x += 2) {
            int d = (int)up[x >> 1] - 128;
            int e = (int)vp[x >> 1] - 128;
            int r_off;
            int g_off;
            int b_off;
            int yv;
            int r, g, b;

            if (full_range) {
                r_off = 359 * e;
                g_off = -88 * d - 183 * e;
                b_off = 454 * d;
            } else {
                r_off = 409 * e;
                g_off = -100 * d - 208 * e;
                b_off = 516 * d;
            }

            yv = full_range ? (((int)y0[x] << 8) + 128)
                            : (298 * ((int)y0[x] - 16) + 128);
            r = pm_clamp8_asr8(yv + r_off);
            g = pm_clamp8_asr8(yv + g_off);
            b = pm_clamp8_asr8(yv + b_off);
            d0[x] = (unsigned short)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));

            if (x + 1 < width) {
                yv = full_range ? (((int)y0[x + 1] << 8) + 128)
                                : (298 * ((int)y0[x + 1] - 16) + 128);
                r = pm_clamp8_asr8(yv + r_off);
                g = pm_clamp8_asr8(yv + g_off);
                b = pm_clamp8_asr8(yv + b_off);
                d0[x + 1] = (unsigned short)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
            }

            if (y1 != NULL) {
                yv = full_range ? (((int)y1[x] << 8) + 128)
                                : (298 * ((int)y1[x] - 16) + 128);
                r = pm_clamp8_asr8(yv + r_off);
                g = pm_clamp8_asr8(yv + g_off);
                b = pm_clamp8_asr8(yv + b_off);
                d1[x] = (unsigned short)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));

                if (x + 1 < width) {
                    yv = full_range ? (((int)y1[x + 1] << 8) + 128)
                                    : (298 * ((int)y1[x + 1] - 16) + 128);
                    r = pm_clamp8_asr8(yv + r_off);
                    g = pm_clamp8_asr8(yv + g_off);
                    b = pm_clamp8_asr8(yv + b_off);
                    d1[x + 1] = (unsigned short)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
                }
            }
        }
    }
}

PMEDIA_API int pm_convert_video_rgb565(const pm_video_frame *frame,
                                       unsigned short *dst_rgb565,
                                       int dst_stride_pixels)
{
    const PositronAccelVTable *vt;
    int chroma_w;
    int full_range;

    if (frame == NULL || dst_rgb565 == NULL) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (frame->size != 0 && frame->size < sizeof(*frame)) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (frame->format != PMEDIA_PIXEL_I420) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if (frame->width <= 0 || frame->height <= 0 ||
        dst_stride_pixels < frame->width) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    chroma_w = (frame->width + 1) >> 1;
    if (frame->plane[0] == NULL || frame->plane[1] == NULL || frame->plane[2] == NULL ||
        frame->stride[0] < frame->width ||
        frame->stride[1] < chroma_w ||
        frame->stride[2] < chroma_w) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    full_range = (frame->flags & PMEDIA_FRAME_FULL_RANGE) != 0 ? 1 : 0;
    vt = PositronAccel_IsProcessDisabled() ? NULL : PositronAccel_GetVTable();
    if (vt != NULL && vt->yuv420_to_rgb565 != NULL) {
        vt->yuv420_to_rgb565(dst_rgb565, dst_stride_pixels,
                             frame->plane[0], frame->stride[0],
                             frame->plane[1], frame->stride[1],
                             frame->plane[2], frame->stride[2],
                             frame->width, frame->height, full_range);
    } else {
        pm_yuv420_to_rgb565_c(dst_rgb565, dst_stride_pixels,
                              frame->plane[0], frame->stride[0],
                              frame->plane[1], frame->stride[1],
                              frame->plane[2], frame->stride[2],
                              frame->width, frame->height, full_range);
    }
    return PMEDIA_OK;
}

PMEDIA_API int pm_get_sync_stats(pm_session opaque_session,
                                 pm_sync_stats *out_stats)
{
    pm_session_impl *session;
    pm_position master_us;

    session = (pm_session_impl *)opaque_session;
    if (session == NULL || out_stats == NULL || out_stats->size < sizeof(*out_stats)) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (!session->sync_av) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
#ifdef PMEDIA_HAS_FFMPEG
    if (session->ffmpeg_active && session->ffmpeg != NULL) {
        int res;
        res = pmedia_ffmpeg_get_sync_stats((const pmedia_ffmpeg *)session->ffmpeg, out_stats);
        if (res == PMEDIA_OK && pm_sync_clock_query(session, &master_us)) {
            out_stats->master_clock_us = master_us;
        }
        return res;
    }
#endif
    memcpy(out_stats, &session->sync_stats, sizeof(*out_stats));
    out_stats->size = sizeof(*out_stats);
    if (pm_sync_clock_query(session, &master_us)) {
        out_stats->master_clock_us = master_us;
    } else {
        out_stats->master_clock_us = session->elapsed_us;
    }
    return PMEDIA_OK;
}
