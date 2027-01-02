#include "pmedia_waveout.h"

#include <mmsystem.h>
#include <stdlib.h>
#include <string.h>

#define PMEDIA_WAVEOUT_FRAMES 2048
#define PMEDIA_WAVEOUT_BUFFERS 2

struct pmedia_waveout {
    const unsigned char *input;
    int input_bytes;
    int data_offset;
    int data_bytes;
    int sample_rate;
    int channels;
    int bits_per_sample;
    int block_align;
    int total_frames;
    int cursor;
    int paused;
    int stopped;
    int prepared[PMEDIA_WAVEOUT_BUFFERS];
    int pending[PMEDIA_WAVEOUT_BUFFERS];
    int next_slot;
    HWAVEOUT device;
    WAVEHDR headers[PMEDIA_WAVEOUT_BUFFERS];
    unsigned char *buffers[PMEDIA_WAVEOUT_BUFFERS];
    unsigned char *callback_buffer;
    int buffer_bytes;
    pm_output_callbacks output;
};

static void pm_waveout_error(char *error_text,
                             int error_text_bytes,
                             const char *message)
{
    int length;

    if (error_text == NULL || error_text_bytes <= 0) return;
    if (message == NULL) message = "WaveOut backend failed";
    length = (int)strlen(message);
    if (length >= error_text_bytes) length = error_text_bytes - 1;
    memcpy(error_text, message, (size_t)length);
    error_text[length] = '\0';
}

static int pm_waveout_reset(pmedia_waveout *context)
{
    MMRESULT result;
    int slot;

    if (context == NULL || context->device == NULL) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    result = waveOutReset(context->device);
    if (result != MMSYSERR_NOERROR) return PMEDIA_ERROR_NATIVE;
    for (slot = 0; slot < PMEDIA_WAVEOUT_BUFFERS; slot++) {
        if (context->prepared[slot]) {
            result = waveOutUnprepareHeader(context->device,
                                            &context->headers[slot],
                                            sizeof(context->headers[slot]));
            if (result != MMSYSERR_NOERROR) return PMEDIA_ERROR_NATIVE;
            context->prepared[slot] = 0;
        }
        context->pending[slot] = 0;
        memset(&context->headers[slot], 0, sizeof(context->headers[slot]));
    }
    context->next_slot = 0;
    return PMEDIA_OK;
}

static int pm_waveout_collect_any(pmedia_waveout *context)
{
    MMRESULT result;
    int slot;

    if (context == NULL || context->device == NULL) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    for (slot = 0; slot < PMEDIA_WAVEOUT_BUFFERS; slot++) {
        if (!context->pending[slot]) continue;
        if ((context->headers[slot].dwFlags & WHDR_DONE) == 0) continue;
        result = waveOutUnprepareHeader(context->device,
                                        &context->headers[slot],
                                        sizeof(context->headers[slot]));
        if (result != MMSYSERR_NOERROR) return PMEDIA_ERROR_NATIVE;
        context->prepared[slot] = 0;
        context->pending[slot] = 0;
        memset(&context->headers[slot], 0, sizeof(context->headers[slot]));
    }
    return PMEDIA_OK;
}

int pmedia_waveout_open(const unsigned char *input,
                        int input_bytes,
                        int data_offset,
                        int data_bytes,
                        int sample_rate,
                        int channels,
                        int bits_per_sample,
                        int total_frames,
                        const pm_output_callbacks *output,
                        pmedia_waveout **out_context,
                        char *error_text,
                        int error_text_bytes)
{
    pmedia_waveout *context;
    WAVEFORMATEX format;
    MMRESULT result;
    int slot;

    if (out_context != NULL) *out_context = NULL;
    if (input == NULL || input_bytes <= 0 || out_context == NULL ||
        data_offset < 0 || data_bytes <= 0 ||
        data_offset > input_bytes || data_bytes > input_bytes - data_offset ||
        sample_rate <= 0 || (channels != 1 && channels != 2) ||
        (bits_per_sample != 8 && bits_per_sample != 16) ||
        total_frames <= 0) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    context = (pmedia_waveout *)calloc(1, sizeof(*context));
    if (context == NULL) {
        pm_waveout_error(error_text, error_text_bytes,
                         "WaveOut context allocation failed");
        return PMEDIA_ERROR_MEMORY;
    }
    context->input = input;
    context->input_bytes = input_bytes;
    context->data_offset = data_offset;
    context->data_bytes = data_bytes;
    context->sample_rate = sample_rate;
    context->channels = channels;
    context->bits_per_sample = bits_per_sample;
    context->block_align = channels * (bits_per_sample / 8);
    context->total_frames = total_frames;
    context->buffer_bytes = PMEDIA_WAVEOUT_FRAMES * context->block_align;
    for (slot = 0; slot < PMEDIA_WAVEOUT_BUFFERS; slot++) {
        context->buffers[slot] = (unsigned char *)malloc((size_t)context->buffer_bytes);
        if (context->buffers[slot] == NULL) {
            int j;
            pm_waveout_error(error_text, error_text_bytes,
                             "WaveOut buffer allocation failed");
            for (j = 0; j < slot; j++) free(context->buffers[j]);
            free(context);
            return PMEDIA_ERROR_MEMORY;
        }
    }
    if (output != NULL) memcpy(&context->output, output, sizeof(*output));
    if (bits_per_sample == 8 && context->output.audio != NULL) {
        context->callback_buffer = (unsigned char *)malloc(
            (size_t)(PMEDIA_WAVEOUT_FRAMES * channels * 2));
        if (context->callback_buffer == NULL) {
            for (slot = 0; slot < PMEDIA_WAVEOUT_BUFFERS; slot++) {
                free(context->buffers[slot]);
            }
            free(context);
            return PMEDIA_ERROR_MEMORY;
        }
    }
    memset(&format, 0, sizeof(format));
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = (WORD)channels;
    format.nSamplesPerSec = (DWORD)sample_rate;
    format.wBitsPerSample = (WORD)bits_per_sample;
    format.nBlockAlign = (WORD)context->block_align;
    format.nAvgBytesPerSec = (DWORD)(sample_rate * context->block_align);
    result = waveOutOpen(&context->device,
                         WAVE_MAPPER,
                         &format,
                         0,
                         0,
                         CALLBACK_NULL);
    if (result != MMSYSERR_NOERROR) {
        pm_waveout_error(error_text, error_text_bytes,
                         "WaveOut device rejected the PCM format");
        if (context->callback_buffer != NULL) free(context->callback_buffer);
        for (slot = 0; slot < PMEDIA_WAVEOUT_BUFFERS; slot++) {
            free(context->buffers[slot]);
        }
        free(context);
        return PMEDIA_ERROR_NATIVE;
    }
    *out_context = context;
    return PMEDIA_OK;
}

void pmedia_waveout_close(pmedia_waveout *context)
{
    int slot;

    if (context == NULL) return;
    if (context->device != NULL) {
        waveOutReset(context->device);
        for (slot = 0; slot < PMEDIA_WAVEOUT_BUFFERS; slot++) {
            if (context->prepared[slot]) {
                waveOutUnprepareHeader(context->device,
                                       &context->headers[slot],
                                       sizeof(context->headers[slot]));
                context->prepared[slot] = 0;
            }
        }
        waveOutClose(context->device);
        context->device = NULL;
    }
    for (slot = 0; slot < PMEDIA_WAVEOUT_BUFFERS; slot++) {
        if (context->buffers[slot] != NULL) free(context->buffers[slot]);
    }
    if (context->callback_buffer != NULL) free(context->callback_buffer);
    free(context);
}

int pmedia_waveout_pump(pmedia_waveout *context, int max_frames)
{
    int result;
    int frames;
    int bytes;
    int slot;
    int i;
    int any_pending;
    pm_audio_block block;
    int callback_result;
    MMRESULT wave_result;

    if (context == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (context->stopped) return PMEDIA_ERROR_STATE;
    if (context->paused) return PMEDIA_OK;
    result = pm_waveout_collect_any(context);
    if (result != PMEDIA_OK) return result;
    if (context->cursor >= context->total_frames) {
        any_pending = 0;
        for (i = 0; i < PMEDIA_WAVEOUT_BUFFERS; i++) {
            if (context->pending[i]) {
                any_pending = 1;
                break;
            }
        }
        return any_pending ? PMEDIA_WOULD_BLOCK : PMEDIA_EOF;
    }
    slot = -1;
    for (i = 0; i < PMEDIA_WAVEOUT_BUFFERS; i++) {
        int candidate = (context->next_slot + i) % PMEDIA_WAVEOUT_BUFFERS;
        if (!context->pending[candidate]) {
            slot = candidate;
            break;
        }
    }
    if (slot < 0) return PMEDIA_WOULD_BLOCK;
    frames = context->total_frames - context->cursor;
    if (frames > PMEDIA_WAVEOUT_FRAMES) frames = PMEDIA_WAVEOUT_FRAMES;
    if (max_frames > 0 && frames > max_frames) frames = max_frames;
    bytes = frames * context->block_align;
    if (bytes <= 0 || bytes > context->buffer_bytes ||
        context->data_offset + context->cursor * context->block_align <
            context->data_offset ||
        context->cursor * context->block_align > context->data_bytes - bytes) {
        return PMEDIA_ERROR_FORMAT;
    }
    memcpy(context->buffers[slot],
           context->input + context->data_offset +
               context->cursor * context->block_align,
           (size_t)bytes);
    memset(&block, 0, sizeof(block));
    block.size = sizeof(block);
    block.data = context->buffers[slot];
    block.bytes = bytes;
    block.samples = frames;
    block.sample_rate = context->sample_rate;
    block.channels = context->channels;
    block.pts_us = ((pm_position)context->cursor * 1000000) /
                   context->sample_rate;
    block.duration_us = ((pm_position)frames * 1000000) /
                        context->sample_rate;
    if (context->output.audio != NULL) {
        if (context->bits_per_sample == 8) {
            short *samples;
            samples = (short *)context->callback_buffer;
            for (i = 0; i < frames * context->channels; i++) {
                samples[i] = (short)(((int)context->buffers[slot][i] - 128) * 256);
            }
            block.data = context->callback_buffer;
            block.bytes = frames * context->channels * 2;
        }
        callback_result = context->output.audio(context->output.context, &block);
        if (callback_result < 0) return PMEDIA_ERROR_CALLBACK;
        if (callback_result == PMEDIA_CALLBACK_STOP) {
            context->paused = 1;
            return PMEDIA_CALLBACK_STOP;
        }
    }
    memset(&context->headers[slot], 0, sizeof(context->headers[slot]));
    context->headers[slot].lpData = (LPSTR)context->buffers[slot];
    context->headers[slot].dwBufferLength = (DWORD)bytes;
    wave_result = waveOutPrepareHeader(context->device,
                                       &context->headers[slot],
                                       sizeof(context->headers[slot]));
    if (wave_result != MMSYSERR_NOERROR) return PMEDIA_ERROR_NATIVE;
    context->prepared[slot] = 1;
    wave_result = waveOutWrite(context->device,
                               &context->headers[slot],
                               sizeof(context->headers[slot]));
    if (wave_result != MMSYSERR_NOERROR) {
        waveOutUnprepareHeader(context->device,
                               &context->headers[slot],
                               sizeof(context->headers[slot]));
        context->prepared[slot] = 0;
        memset(&context->headers[slot], 0, sizeof(context->headers[slot]));
        return PMEDIA_ERROR_NATIVE;
    }
    context->pending[slot] = 1;
    context->next_slot = (slot + 1) % PMEDIA_WAVEOUT_BUFFERS;
    context->cursor += frames;
    return PMEDIA_OK;
}

int pmedia_waveout_pause(pmedia_waveout *context)
{
    if (context == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (waveOutPause(context->device) != MMSYSERR_NOERROR) {
        return PMEDIA_ERROR_NATIVE;
    }
    context->paused = 1;
    return PMEDIA_OK;
}

int pmedia_waveout_resume(pmedia_waveout *context)
{
    if (context == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (waveOutRestart(context->device) != MMSYSERR_NOERROR) {
        return PMEDIA_ERROR_NATIVE;
    }
    context->paused = 0;
    return PMEDIA_OK;
}

int pmedia_waveout_stop(pmedia_waveout *context)
{
    int result;

    if (context == NULL) return PMEDIA_ERROR_ARGUMENT;
    result = pm_waveout_reset(context);
    if (result != PMEDIA_OK) return result;
    context->stopped = 1;
    return PMEDIA_OK;
}

int pmedia_waveout_seek(pmedia_waveout *context, pm_position position_us)
{
    pm_position frame;
    int result;

    if (context == NULL || position_us < 0) return PMEDIA_ERROR_ARGUMENT;
    result = pm_waveout_reset(context);
    if (result != PMEDIA_OK) return result;
    frame = (position_us * (pm_position)context->sample_rate) / 1000000;
    if (frame > context->total_frames) frame = context->total_frames;
    context->cursor = (int)frame;
    return PMEDIA_OK;
}

static int pm_waveout_query_hw_samples(HWAVEOUT device,
                                       int sample_rate,
                                       int block_align,
                                       pm_position *out_samples)
{
    MMTIME mmt;
    MMRESULT mr;

    if (device == NULL || sample_rate <= 0 || block_align <= 0 || out_samples == NULL) {
        return 0;
    }
    memset(&mmt, 0, sizeof(mmt));
    mmt.wType = TIME_SAMPLES;
    mr = waveOutGetPosition(device, &mmt, sizeof(mmt));
    if (mr != MMSYSERR_NOERROR) return 0;
    if (mmt.wType == TIME_SAMPLES) {
        *out_samples = (pm_position)mmt.u.sample;
        return 1;
    }
    if (mmt.wType == TIME_BYTES) {
        *out_samples = (pm_position)(mmt.u.cb / (DWORD)block_align);
        return 1;
    }
    if (mmt.wType == TIME_MS) {
        *out_samples = ((pm_position)mmt.u.ms * (pm_position)sample_rate) / 1000;
        return 1;
    }
    return 0;
}

int pmedia_waveout_get_clock_us(pmedia_waveout *context, pm_position *out_clock_us)
{
    pm_position hw_samples;
    pm_position clock_us;

    if (context == NULL || out_clock_us == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (context->device == NULL || context->sample_rate <= 0) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    if (pm_waveout_query_hw_samples(context->device, context->sample_rate,
                                    context->block_align, &hw_samples)) {
        clock_us = (hw_samples * 1000000) / (pm_position)context->sample_rate;
        if (clock_us > ((pm_position)context->cursor * 1000000) / (pm_position)context->sample_rate) {
            clock_us = ((pm_position)context->cursor * 1000000) / (pm_position)context->sample_rate;
        }
        *out_clock_us = clock_us;
        return PMEDIA_OK;
    }
    *out_clock_us = ((pm_position)context->cursor * 1000000) / (pm_position)context->sample_rate;
    return PMEDIA_OK;
}

/* =========================================================================
 * Generic multi-buffered S16LE WaveOut sink (ABI 1.5, Stage M1)
 * ========================================================================= */

#define PMEDIA_SINK_BUFFERS 8
#define PMEDIA_SINK_COALESCE_BYTES 16384
#define PMEDIA_SINK_MAX_BYTES (8192 * 2 * 2)

struct pmedia_waveout_sink {
    HWAVEOUT device;
    int opened;
    int sample_rate;
    int channels;
    int block_align;
    int paused;
    int stopped;
    int next_slot;
    int prepared[PMEDIA_SINK_BUFFERS];
    int pending[PMEDIA_SINK_BUFFERS];
    int slot_samples[PMEDIA_SINK_BUFFERS];
    WAVEHDR headers[PMEDIA_SINK_BUFFERS];
    unsigned char *buffers[PMEDIA_SINK_BUFFERS];
    int buffer_caps[PMEDIA_SINK_BUFFERS];
    unsigned char *stage_buf;
    int stage_cap;
    int stage_bytes;
    int stage_samples;
    pm_position stage_pts_us;
    int clock_anchored;
    pm_position base_pts_us;
    pm_position queued_samples;
    pm_position completed_samples;
    pm_position last_clock_us;
};

void pmedia_waveout_scale_s16le(short *dst,
                                const short *src,
                                int total_samples,
                                int volume,
                                int muted)
{
    int gain;
    int i;
    int v;

    if (dst == NULL || src == NULL || total_samples <= 0) return;
    if (muted || volume <= 0) {
        memset(dst, 0, (size_t)total_samples * sizeof(short));
        return;
    }
    if (volume >= PMEDIA_VOLUME_MAX) {
        if (dst != src) {
            memcpy(dst, src, (size_t)total_samples * sizeof(short));
        }
        return;
    }
    gain = volume;
    for (i = 0; i < total_samples; i++) {
        v = ((int)src[i] * gain + 32768) >> 16;
        if (v < -32768) v = -32768;
        else if (v > 32767) v = 32767;
        dst[i] = (short)v;
    }
}

pmedia_waveout_sink *pmedia_waveout_sink_create(void)
{
    return (pmedia_waveout_sink *)calloc(1, sizeof(pmedia_waveout_sink));
}

static int pm_sink_reset_internal(pmedia_waveout_sink *sink)
{
    MMRESULT mr;
    int slot;

    if (sink == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (sink->opened && sink->device != NULL) {
        mr = waveOutReset(sink->device);
        if (mr != MMSYSERR_NOERROR) return PMEDIA_ERROR_NATIVE;
        for (slot = 0; slot < PMEDIA_SINK_BUFFERS; slot++) {
            if (sink->prepared[slot]) {
                mr = waveOutUnprepareHeader(sink->device,
                                            &sink->headers[slot],
                                            sizeof(sink->headers[slot]));
                if (mr != MMSYSERR_NOERROR) return PMEDIA_ERROR_NATIVE;
                sink->prepared[slot] = 0;
            }
            sink->pending[slot] = 0;
            sink->slot_samples[slot] = 0;
            memset(&sink->headers[slot], 0, sizeof(sink->headers[slot]));
        }
        /* waveOutReset clears hardware pause state on Windows/WinCE. */
        if (sink->paused) {
            waveOutPause(sink->device);
        }
    }
    sink->next_slot = 0;
    sink->stage_bytes = 0;
    sink->stage_samples = 0;
    sink->stage_pts_us = 0;
    sink->clock_anchored = 0;
    sink->base_pts_us = 0;
    sink->queued_samples = 0;
    sink->completed_samples = 0;
    sink->last_clock_us = 0;
    return PMEDIA_OK;
}

void pmedia_waveout_sink_close(pmedia_waveout_sink *sink)
{
    int slot;

    if (sink == NULL) return;
    if (sink->opened && sink->device != NULL) {
        waveOutReset(sink->device);
        for (slot = 0; slot < PMEDIA_SINK_BUFFERS; slot++) {
            if (sink->prepared[slot]) {
                waveOutUnprepareHeader(sink->device,
                                       &sink->headers[slot],
                                       sizeof(sink->headers[slot]));
                sink->prepared[slot] = 0;
            }
        }
        waveOutClose(sink->device);
        sink->device = NULL;
        sink->opened = 0;
    }
    for (slot = 0; slot < PMEDIA_SINK_BUFFERS; slot++) {
        if (sink->buffers[slot] != NULL) {
            free(sink->buffers[slot]);
            sink->buffers[slot] = NULL;
        }
    }
    if (sink->stage_buf != NULL) {
        free(sink->stage_buf);
        sink->stage_buf = NULL;
    }
    free(sink);
}

int pmedia_waveout_sink_collect(pmedia_waveout_sink *sink)
{
    MMRESULT mr;
    int slot;

    if (sink == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (!sink->opened || sink->device == NULL) return PMEDIA_OK;
    for (slot = 0; slot < PMEDIA_SINK_BUFFERS; slot++) {
        if (!sink->pending[slot]) continue;
        if ((sink->headers[slot].dwFlags & WHDR_DONE) == 0) continue;
        mr = waveOutUnprepareHeader(sink->device,
                                    &sink->headers[slot],
                                    sizeof(sink->headers[slot]));
        if (mr != MMSYSERR_NOERROR) return PMEDIA_ERROR_NATIVE;
        sink->completed_samples += (pm_position)sink->slot_samples[slot];
        sink->slot_samples[slot] = 0;
        sink->prepared[slot] = 0;
        sink->pending[slot] = 0;
        memset(&sink->headers[slot], 0, sizeof(sink->headers[slot]));
    }
    return PMEDIA_OK;
}

int pmedia_waveout_sink_has_free_slot(pmedia_waveout_sink *sink)
{
    int slot;

    if (sink == NULL) return 0;
    if (!sink->opened) return 1;
    for (slot = 0; slot < PMEDIA_SINK_BUFFERS; slot++) {
        if (!sink->pending[slot]) return 1;
    }
    return 0;
}

int pmedia_waveout_sink_is_busy(pmedia_waveout_sink *sink)
{
    int slot;

    if (sink == NULL || !sink->opened) return 0;
    if (sink->stage_bytes > 0) return 1;
    for (slot = 0; slot < PMEDIA_SINK_BUFFERS; slot++) {
        if (sink->pending[slot]) return 1;
    }
    return 0;
}

static int pm_sink_ensure_open(pmedia_waveout_sink *sink,
                               int sample_rate,
                               int channels,
                               char *error_text,
                               int error_text_bytes)
{
    WAVEFORMATEX format;
    MMRESULT mr;

    if (sample_rate <= 0 || (channels != 1 && channels != 2)) {
        pm_waveout_error(error_text, error_text_bytes,
                         "WaveOut sink requires 1-2 channels and positive sample rate");
        return PMEDIA_ERROR_FORMAT;
    }
    if (sink->opened) {
        if (sink->sample_rate != sample_rate || sink->channels != channels) {
            pm_waveout_error(error_text, error_text_bytes,
                             "WaveOut sink audio format changed mid-stream");
            return PMEDIA_ERROR_FORMAT;
        }
        return PMEDIA_OK;
    }
    memset(&format, 0, sizeof(format));
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = (WORD)channels;
    format.nSamplesPerSec = (DWORD)sample_rate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = (WORD)(channels * 2);
    format.nAvgBytesPerSec = (DWORD)(sample_rate * channels * 2);
    mr = waveOutOpen(&sink->device, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR) {
        pm_waveout_error(error_text, error_text_bytes,
                         "WaveOut device rejected the S16LE audio format");
        return PMEDIA_ERROR_NATIVE;
    }
    sink->opened = 1;
    sink->sample_rate = sample_rate;
    sink->channels = channels;
    sink->block_align = channels * 2;
    if (sink->paused) {
        waveOutPause(sink->device);
    }
    return PMEDIA_OK;
}

static int pm_sink_find_free_slot(pmedia_waveout_sink *sink)
{
    int i;
    for (i = 0; i < PMEDIA_SINK_BUFFERS; i++) {
        int cand;
        cand = (sink->next_slot + i) % PMEDIA_SINK_BUFFERS;
        if (!sink->pending[cand]) {
            return cand;
        }
    }
    return -1;
}

static int pm_sink_submit_raw(pmedia_waveout_sink *sink,
                              const unsigned char *pcm_bytes,
                              int byte_count,
                              int sample_count,
                              pm_position pts_us,
                              char *error_text,
                              int error_text_bytes)
{
    int slot;
    MMRESULT mr;

    slot = pm_sink_find_free_slot(sink);
    if (slot < 0) return PMEDIA_WOULD_BLOCK;

    if (sink->buffer_caps[slot] < byte_count) {
        unsigned char *grown;
        grown = (unsigned char *)realloc(sink->buffers[slot], (size_t)byte_count);
        if (grown == NULL) {
            pm_waveout_error(error_text, error_text_bytes,
                             "WaveOut sink slot allocation failed");
            return PMEDIA_ERROR_MEMORY;
        }
        sink->buffers[slot] = grown;
        sink->buffer_caps[slot] = byte_count;
    }
    memcpy(sink->buffers[slot], pcm_bytes, (size_t)byte_count);

    memset(&sink->headers[slot], 0, sizeof(sink->headers[slot]));
    sink->headers[slot].lpData = (LPSTR)sink->buffers[slot];
    sink->headers[slot].dwBufferLength = (DWORD)byte_count;
    mr = waveOutPrepareHeader(sink->device,
                              &sink->headers[slot],
                              sizeof(sink->headers[slot]));
    if (mr != MMSYSERR_NOERROR) {
        pm_waveout_error(error_text, error_text_bytes,
                         "waveOutPrepareHeader failed");
        return PMEDIA_ERROR_NATIVE;
    }
    sink->prepared[slot] = 1;
    mr = waveOutWrite(sink->device,
                      &sink->headers[slot],
                      sizeof(sink->headers[slot]));
    if (mr != MMSYSERR_NOERROR) {
        waveOutUnprepareHeader(sink->device,
                               &sink->headers[slot],
                               sizeof(sink->headers[slot]));
        sink->prepared[slot] = 0;
        memset(&sink->headers[slot], 0, sizeof(sink->headers[slot]));
        pm_waveout_error(error_text, error_text_bytes,
                         "waveOutWrite failed");
        return PMEDIA_ERROR_NATIVE;
    }
    if (!sink->clock_anchored) {
        sink->base_pts_us = pts_us >= 0 ? pts_us : 0;
        sink->last_clock_us = sink->base_pts_us;
        sink->clock_anchored = 1;
    }
    sink->pending[slot] = 1;
    sink->slot_samples[slot] = sample_count;
    sink->queued_samples += (pm_position)sample_count;
    sink->next_slot = (slot + 1) % PMEDIA_SINK_BUFFERS;
    return PMEDIA_OK;
}

int pmedia_waveout_sink_flush(pmedia_waveout_sink *sink,
                              char *error_text,
                              int error_text_bytes)
{
    int res;

    if (sink == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (!sink->opened || sink->stage_bytes <= 0) return PMEDIA_OK;
    res = pmedia_waveout_sink_collect(sink);
    if (res != PMEDIA_OK) return res;
    res = pm_sink_submit_raw(sink, sink->stage_buf, sink->stage_bytes,
                             sink->stage_samples, sink->stage_pts_us,
                             error_text, error_text_bytes);
    if (res == PMEDIA_OK) {
        sink->stage_bytes = 0;
        sink->stage_samples = 0;
        sink->stage_pts_us = 0;
    }
    return res;
}

int pmedia_waveout_sink_write(pmedia_waveout_sink *sink,
                              const pm_audio_block *block,
                              int volume,
                              int muted,
                              char *error_text,
                              int error_text_bytes)
{
    int res;
    int expected_bytes;
    int need_cap;

    if (sink == NULL || block == NULL || block->data == NULL ||
        block->bytes <= 0 || block->samples <= 0) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (sink->stopped) return PMEDIA_ERROR_STATE;
    if (block->bytes > PMEDIA_SINK_MAX_BYTES) {
        pm_waveout_error(error_text, error_text_bytes,
                         "WaveOut sink audio block exceeds 32 KiB limit");
        return PMEDIA_ERROR_LIMIT;
    }
    res = pm_sink_ensure_open(sink, block->sample_rate, block->channels,
                              error_text, error_text_bytes);
    if (res != PMEDIA_OK) return res;

    expected_bytes = block->samples * sink->block_align;
    if (block->bytes != expected_bytes) {
        pm_waveout_error(error_text, error_text_bytes,
                         "WaveOut sink audio block byte size mismatch");
        return PMEDIA_ERROR_FORMAT;
    }
    res = pmedia_waveout_sink_collect(sink);
    if (res != PMEDIA_OK) return res;

    /* Ensure a hardware slot is free before accepting new audio so callers
     * receive clean backpressure once all 8 x 16 KiB (~743 ms) slots fill. */
    if (pm_sink_find_free_slot(sink) < 0) {
        return PMEDIA_WOULD_BLOCK;
    }

    /* If appending would overflow 32 KiB max buffer, flush current stage first. */
    if (sink->stage_bytes > 0 &&
        sink->stage_bytes + block->bytes > PMEDIA_SINK_MAX_BYTES) {
        res = pmedia_waveout_sink_flush(sink, error_text, error_text_bytes);
        if (res != PMEDIA_OK) return res;
        if (pm_sink_find_free_slot(sink) < 0) return PMEDIA_WOULD_BLOCK;
    }

    need_cap = sink->stage_bytes + block->bytes;
    if (sink->stage_cap < need_cap) {
        int alloc_cap;
        unsigned char *grown;
        alloc_cap = need_cap < PMEDIA_SINK_COALESCE_BYTES ?
                    PMEDIA_SINK_COALESCE_BYTES : need_cap;
        grown = (unsigned char *)realloc(sink->stage_buf, (size_t)alloc_cap);
        if (grown == NULL) {
            pm_waveout_error(error_text, error_text_bytes,
                             "WaveOut sink staging buffer allocation failed");
            return PMEDIA_ERROR_MEMORY;
        }
        sink->stage_buf = grown;
        sink->stage_cap = alloc_cap;
    }
    if (sink->stage_bytes == 0) {
        sink->stage_pts_us = block->pts_us >= 0 ? block->pts_us : 0;
    }
    if (!sink->clock_anchored) {
        sink->base_pts_us = block->pts_us >= 0 ? block->pts_us : 0;
        sink->last_clock_us = sink->base_pts_us;
        sink->clock_anchored = 1;
    }
    pmedia_waveout_scale_s16le((short *)(sink->stage_buf + sink->stage_bytes),
                               (const short *)block->data,
                               block->samples * sink->channels,
                               volume, muted);
    sink->stage_bytes += block->bytes;
    sink->stage_samples += block->samples;

    /* Coalesce micro-frames (e.g. 23 ms AAC packets) into >= 16 KiB (~93 ms)
     * DMA chunks so WM6 WaveAPI drivers never click/stutter on 4 KiB churn. */
    if (sink->stage_bytes >= PMEDIA_SINK_COALESCE_BYTES) {
        return pmedia_waveout_sink_flush(sink, error_text, error_text_bytes);
    }
    return PMEDIA_OK;
}

int pmedia_waveout_sink_pause(pmedia_waveout_sink *sink)
{
    if (sink == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (sink->opened && sink->device != NULL && !sink->paused) {
        if (waveOutPause(sink->device) != MMSYSERR_NOERROR) {
            return PMEDIA_ERROR_NATIVE;
        }
    }
    sink->paused = 1;
    return PMEDIA_OK;
}

int pmedia_waveout_sink_resume(pmedia_waveout_sink *sink)
{
    if (sink == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (sink->opened && sink->device != NULL && sink->paused) {
        if (waveOutRestart(sink->device) != MMSYSERR_NOERROR) {
            return PMEDIA_ERROR_NATIVE;
        }
    }
    sink->paused = 0;
    return PMEDIA_OK;
}

int pmedia_waveout_sink_reset(pmedia_waveout_sink *sink)
{
    return pm_sink_reset_internal(sink);
}

int pmedia_waveout_sink_stop(pmedia_waveout_sink *sink)
{
    int res;

    if (sink == NULL) return PMEDIA_ERROR_ARGUMENT;
    sink->paused = 0;
    res = pm_sink_reset_internal(sink);
    if (res != PMEDIA_OK) return res;
    sink->stopped = 1;
    return PMEDIA_OK;
}

int pmedia_waveout_sink_get_clock_us(pmedia_waveout_sink *sink,
                                     pm_position *out_clock_us)
{
    pm_position hw_samples;
    pm_position played_us;
    pm_position max_us;

    if (sink == NULL || out_clock_us == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (!sink->opened || !sink->clock_anchored || sink->sample_rate <= 0) {
        return PMEDIA_ERROR_UNSUPPORTED;
    }
    (void)pmedia_waveout_sink_collect(sink);
    max_us = sink->base_pts_us +
             ((sink->queued_samples + (pm_position)sink->stage_samples) * 1000000) /
             (pm_position)sink->sample_rate;
    if (pm_waveout_query_hw_samples(sink->device, sink->sample_rate,
                                    sink->block_align, &hw_samples)) {
        played_us = sink->base_pts_us +
                    (hw_samples * 1000000) / (pm_position)sink->sample_rate;
    } else {
        played_us = sink->base_pts_us +
                    (sink->completed_samples * 1000000) / (pm_position)sink->sample_rate;
    }
    if (played_us > max_us) played_us = max_us;
    if (played_us < sink->last_clock_us) played_us = sink->last_clock_us;
    sink->last_clock_us = played_us;
    *out_clock_us = played_us;
    return PMEDIA_OK;
}
