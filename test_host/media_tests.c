#include <windows.h>
#include <string.h>
#include <stdlib.h>
#include <wchar.h>
#include <stdio.h>

#include "positron_media.h"
#include "positron_accel_loader.h"

typedef struct media_fixture_source {
    const unsigned char *data;
    int bytes;
    int position;
    int read_mode;
    int seek_mode;
    int read_chunk;
} media_fixture_source;

typedef struct media_fixture_output {
    int blocks;
    int samples;
    int errors;
    int channels;
    int callback_result;
    int eof_events;
    int error_events;
    int error_callbacks;
    int last_error;
    int stopped_events;
    short pcm[16];
    int pcm_count;
    pm_position pts_us;
    pm_position duration_us;
} media_fixture_output;

static const unsigned char g_media_fixture_wav[] = {
    'R','I','F','F', 44,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x40,0x1f,0,0,
    0x80,0x3e,0,0, 2,0, 16,0,
    'd','a','t','a', 8,0,0,0, 0,0, 0,0, 0,0, 0,0
};

static int media_fixture_read(void *context,
                              unsigned char *destination,
                              int capacity,
                              int *out_read)
{
    media_fixture_source *source;
    int amount;

    source = (media_fixture_source *)context;
    if (source == NULL || destination == NULL || out_read == NULL ||
        capacity < 0) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    amount = source->bytes - source->position;
    *out_read = 0;
    if (source->read_mode == 1) return PMEDIA_WOULD_BLOCK;
    if (source->read_mode == 2) return PMEDIA_ERROR_IO;
    if (source->read_mode == 3) {
        *out_read = capacity + 1;
        return PMEDIA_OK;
    }
    if (source->read_mode == 4) return PMEDIA_OK;
    if (amount > capacity) amount = capacity;
    if (amount > (source->read_chunk > 0 ? source->read_chunk : 3)) {
        amount = source->read_chunk > 0 ? source->read_chunk : 3;
    }
    if (amount > 0) {
        memcpy(destination, source->data + source->position, (size_t)amount);
        source->position += amount;
    }
    *out_read = amount;
    return source->position == source->bytes ? PMEDIA_EOF : PMEDIA_OK;
}

static int media_fixture_seek(void *context,
                              pm_position offset,
                              int origin,
                              pm_position *out_position)
{
    media_fixture_source *source;
    pm_position position;

    source = (media_fixture_source *)context;
    if (source == NULL || out_position == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (source->seek_mode == 1 || (source->seek_mode == 2 && offset != 0)) {
        return PMEDIA_ERROR_IO;
    }
    if (origin == PMEDIA_SEEK_SET) position = offset;
    else if (origin == PMEDIA_SEEK_CUR) position = source->position + offset;
    else if (origin == PMEDIA_SEEK_END) position = source->bytes + offset;
    else return PMEDIA_ERROR_ARGUMENT;
    if (position < 0 || position > source->bytes) return PMEDIA_ERROR_IO;
    source->position = (int)position;
    *out_position = position;
    return PMEDIA_OK;
}

static int media_fixture_tell(void *context, pm_position *out_position)
{
    media_fixture_source *source;
    if (context == NULL || out_position == NULL) return PMEDIA_ERROR_ARGUMENT;
    source = (media_fixture_source *)context;
    *out_position = source->position;
    return PMEDIA_OK;
}

static int media_fixture_size(void *context, pm_position *out_size)
{
    media_fixture_source *source;
    if (context == NULL || out_size == NULL) return PMEDIA_ERROR_ARGUMENT;
    source = (media_fixture_source *)context;
    *out_size = source->bytes;
    return PMEDIA_OK;
}

static int media_fixture_audio(void *context, const pm_audio_block *block)
{
    media_fixture_output *output;
    int i;
    int channels;

    output = (media_fixture_output *)context;
    channels = output != NULL && output->channels != 0 ? output->channels : 1;
    if (output == NULL || block == NULL || block->sample_rate != 8000 ||
        block->channels != channels || block->bytes != block->samples * channels * 2 ||
        block->samples <= 0 || block->data == NULL) {
        if (output != NULL) output->errors++;
        return PMEDIA_ERROR_CALLBACK;
    }
    output->blocks++;
    output->samples += block->samples;
    output->pts_us = block->pts_us;
    output->duration_us = block->duration_us;
    for (i = 0; i < block->samples * channels && output->pcm_count < 16; i++) {
        output->pcm[output->pcm_count++] = (short)
            ((unsigned int)block->data[i * 2] |
             ((unsigned int)block->data[i * 2 + 1] << 8));
    }
    return output->callback_result;
}

static void media_fixture_event(void *context, int event, int value)
{
    media_fixture_output *output;
    output = (media_fixture_output *)context;
    if (event == PMEDIA_EVENT_EOF) output->eof_events++;
    if (event == PMEDIA_EVENT_STOPPED) output->stopped_events++;
    if (event == PMEDIA_EVENT_ERROR) {
        output->error_events++;
        output->last_error = value;
    }
}

static void media_fixture_error(void *context, int error, const char *message)
{
    media_fixture_output *output;
    output = (media_fixture_output *)context;
    output->error_callbacks++;
    output->last_error = error;
    if (message == NULL || message[0] == '\0') output->errors++;
}

static void media_fixture_source_init(media_fixture_source *source)
{
    memset(source, 0, sizeof(*source));
    source->data = g_media_fixture_wav;
    source->bytes = sizeof(g_media_fixture_wav);
}

BOOL test1312_media_wav_callback_contract(void)
{
    media_fixture_source source_data;
    media_fixture_output output_data;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_probe_info probe;
    pm_stream_info info;
    pm_capabilities capabilities;
    pm_session session;
    pm_session auto_session;
    int result;
    BOOL ok;

    media_fixture_source_init(&source_data);
    memset(&source, 0, sizeof(source));
    source.size = sizeof(source);
    source.context = &source_data;
    source.read = media_fixture_read;
    source.seek = media_fixture_seek;
    source.tell = media_fixture_tell;
    source.size_callback = media_fixture_size;
    source_data.position = 1;
    memset(&probe, 0, sizeof(probe));
    probe.size = sizeof(probe);
    result = pm_probe(&source, &probe);
    ok = result == PMEDIA_OK && source_data.position == 1 &&
         probe.stream.container == PMEDIA_CONTAINER_WAV &&
         probe.stream.audio_codec == PMEDIA_CODEC_PCM &&
         probe.capabilities.soft_audio_available != 0;
    if (!ok) return FALSE;

    source_data.position = 0;
    memset(&output_data, 0, sizeof(output_data));
    memset(&output, 0, sizeof(output));
    output.size = sizeof(output);
    output.context = &output_data;
    output.audio = media_fixture_audio;
    memset(&options, 0, sizeof(options));
    options.size = sizeof(options);
    options.backend = PMEDIA_BACKEND_SOFT;
    session = NULL;
    result = pm_open(&source, &options, &output, &session);
    if (result != PMEDIA_OK || session == NULL) return FALSE;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    memset(&capabilities, 0, sizeof(capabilities));
    capabilities.size = sizeof(capabilities);
    ok = pm_get_stream_info(session, &info) == PMEDIA_OK &&
         pm_get_capabilities(session, &capabilities) == PMEDIA_OK &&
         pm_get_backend(session) == PMEDIA_BACKEND_SOFT &&
         info.sample_rate == 8000 && capabilities.soft_audio_available != 0;
    if (ok) ok = pm_pause(session) == PMEDIA_OK &&
        pm_pump(session, 0, 1000) == PMEDIA_OK && output_data.blocks == 0;
    if (ok) ok = pm_resume(session) == PMEDIA_OK &&
        pm_pump(session, 0, 1000) == PMEDIA_OK &&
        output_data.samples == 4 && output_data.errors == 0;
    if (ok) ok = pm_seek(session, 0) == PMEDIA_OK &&
        pm_pump(session, 0, 1000) == PMEDIA_OK &&
        output_data.samples == 8 && pm_stop(session) == PMEDIA_OK &&
        pm_pump(session, 0, 1000) == PMEDIA_ERROR_STATE;
    result = pm_close(session);
    if (!ok || result != PMEDIA_OK) return FALSE;

    media_fixture_source_init(&source_data);
    auto_session = NULL;
    memset(&options, 0, sizeof(options));
    options.size = sizeof(options);
    options.backend = PMEDIA_BACKEND_AUTO;
    result = pm_open(&source, &options, &output, &auto_session);
    if (result != PMEDIA_OK || auto_session == NULL) return FALSE;
    ok = pm_get_backend(auto_session) == PMEDIA_BACKEND_NATIVE ||
         pm_get_backend(auto_session) == PMEDIA_BACKEND_SOFT;
    if (pm_close(auto_session) != PMEDIA_OK) ok = FALSE;
    return ok;
}

static const unsigned char g_media_fixture_u8[] = {
    'R','I','F','F', 40,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x40,0x1f,0,0,
    0x40,0x1f,0,0, 1,0, 8,0,
    'd','a','t','a', 4,0,0,0, 0,128,255,64
};

static const unsigned char g_media_fixture_stereo[] = {
    'R','I','F','F', 44,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0, 1,0, 2,0, 0x40,0x1f,0,0,
    0x00,0x7d,0,0, 4,0, 16,0,
    'd','a','t','a', 8,0,0,0, 0,128,255,127, 0,0,1,0
};

static const char *g_media_contract_error = "media contract not run";

const char *test1331_media_last_error(void)
{
    return g_media_contract_error;
}

static void media_contract_init(media_fixture_source *input,
                                media_fixture_output *sink,
                                pm_source_callbacks *source,
                                pm_output_callbacks *output,
                                pm_open_options *options)
{
    media_fixture_source_init(input);
    memset(sink, 0, sizeof(*sink));
    memset(source, 0, sizeof(*source));
    source->size = sizeof(*source);
    source->context = input;
    source->read = media_fixture_read;
    source->seek = media_fixture_seek;
    source->tell = media_fixture_tell;
    source->size_callback = media_fixture_size;
    memset(output, 0, sizeof(*output));
    output->size = sizeof(*output);
    output->context = sink;
    output->audio = media_fixture_audio;
    output->event = media_fixture_event;
    output->error = media_fixture_error;
    memset(options, 0, sizeof(*options));
    options->size = sizeof(*options);
    options->backend = PMEDIA_BACKEND_SOFT;
}

static BOOL media_contract_drain(pm_session session)
{
    DWORD start;
    int result;
    start = GetTickCount();
    do {
        result = pm_pump(session, (pm_position)GetTickCount() * 1000, 2000);
        if (result == PMEDIA_EOF) return TRUE;
        if (result != PMEDIA_OK && result != PMEDIA_WOULD_BLOCK) return FALSE;
        Sleep(1);
    } while (GetTickCount() - start < 5000);
    return FALSE;
}

BOOL test1331_media_io_pcm_contract(void (*progress)(const char *))
{
    media_fixture_source input;
    media_fixture_output sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_probe_info probe;
    pm_probe_info unchanged;
    pm_session session;
    unsigned char damaged[sizeof(g_media_fixture_stereo)];
    int mode;
    int backend;
    int expected;
    int result;
    int iteration;
    BOOL ok;

    session = NULL;
    g_media_contract_error = "ABI/null guards";
    if (progress != NULL) progress(g_media_contract_error);
    if (pm_abi_version() != PMEDIA_ABI_VERSION ||
        pm_close(NULL) != PMEDIA_ERROR_ARGUMENT ||
        pm_pump(NULL, 0, 1000) != PMEDIA_ERROR_ARGUMENT ||
        pm_pause(NULL) != PMEDIA_ERROR_ARGUMENT ||
        pm_resume(NULL) != PMEDIA_ERROR_ARGUMENT ||
        pm_stop(NULL) != PMEDIA_ERROR_ARGUMENT ||
        pm_seek(NULL, 0) != PMEDIA_ERROR_ARGUMENT ||
        pm_get_backend(NULL) != PMEDIA_BACKEND_NONE) return FALSE;

    g_media_contract_error = "source failure codes and unchanged probe output";
    if (progress != NULL) progress(g_media_contract_error);
    for (mode = 1; mode <= 4; mode++) {
        expected = mode == 1 || mode == 4 ? PMEDIA_WOULD_BLOCK : PMEDIA_ERROR_IO;
        for (backend = PMEDIA_BACKEND_AUTO; backend <= PMEDIA_BACKEND_SOFT; backend++) {
            media_contract_init(&input, &sink, &source, &output, &options);
            input.read_mode = mode;
            options.backend = backend;
            result = pm_open(&source, &options, &output, &session);
            if (session != NULL) { pm_close(session); return FALSE; }
            if (result != expected || sink.error_callbacks != 1 ||
                sink.error_events != 1 || sink.last_error != expected) return FALSE;
            memset(&probe, 0xa5, sizeof(probe));
            probe.size = sizeof(probe);
            unchanged = probe;
            if (pm_probe(&source, &probe) != expected ||
                memcmp(&probe, &unchanged, sizeof(probe)) != 0) return FALSE;
        }
    }

    g_media_contract_error = "seek failure and probe restore failure";
    if (progress != NULL) progress(g_media_contract_error);
    media_contract_init(&input, &sink, &source, &output, &options);
    input.seek_mode = 1;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_NOT_SEEKABLE ||
        session != NULL) goto fail;
    input.seek_mode = 2;
    input.position = 1;
    memset(&probe, 0xa5, sizeof(probe));
    probe.size = sizeof(probe);
    unchanged = probe;
    if (pm_probe(&source, &probe) != PMEDIA_ERROR_NOT_SEEKABLE ||
        memcmp(&probe, &unchanged, sizeof(probe)) != 0) goto fail;

    g_media_contract_error = "non-seek PCM8 contents, PTS, EOF and seek replay";
    if (progress != NULL) progress(g_media_contract_error);
    media_contract_init(&input, &sink, &source, &output, &options);
    input.data = g_media_fixture_u8;
    input.bytes = sizeof(g_media_fixture_u8);
    source.seek = NULL;
    source.tell = NULL;
    source.size_callback = NULL;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
    if (pm_pump(session, 0, -1) != PMEDIA_ERROR_ARGUMENT || sink.blocks != 0 ||
        !media_contract_drain(session) || sink.errors != 0 || sink.pcm_count != 4 ||
        sink.pcm[0] != -32768 || sink.pcm[1] != 0 || sink.pcm[2] != 32512 ||
        sink.pcm[3] != -16384 || sink.pts_us != 0 || sink.duration_us != 500 ||
        sink.eof_events != 1 || pm_pump(session, 0, 1000) != PMEDIA_EOF ||
        sink.eof_events != 1 || pm_seek(session, -1) != PMEDIA_ERROR_ARGUMENT ||
        pm_seek(session, 0) != PMEDIA_OK || !media_contract_drain(session) ||
        sink.eof_events != 2 || sink.samples != 8 ||
        pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK ||
        sink.stopped_events != 1 || pm_pause(session) != PMEDIA_ERROR_STATE ||
        pm_resume(session) != PMEDIA_ERROR_STATE ||
        pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
        pm_pump(session, 0, 1000) != PMEDIA_ERROR_STATE) goto fail;
    pm_close(session);
    session = NULL;

    g_media_contract_error = "stereo sample order and partial seek timestamp";
    if (progress != NULL) progress(g_media_contract_error);
    media_contract_init(&input, &sink, &source, &output, &options);
    input.data = g_media_fixture_stereo;
    input.bytes = sizeof(g_media_fixture_stereo);
    sink.channels = 2;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
        !media_contract_drain(session) || sink.pcm_count != 4 ||
        sink.pcm[0] != -32768 || sink.pcm[1] != 32767 ||
        sink.pcm[2] != 0 || sink.pcm[3] != 1 || sink.duration_us != 250 ||
        pm_seek(session, 125) != PMEDIA_OK ||
        !media_contract_drain(session) || sink.pts_us != 125 ||
        sink.duration_us != 125 || sink.samples != 3) goto fail;
    pm_close(session);
    session = NULL;

    g_media_contract_error = "truncated WAV and invalid PCM block alignment";
    if (progress != NULL) progress(g_media_contract_error);
    for (mode = 0; mode < 3; mode++) {
        media_contract_init(&input, &sink, &source, &output, &options);
        memcpy(damaged, g_media_fixture_stereo, sizeof(damaged));
        input.data = damaged;
        input.bytes = sizeof(damaged);
        if (mode == 0) input.bytes--;
        if (mode == 1) damaged[32] = 1;
        if (mode == 2) damaged[40] = 7;
        result = pm_open(&source, &options, &output, &session);
        if (result != PMEDIA_ERROR_FORMAT || session != NULL) goto fail;
        memset(&probe, 0, sizeof(probe));
        probe.size = sizeof(probe);
        if (pm_probe(&source, &probe) != PMEDIA_ERROR_FORMAT) goto fail;
    }

    g_media_contract_error = "callback pause/resume and error reporting";
    if (progress != NULL) progress(g_media_contract_error);
    for (mode = 0; mode < 2; mode++) {
        media_contract_init(&input, &sink, &source, &output, &options);
        sink.callback_result = mode == 0 ? PMEDIA_CALLBACK_STOP : -1;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
        result = pm_pump(session, 0, 1000);
        if (mode == 0) {
            if (result != PMEDIA_OK || sink.blocks != 1 ||
                pm_pump(session, 0, 1000) != PMEDIA_OK || sink.blocks != 1 ||
                pm_resume(session) != PMEDIA_OK ||
                pm_pump(session, 0, 1000) != PMEDIA_EOF) goto fail;
        } else if (result != PMEDIA_ERROR_CALLBACK || sink.error_callbacks != 1 ||
                   sink.error_events != 1 || sink.last_error != PMEDIA_ERROR_CALLBACK ||
                   pm_last_error(session)[0] == '\0') goto fail;
        pm_close(session);
        session = NULL;
    }

    g_media_contract_error = "AUTO PCM8 actual output and WaveOut completion";
    if (progress != NULL) progress(g_media_contract_error);
    media_contract_init(&input, &sink, &source, &output, &options);
    input.data = g_media_fixture_u8;
    input.bytes = sizeof(g_media_fixture_u8);
    options.backend = PMEDIA_BACKEND_AUTO;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
    backend = pm_get_backend(session);
    if (progress != NULL) progress(backend == PMEDIA_BACKEND_NATIVE ?
        "AUTO selected NATIVE: exercising WaveOut" : "AUTO selected SOFT: native unavailable");
    if ((backend != PMEDIA_BACKEND_NATIVE && backend != PMEDIA_BACKEND_SOFT) ||
        !media_contract_drain(session) || sink.eof_events != 1 || sink.errors != 0 ||
        sink.pcm_count != 4 || sink.pcm[0] != -32768 || sink.pcm[1] != 0 ||
        sink.pcm[2] != 32512 || sink.pcm[3] != -16384) goto fail;
    pm_close(session);
    session = NULL;

    g_media_contract_error = "repeated independent session cleanup";
    if (progress != NULL) progress(g_media_contract_error);
    for (iteration = 0; iteration < 24; iteration++) {
        media_contract_init(&input, &sink, &source, &output, &options);
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
            !media_contract_drain(session)) goto fail;
        ok = pm_close(session) == PMEDIA_OK;
        session = NULL;
        if (!ok) return FALSE;
    }
    g_media_contract_error = "media IO/PCM contract passed";
    return TRUE;

fail:
    if (session != NULL) pm_close(session);
    return FALSE;
}

typedef struct media_compressed_sink {
    media_fixture_output events;
    int width;
    int height;
    int channels;
    int frames;
    int callback_result;
    int audio_callback_result;
    int full_range;
    int sample_rate;
    unsigned long audio_magnitude;
    pm_position audio_pts;
    pm_position video_gap_us;
    pm_position video_start_us;
    pm_position video_duration_us;
    int check_audio_timeline;
    pm_position audio_start_us;
    int inferred_last_frame;
    int explicit_video_pts;
    pm_position expected_video_pts[3];
    unsigned int inferred_video_mask;
    int amr_frame_samples;
    int amr_last_sample;
    int amr_have_sample;
    int amr_zero_crossings;
    unsigned long amr_pcm_hash;
    unsigned long replay_video_hash;
    unsigned long replay_audio_hash;
    unsigned long aac_block_hash[32];
    void (*aac_progress)(const char *);
    unsigned char *aac_reference;
    int aac_reference_bytes;
    int aac_reference_position;
    int aac_compare;
    char assertion[256];
} media_compressed_sink;

static const char *g_media_compressed_error = "compressed media contract not run";
static char g_media_compressed_detail[256];

static void media_compressed_error(void *context, int error, const char *message)
{
    media_fixture_error(context, error, message);
    _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
              "compressed error=%d: %s", error, message == NULL ? "" : message);
    g_media_compressed_detail[sizeof(g_media_compressed_detail) - 1] = '\0';
    g_media_compressed_error = g_media_compressed_detail;
}

const char *test1332_media_last_error(void)
{
    return g_media_compressed_error;
}

static unsigned char *media_compressed_load_bounded(const WCHAR *name, int *out_bytes, DWORD limit)
{
    WCHAR path[MAX_PATH];
    DWORD length;
    DWORD bytes;
    DWORD got;
    HANDLE file;
    unsigned char *data;

    *out_bytes = 0;
    length = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return NULL;
    while (length > 0 && path[length - 1] != L'\\') length--;
    if (length == 0 || length + 15 + wcslen(name) >= MAX_PATH) return NULL;
    wcscpy(path + length, L"fixtures\\media\\");
    wcscat(path, name);
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return NULL;
    bytes = GetFileSize(file, NULL);
    if (bytes == 0 || bytes > limit) { CloseHandle(file); return NULL; }
    data = (unsigned char *)malloc((size_t)bytes);
    got = 0;
    if (data == NULL || !ReadFile(file, data, bytes, &got, NULL) || got != bytes) {
        if (data != NULL) free(data);
        CloseHandle(file);
        return NULL;
    }
    CloseHandle(file);
    *out_bytes = (int)bytes;
    return data;
}

static unsigned char *media_compressed_load(const WCHAR *name, int *out_bytes)
{
    return media_compressed_load_bounded(name, out_bytes, 32768);
}

static int media_compressed_video(void *context, const pm_video_frame *frame)
{
    media_compressed_sink *sink;
    int plane;
    int width;
    int height;
    int x;
    int y;
    int value;
    int target;
    pm_position duration;
    pm_position expected_pts;
    int inferred;

    sink = (media_compressed_sink *)context;
    duration = sink->video_duration_us > 0 ? sink->video_duration_us : 200000;
    if (sink->explicit_video_pts && sink->frames >= 3) goto invalid;
    expected_pts = sink->explicit_video_pts ? sink->expected_video_pts[sink->frames] :
        sink->video_start_us + (pm_position)sink->frames * duration +
        (sink->frames > 0 ? sink->video_gap_us : 0);
    inferred = sink->explicit_video_pts ?
        !!(sink->inferred_video_mask & (1U << sink->frames)) :
        (sink->inferred_last_frame && sink->frames == 2);
    if (frame == NULL || frame->size != sizeof(*frame) ||
        frame->format != PMEDIA_PIXEL_I420 || frame->width != sink->width ||
        frame->height != sink->height || frame->flags & PMEDIA_FRAME_INTERLACED ||
        !!(frame->flags & PMEDIA_FRAME_FULL_RANGE) != sink->full_range ||
        !!(frame->flags & PMEDIA_FRAME_PTS_INFERRED) !=
            inferred ||
        frame->pts_us != expected_pts ||
        frame->duration_us != duration ||
        (sink->frames == 0 && !(frame->flags & PMEDIA_FRAME_KEY))) goto invalid;
    for (plane = 0; plane < 3; plane++) {
        width = plane == 0 ? frame->width : (frame->width + 1) / 2;
        height = plane == 0 ? frame->height : (frame->height + 1) / 2;
        target = sink->full_range ? (plane == 0 ? 76 : (plane == 1 ? 85 : 255)) :
                                   (plane == 0 ? 81 : (plane == 1 ? 90 : 240));
        if (frame->plane[plane] == NULL || frame->stride[plane] < width) goto invalid;
        for (y = 0; y < height; y += 17) {
            for (x = 0; x < width; x += 17) {
                value = frame->plane[plane][y * frame->stride[plane] + x];
                if (value < target - 1 || value > target + 1) goto invalid;
            }
        }
    }
    sink->frames++;
    return sink->callback_result;

invalid:
    if (frame != NULL) {
        _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                  "video assertion: frames=%d size=%dx%d pts=%I64d duration=%I64d flags=%lu",
                  sink->frames, frame->width, frame->height, frame->pts_us,
                  frame->duration_us, frame->flags);
        g_media_compressed_detail[sizeof(g_media_compressed_detail) - 1] = '\0';
        g_media_compressed_error = g_media_compressed_detail;
        strcpy(sink->assertion, g_media_compressed_detail);
    }
    sink->events.errors++;
    return -1;
}

static int media_compressed_audio(void *context, const pm_audio_block *block)
{
    media_compressed_sink *sink;
    int i;
    int sample;
    int rate;

    sink = (media_compressed_sink *)context;
    rate = sink->sample_rate > 0 ? sink->sample_rate : 48000;
    if (block == NULL || block->size != sizeof(*block) || block->data == NULL ||
        block->sample_rate != rate || block->channels != sink->channels ||
        block->samples <= 0 || block->samples > 8192 ||
        block->bytes != block->samples * block->channels * 2 ||
        block->pts_us < sink->audio_pts ||
        (sink->check_audio_timeline && (block->samples != 1152 ||
         block->pts_us != sink->audio_start_us + (pm_position)sink->events.blocks * 24000)) ||
        (sink->amr_frame_samples && (block->samples != sink->amr_frame_samples ||
         block->pts_us != (pm_position)sink->events.blocks * 20000)) ||
        block->duration_us != (pm_position)block->samples * 1000000 / rate) {
        if (block != NULL) {
            _snprintf(sink->assertion, sizeof(sink->assertion),
                      "audio assertion: rate=%d channels=%d samples=%d pts=%I64d previous=%I64d duration=%I64d",
                      block->sample_rate, block->channels, block->samples,
                      block->pts_us, sink->audio_pts, block->duration_us);
            sink->assertion[sizeof(sink->assertion) - 1] = '\0';
        }
        sink->events.errors++;
        return -1;
    }
    sink->audio_pts = block->pts_us;
    if (sink->amr_frame_samples) {
        for (i = 0; i < block->bytes; i++)
            sink->amr_pcm_hash = sink->amr_pcm_hash * 33UL + block->data[i];
    }
    for (i = 0; i < block->samples * block->channels; i++) {
        sample = (short)((unsigned int)block->data[i * 2] |
                         ((unsigned int)block->data[i * 2 + 1] << 8));
        sink->audio_magnitude += (unsigned long)(sample < 0 ? -sample : sample);
        if (sink->amr_frame_samples && sink->events.blocks >= 2) {
            if (sink->amr_have_sample && (sample < 0) != (sink->amr_last_sample < 0))
                sink->amr_zero_crossings++;
            sink->amr_last_sample = sample;
            sink->amr_have_sample = 1;
        }
    }
    sink->events.samples += block->samples;
    sink->events.blocks++;
    return sink->audio_callback_result;
}

static void media_compressed_init(media_fixture_source *input,
                                 media_compressed_sink *sink,
                                 pm_source_callbacks *source,
                                 pm_output_callbacks *output,
                                 pm_open_options *options)
{
    media_contract_init(input, &sink->events, source, output, options);
    memset(sink, 0, sizeof(*sink));
    input->read_chunk = 1024;
    output->context = sink;
    output->video = media_compressed_video;
    output->audio = media_compressed_audio;
    output->error = media_compressed_error;
}

static int media_aac_replay_audio(void *context, const pm_audio_block *block)
{
    media_compressed_sink *sink;
    unsigned long hash;
    char detail[192];
    int result;
    int index;
    int i;

    sink = (media_compressed_sink *)context;
    index = sink->events.blocks;
    result = media_compressed_audio(context, block);
    if (result < 0) return result;
    if (sink->aac_reference != NULL) {
        if (block->bytes > 122880 - sink->aac_reference_position ||
            (sink->aac_compare && block->bytes >
             sink->aac_reference_bytes - sink->aac_reference_position)) {
            strcpy(sink->assertion, "AAC replay reference capacity/count mismatch");
            sink->events.errors++;
            return -1;
        }
        if (sink->aac_compare) {
            if (memcmp(sink->aac_reference + sink->aac_reference_position,
                       block->data, (size_t)block->bytes) != 0) {
                _snprintf(sink->assertion, sizeof(sink->assertion),
                          "AAC seek PCM differs at block %d byte offset %d",
                          index, sink->aac_reference_position);
                sink->assertion[sizeof(sink->assertion) - 1] = '\0';
                sink->events.errors++;
                return -1;
            }
        } else {
            memcpy(sink->aac_reference + sink->aac_reference_position,
                   block->data, (size_t)block->bytes);
        }
        sink->aac_reference_position += block->bytes;
    }
    hash = 0;
    for (i = 0; i < block->bytes; i++) {
        hash = hash * 33UL + block->data[i];
        sink->replay_audio_hash = sink->replay_audio_hash * 33UL + block->data[i];
    }
    if (index < 32) sink->aac_block_hash[index] = hash;
    if (sink->aac_progress != NULL) {
        _snprintf(detail, sizeof(detail),
                  "AAC PCM block=%d pts=%I64d samples=%d channels=%d hash=%lu",
                  index, block->pts_us, block->samples, block->channels, hash);
        detail[sizeof(detail) - 1] = '\0';
        sink->aac_progress(detail);
    }
    return result;
}

BOOL test1332_media_compressed_contract(void (*progress)(const char *))
{
    static const WCHAR *accepted[] = {
        L"baseline-aac.mp4", L"main-vga.mp4", L"aac-lc.aac"
    };
    static const WCHAR *rejected[] = {
        L"high.mp4", L"high422.mp4", L"interlaced.mp4",
        L"oversize.mp4", L"aac-main.aac"
    };
    static const char *phases[] = {
        "Constrained Baseline/AVCC + AAC-LC stereo AUTO decode and EOF seek",
        "VGA Main B-frame drain, callback pause/resume and EOF seek",
        "ADTS AAC-LC mono decode and EOF seek"
    };
    static const char *reject_phases[] = {
        "reject High profile", "reject High 4:2:2", "reject interlaced video",
        "reject oversize despite enlarged options", "reject non-LC AAC profile"
    };
    media_fixture_source input;
    media_compressed_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_probe_info probe;
    pm_probe_info unchanged;
    pm_capabilities capabilities;
    pm_session session;
    unsigned char *data;
    int bytes;
    int test;
    int pass;
    int iteration;
    int expected;
    int result;
    DWORD started;
    unsigned long aac_first_hash;
    unsigned long aac_first_blocks[32];
    int aac_first_count;
    int aac_changed_blocks;
    int aac_first_changed;
    int aac_index;
    unsigned char *aac_reference;
    int aac_reference_bytes;

    session = NULL;
    data = NULL;
    aac_reference = NULL;
    for (test = 0; test < 3; test++) {
        g_media_compressed_error = phases[test];
        if (progress != NULL) progress(g_media_compressed_error);
        data = media_compressed_load(accepted[test], &bytes);
        if (data == NULL) goto fail;
        media_compressed_init(&input, &sink, &source, &output, &options);
        input.data = data;
        input.bytes = bytes;
        sink.width = test == 1 ? 640 : 320;
        sink.height = test == 1 ? 480 : 240;
        sink.channels = test == 0 ? 2 : 1;
        output.audio = media_aac_replay_audio;
        sink.aac_progress = progress;
        aac_first_hash = 0;
        aac_first_count = 0;
        memset(aac_first_blocks, 0, sizeof(aac_first_blocks));
        if (test != 1) {
            aac_reference = (unsigned char *)malloc(122880);
            if (aac_reference == NULL) goto fail;
            sink.aac_reference = aac_reference;
        }
        memset(&probe, 0, sizeof(probe));
        probe.size = sizeof(probe);
        input.position = 1;
        result = pm_probe(&source, &probe);
        _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                  "probe: result=%d pos=%d container=%d video=%d codec=%d %dx%d audio=%d codec=%d rate=%d channels=%d",
                  result, input.position, probe.stream.container, probe.stream.has_video,
                  probe.stream.video_codec, probe.stream.width, probe.stream.height,
                  probe.stream.has_audio, probe.stream.audio_codec, probe.stream.sample_rate,
                  probe.stream.channels);
        g_media_compressed_error = g_media_compressed_detail;
        if (progress != NULL) progress(g_media_compressed_error);
        if (result != PMEDIA_OK) {
            pm_open(&source, &options, &output, &session);
            goto fail;
        }
        if (result != PMEDIA_OK || input.position != 1 ||
            probe.stream.container != (test == 2 ? PMEDIA_CONTAINER_RAW : PMEDIA_CONTAINER_MP4) ||
            probe.stream.has_video != (test != 2) ||
            probe.stream.has_audio != (test != 1) ||
            (test != 2 && (probe.stream.video_codec != PMEDIA_CODEC_H264 ||
             probe.stream.width != sink.width || probe.stream.height != sink.height)) ||
            (test != 1 && (probe.stream.audio_codec != PMEDIA_CODEC_AAC_LC ||
             probe.stream.sample_rate != 48000 || probe.stream.channels != sink.channels))) goto fail;
        input.position = 0;
        source.seek = NULL;
        source.tell = NULL;
        options.backend = test == 0 ? PMEDIA_BACKEND_AUTO : PMEDIA_BACKEND_SOFT;
        result = pm_open(&source, &options, &output, &session);
        _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                  "open: result=%d backend=%d callback-errors=%d",
                  result, pm_get_backend(session), sink.events.error_callbacks);
        g_media_compressed_error = g_media_compressed_detail;
        if (progress != NULL) progress(g_media_compressed_error);
        if (result != PMEDIA_OK ||
            pm_get_backend(session) != PMEDIA_BACKEND_SOFT) goto fail;
        memset(&capabilities, 0, sizeof(capabilities));
        capabilities.size = sizeof(capabilities);
        if (pm_get_capabilities(session, &capabilities) != PMEDIA_OK ||
            capabilities.requires_seek || capabilities.max_video_width != 640 ||
            capabilities.max_video_height != 480 ||
            pm_pause(session) != PMEDIA_OK || pm_pump(session, 0, 2000) != PMEDIA_OK ||
            sink.frames != 0 || sink.events.blocks != 0 ||
            pm_resume(session) != PMEDIA_OK) goto fail;
        for (pass = 0; pass < 3; pass++) {
            g_media_compressed_error = "compressed drain or output assertion";
            if (test == 1 && pass == 0) {
                sink.callback_result = PMEDIA_CALLBACK_STOP;
                started = GetTickCount();
                while (sink.frames == 0 && GetTickCount() - started < 5000) {
                    if (pm_pump(session, 0, 2000) != PMEDIA_OK) goto fail;
                }
                if (sink.frames != 1 || pm_pump(session, 0, 2000) != PMEDIA_OK ||
                    sink.frames != 1) goto fail;
                sink.callback_result = PMEDIA_OK;
                if (pm_resume(session) != PMEDIA_OK) goto fail;
            }
            result = media_contract_drain(session);
            if (sink.events.errors == 0) {
                _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                          "drain: case=%d pass=%d ok=%d frames=%d blocks=%d samples=%d magnitude=%lu eof=%d errors=%d last=%d",
                          test, pass, result, sink.frames, sink.events.blocks, sink.events.samples,
                          sink.audio_magnitude, sink.events.eof_events, sink.events.error_callbacks,
                          sink.events.last_error);
                g_media_compressed_error = g_media_compressed_detail;
            }
            if (progress != NULL) progress(g_media_compressed_error);
            if (!result || sink.events.errors != 0 ||
                sink.events.error_callbacks != 0 || sink.frames != (test == 2 ? 0 : 3) ||
                sink.events.eof_events != 1 || pm_pump(session, 0, 2000) != PMEDIA_EOF ||
                sink.events.eof_events != 1 ||
                (test != 1 && (sink.events.samples < 28000 || sink.events.samples > 32000 ||
                 sink.events.blocks < 20 || sink.audio_magnitude < 1000000))) goto fail;
            if (pass == 0) {
                aac_first_hash = sink.replay_audio_hash;
                aac_first_count = sink.events.blocks;
                memcpy(aac_first_blocks, sink.aac_block_hash, sizeof(aac_first_blocks));
                aac_reference_bytes = sink.aac_reference_position;
            } else if (test != 1) {
                if (sink.aac_reference_position != aac_reference_bytes ||
                    sink.replay_audio_hash != aac_first_hash ||
                    sink.events.blocks != aac_first_count) goto fail;
                aac_changed_blocks = 0;
                aac_first_changed = -1;
                for (aac_index = 0; aac_index < sink.events.blocks &&
                     aac_index < aac_first_count && aac_index < 32; aac_index++) {
                    if (aac_first_blocks[aac_index] != sink.aac_block_hash[aac_index]) {
                        if (aac_first_changed < 0) aac_first_changed = aac_index;
                        aac_changed_blocks++;
                    }
                }
                _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                          "AAC replay BYTE-EXACT case=%d first_hash=%lu replay_hash=%lu first_blocks=%d replay_blocks=%d compared_max=32 changed=%d first_changed=%d",
                          test, aac_first_hash, sink.replay_audio_hash, aac_first_count,
                          sink.events.blocks, aac_changed_blocks, aac_first_changed);
                g_media_compressed_detail[sizeof(g_media_compressed_detail) - 1] = '\0';
                if (progress != NULL) progress(g_media_compressed_detail);
            }
            if (pass < 2) {
                if (pm_seek(session, -1) != PMEDIA_ERROR_ARGUMENT ||
                    pm_pause(session) != PMEDIA_OK) goto fail;
                /* Source storage is no longer usable; replay must use the DLL's
                 * copy and must preserve pause without invoking callbacks. */
                input.read_mode = 2;
                if (pm_seek(session, 0) != PMEDIA_OK || input.position != bytes) goto fail;
                memset(&sink, 0, sizeof(sink));
                sink.width = test == 1 ? 640 : 320;
                sink.height = test == 1 ? 480 : 240;
                sink.channels = test == 0 ? 2 : 1;
                sink.aac_progress = progress;
                sink.aac_reference = aac_reference;
                sink.aac_reference_bytes = aac_reference_bytes;
                sink.aac_compare = 1;
                if (pm_pump(session, 0, 2000) != PMEDIA_OK || sink.frames ||
                    sink.events.blocks || sink.events.eof_events ||
                    pm_resume(session) != PMEDIA_OK) goto fail;
            }
        }
        if (pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        if (aac_reference != NULL) free(aac_reference);
        aac_reference = NULL;
        free(data);
        data = NULL;
    }
    for (test = 0; test < 5; test++) {
        g_media_compressed_error = reject_phases[test];
        if (progress != NULL) progress(g_media_compressed_error);
        data = media_compressed_load(rejected[test], &bytes);
        if (data == NULL) goto fail;
        media_compressed_init(&input, &sink, &source, &output, &options);
        input.data = data;
        input.bytes = bytes;
        options.max_video_width = 1920;
        options.max_video_height = 1080;
        expected = test == 3 ? PMEDIA_ERROR_LIMIT : PMEDIA_ERROR_UNSUPPORTED;
        memset(&probe, 0xa5, sizeof(probe));
        probe.size = sizeof(probe);
        unchanged = probe;
        if (pm_probe(&source, &probe) != expected ||
            memcmp(&probe, &unchanged, sizeof(probe)) != 0 ||
            pm_open(&source, &options, &output, &session) != expected || session != NULL ||
            sink.frames != 0 || sink.events.blocks != 0 || sink.events.error_callbacks != 1 ||
            sink.events.last_error != expected) goto fail;
        free(data);
        data = NULL;
    }
    g_media_compressed_error = "truncated MP4 header and repeated compressed session cleanup";
    if (progress != NULL) progress(g_media_compressed_error);
    data = media_compressed_load(accepted[0], &bytes);
    if (data == NULL) goto fail;
    for (iteration = 0; iteration < 12; iteration++) {
        media_compressed_init(&input, &sink, &source, &output, &options);
        input.data = data;
        input.bytes = 16;
        result = pm_open(&source, &options, &output, &session);
        if (result != PMEDIA_ERROR_FORMAT || session != NULL ||
            sink.events.error_callbacks != 1 ||
            sink.events.last_error != PMEDIA_ERROR_FORMAT ||
            sink.frames != 0 || sink.events.blocks != 0) goto fail;
        input.bytes = bytes;
        memset(&sink, 0, sizeof(sink));
        sink.width = 320;
        sink.height = 240;
        sink.channels = 2;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
            !media_contract_drain(session) || sink.frames != 3 ||
            sink.events.errors != 0 || sink.events.error_callbacks != 0 ||
            sink.events.eof_events != 1 || sink.events.samples < 28000 ||
            sink.events.samples > 32000 || sink.audio_magnitude < 1000000) goto fail;
        if (pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
    }
    free(data);
    g_media_compressed_error = "compressed media contract passed";
    return TRUE;

fail:
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    if (aac_reference != NULL) free(aac_reference);
    return FALSE;
}

static int media_mpeg4_video(void *context, const pm_video_frame *frame)
{
    media_compressed_sink *sink;
    int result;
    int plane;
    int width;
    int height;
    int x;
    int y;

    result = media_compressed_video(context, frame);
    if (result < 0) return result;
    sink = (media_compressed_sink *)context;
    for (plane = 0; plane < 3; plane++) {
        width = plane == 0 ? frame->width : frame->width / 2;
        height = plane == 0 ? frame->height : frame->height / 2;
        for (y = 0; y < height; y += 17) {
            for (x = 0; x < width; x += 17) {
                sink->replay_video_hash = sink->replay_video_hash * 33UL +
                    frame->plane[plane][y * frame->stride[plane] + x];
            }
        }
    }
    return result;
}

static int media_mpeg4_audio(void *context, const pm_audio_block *block)
{
    media_compressed_sink *sink;
    int result;
    int i;

    result = media_compressed_audio(context, block);
    if (result < 0) return result;
    sink = (media_compressed_sink *)context;
    for (i = 0; i < block->bytes; i++)
        sink->replay_audio_hash = sink->replay_audio_hash * 33UL + block->data[i];
    return result;
}

static void media_mpeg4_reset_sink(media_compressed_sink *sink, int test)
{
    memset(sink, 0, sizeof(*sink));
    sink->width = test == 1 ? 640 : 320;
    sink->height = test == 1 ? 480 : 240;
    sink->channels = test == 2 ? 2 : 0;
    sink->video_gap_us = test == 2 ? 200000 : 0;
    sink->check_audio_timeline = 1;
}

BOOL test1344_media_mpeg4_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = {
        L"mpeg4-simple.mp4", L"mpeg4-asp-vga.mp4", L"mpeg4-mp3.avi"
    };
    static const WCHAR *rejected[] = {
        L"mpeg4-interlaced.mp4", L"mpeg4-oversize.mp4"
    };
    media_fixture_source input;
    media_compressed_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_probe_info probe;
    pm_probe_info unchanged;
    pm_stream_info info;
    pm_session session;
    unsigned char *data;
    unsigned long video_hash;
    unsigned long audio_hash;
    DWORD start;
    int bytes;
    int test;
    int iteration;
    int pass;
    int result;
    int expected;
    int blocks;

    session = NULL;
    data = NULL;
    for (test = 0; test < 3; test++) {
        g_media_compressed_error = test == 0 ? "MPEG4 Simple MP4" :
            (test == 1 ? "MPEG4 ASP VGA B-frame/drain" : "MPEG4 AVI MP3/empty video slot");
        if (progress != NULL) progress(g_media_compressed_error);
        data = media_compressed_load(names[test], &bytes);
        if (data == NULL) goto fail;
        media_compressed_init(&input, &sink, &source, &output, &options);
        output.video = media_mpeg4_video;
        output.audio = media_mpeg4_audio;
        input.data = data;
        input.bytes = bytes;
        input.read_chunk = 7;
        input.position = 1;
        memset(&probe, 0, sizeof(probe));
        probe.size = sizeof(probe);
        result = pm_probe(&source, &probe);
        _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                  "MPEG4 probe: case=%d rc=%d container=%d video=%d %dx%d audio=%d rate=%d channels=%d",
                  test, result, probe.stream.container, probe.stream.video_codec,
                  probe.stream.width, probe.stream.height, probe.stream.audio_codec,
                  probe.stream.sample_rate, probe.stream.channels);
        g_media_compressed_detail[sizeof(g_media_compressed_detail) - 1] = '\0';
        g_media_compressed_error = g_media_compressed_detail;
        if (progress != NULL) progress(g_media_compressed_error);
        if (result != PMEDIA_OK || input.position != 1 ||
            probe.stream.container != (test == 2 ? PMEDIA_CONTAINER_AVI : PMEDIA_CONTAINER_MP4) ||
            !probe.stream.has_video || probe.stream.has_audio != (test == 2) ||
            probe.stream.video_codec != PMEDIA_CODEC_MPEG4_PART2 ||
            probe.stream.width != (test == 1 ? 640 : 320) ||
            probe.stream.height != (test == 1 ? 480 : 240) ||
            (test == 2 && (probe.stream.audio_codec != PMEDIA_CODEC_MP3 ||
             probe.stream.sample_rate != 48000 || probe.stream.channels != 2))) goto fail;
        for (iteration = 0; iteration < 3; iteration++) {
            input.position = 0;
            source.seek = iteration == 0 ? NULL : media_fixture_seek;
            source.tell = iteration == 0 ? NULL : media_fixture_tell;
            options.backend = iteration == 0 ? PMEDIA_BACKEND_AUTO : PMEDIA_BACKEND_SOFT;
            media_mpeg4_reset_sink(&sink, test);
            g_media_compressed_error = "MPEG4 open/backend/explicit pause";
            result = pm_open(&source, &options, &output, &session);
            if (result != PMEDIA_OK || pm_get_backend(session) != PMEDIA_BACKEND_SOFT ||
                input.position != bytes) goto fail;
            memset(&info, 0, sizeof(info));
            info.size = sizeof(info);
            if (pm_get_stream_info(session, &info) != PMEDIA_OK ||
                info.video_codec != PMEDIA_CODEC_MPEG4_PART2 || info.width != sink.width ||
                info.height != sink.height || info.container != probe.stream.container ||
                info.has_audio != (test == 2) ||
                pm_pause(session) != PMEDIA_OK || pm_pump(session, 0, 2000) != PMEDIA_OK ||
                sink.frames || sink.events.blocks || pm_resume(session) != PMEDIA_OK) goto fail;
            video_hash = 0;
            audio_hash = 0;
            for (pass = 0; pass < 2; pass++) {
                if (pass == 0) {
                    sink.callback_result = PMEDIA_CALLBACK_STOP;
                    start = GetTickCount();
                    while (sink.frames == 0 && GetTickCount() - start < 5000) {
                        if (pm_pump(session, 0, 2000) != PMEDIA_OK) goto fail;
                    }
                    blocks = sink.events.blocks;
                    if (sink.frames != 1 || pm_pump(session, 0, 2000) != PMEDIA_OK ||
                        sink.frames != 1 || sink.events.blocks != blocks) goto fail;
                    sink.callback_result = PMEDIA_OK;
                    if (pm_resume(session) != PMEDIA_OK) goto fail;
                }
                result = media_contract_drain(session);
                if (sink.assertion[0] != '\0' && progress != NULL) progress(sink.assertion);
                _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                          "MPEG4 drain: case=%d session=%d pass=%d ok=%d frames=%d blocks=%d samples=%d energy=%lu errors=%d eof=%d vh=%lu ah=%lu",
                          test, iteration, pass, result, sink.frames, sink.events.blocks,
                          sink.events.samples, sink.audio_magnitude, sink.events.errors,
                          sink.events.eof_events, sink.replay_video_hash, sink.replay_audio_hash);
                g_media_compressed_detail[sizeof(g_media_compressed_detail) - 1] = '\0';
                g_media_compressed_error = g_media_compressed_detail;
                if (progress != NULL) progress(g_media_compressed_error);
                if (!result || sink.frames != 3 || sink.events.blocks != (test == 2 ? 26 : 0) ||
                    sink.events.samples != (test == 2 ? 29952 : 0) ||
                    (test == 2 && sink.audio_magnitude < 1000000) || sink.events.errors ||
                    sink.events.error_callbacks || sink.events.eof_events != 1 ||
                    pm_pump(session, 0, 2000) != PMEDIA_EOF || sink.events.eof_events != 1) goto fail;
                if (pass == 0) {
                    video_hash = sink.replay_video_hash;
                    audio_hash = sink.replay_audio_hash;
                    g_media_compressed_error = "MPEG4 seek zero after EOF";
                    if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
                    media_mpeg4_reset_sink(&sink, test);
                } else if (sink.replay_video_hash != video_hash || sink.replay_audio_hash != audio_hash) {
                    g_media_compressed_error = "MPEG4 seek replay pixel/PCM differs";
                    goto fail;
                }
            }
            g_media_compressed_error = "MPEG4 idempotent stop and stopped-state guards";
            if (pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK ||
                sink.events.stopped_events != 1 || pm_pump(session, 0, 2000) != PMEDIA_ERROR_STATE ||
                pm_pause(session) != PMEDIA_ERROR_STATE || pm_resume(session) != PMEDIA_ERROR_STATE ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
        g_media_compressed_error = "MPEG4 application dimension limit before output";
        if (progress != NULL) progress(g_media_compressed_error);
        input.position = 0;
        media_mpeg4_reset_sink(&sink, test);
        options.max_video_width = 160;
        options.max_video_height = 120;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_LIMIT ||
            session != NULL || sink.events.last_error != PMEDIA_ERROR_LIMIT ||
            sink.events.error_callbacks != 1 || sink.frames || sink.events.blocks) goto fail;
        options.max_video_width = 0;
        options.max_video_height = 0;
        if (test == 2) {
            g_media_compressed_error = "MPEG4 AVI audio STOP/resume and negative callback";
            if (progress != NULL) progress(g_media_compressed_error);
            input.position = 0;
            media_mpeg4_reset_sink(&sink, test);
            sink.audio_callback_result = PMEDIA_CALLBACK_STOP;
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
            start = GetTickCount();
            while (sink.events.blocks == 0 && GetTickCount() - start < 5000) {
                if (pm_pump(session, 0, 2000) != PMEDIA_OK) goto fail;
            }
            blocks = sink.frames;
            if (sink.events.blocks != 1 || pm_pump(session, 0, 2000) != PMEDIA_OK ||
                sink.events.blocks != 1 || sink.frames != blocks) goto fail;
            sink.audio_callback_result = PMEDIA_OK;
            if (pm_resume(session) != PMEDIA_OK || !media_contract_drain(session) ||
                sink.frames != 3 || sink.events.blocks != 26 || sink.events.samples != 29952 ||
                sink.replay_video_hash != video_hash || sink.replay_audio_hash != audio_hash ||
                sink.events.eof_events != 1 || sink.events.error_callbacks || sink.events.errors ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
            input.position = 0;
            media_mpeg4_reset_sink(&sink, test);
            sink.audio_callback_result = -1;
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
                media_contract_drain(session) || sink.events.blocks != 1 ||
                sink.events.last_error != PMEDIA_ERROR_CALLBACK || sink.events.error_callbacks != 1 ||
                sink.events.error_events != 1 || sink.events.eof_events ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
        g_media_compressed_error = "MPEG4 negative video callback propagation";
        if (progress != NULL) progress(g_media_compressed_error);
        input.position = 0;
        media_mpeg4_reset_sink(&sink, test);
        sink.callback_result = -1;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
            media_contract_drain(session) || sink.frames != 1 ||
            sink.events.last_error != PMEDIA_ERROR_CALLBACK || sink.events.error_callbacks != 1 ||
            sink.events.error_events != 1 || sink.events.eof_events != 0 ||
            pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        g_media_compressed_error = "MPEG4 truncated MP4/AVI header preserves probe output";
        if (progress != NULL) progress(g_media_compressed_error);
        input.position = 0;
        input.bytes = 8;
        media_mpeg4_reset_sink(&sink, test);
        memset(&probe, 0xa5, sizeof(probe));
        probe.size = sizeof(probe);
        unchanged = probe;
        if (pm_probe(&source, &probe) != PMEDIA_ERROR_FORMAT || input.position != 0 ||
            memcmp(&probe, &unchanged, sizeof(probe)) != 0 ||
            pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_FORMAT ||
            session != NULL || sink.events.last_error != PMEDIA_ERROR_FORMAT ||
            sink.events.error_callbacks != 1 || sink.frames || sink.events.blocks) goto fail;
        free(data);
        data = NULL;
    }
    for (test = 0; test < 2; test++) {
        g_media_compressed_error = test == 0 ? "reject interlaced MPEG4" : "reject over-VGA MPEG4";
        if (progress != NULL) progress(g_media_compressed_error);
        data = media_compressed_load(rejected[test], &bytes);
        if (data == NULL) goto fail;
        media_compressed_init(&input, &sink, &source, &output, &options);
        input.data = data;
        input.bytes = bytes;
        options.max_video_width = 4096;
        options.max_video_height = 4096;
        expected = test == 0 ? PMEDIA_ERROR_UNSUPPORTED : PMEDIA_ERROR_LIMIT;
        memset(&probe, 0xa5, sizeof(probe));
        probe.size = sizeof(probe);
        unchanged = probe;
        if (pm_probe(&source, &probe) != expected || input.position != 0 ||
            memcmp(&probe, &unchanged, sizeof(probe)) != 0 ||
            pm_open(&source, &options, &output, &session) != expected || session != NULL ||
            sink.events.last_error != expected || sink.events.error_callbacks != 1 ||
            sink.frames || sink.events.blocks) goto fail;
        free(data);
        data = NULL;
    }
    g_media_compressed_error = "MPEG4 Part 2 contract passed";
    return TRUE;

fail:
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    return FALSE;
}

static void media_clock_reset_sink(media_compressed_sink *sink, int test)
{
    memset(sink, 0, sizeof(*sink));
    sink->width = test == 0 ? 320 : (test == 2 ? 352 : 640);
    sink->height = test == 0 ? 240 : (test == 2 ? 288 : 480);
    sink->video_start_us = test == 3 ? 400000 : 0;
}

/* Synthetic host clocks: no real-time sleeps and no scheduling policy here. */
static BOOL media_clock_expect(pm_session session, media_compressed_sink *sink,
                              pm_position clock, int frames, int expected)
{
    int i;
    int result;
    for (i = 0; i < 128; i++) {
        result = pm_pump(session, clock, 2000);
        if (result < 0 || result == PMEDIA_EOF || result == PMEDIA_WOULD_BLOCK ||
            (expected == PMEDIA_OK && sink->frames == frames)) break;
    }
    if (result == expected && sink->frames == frames && !sink->assertion[0]) return TRUE;
    _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
              "clock assertion: clock=%I64d rc=%d expected=%d frames=%d expected=%d %s",
              clock, result, expected, sink->frames, frames, sink->assertion);
    g_media_compressed_detail[sizeof(g_media_compressed_detail) - 1] = '\0';
    g_media_compressed_error = g_media_compressed_detail;
    return FALSE;
}

static int media_clock_pts_video(void *context, const pm_video_frame *frame)
{
    media_compressed_sink *sink;
    char detail[160];
    int result;
    sink = (media_compressed_sink *)context;
    if (frame != NULL && sink->aac_progress != NULL) {
        _snprintf(detail, sizeof(detail), "clock PTS frame=%d pts=%I64d duration=%I64d flags=%lu",
                  sink->frames, frame->pts_us, frame->duration_us, frame->flags);
        detail[sizeof(detail) - 1] = '\0';
        sink->aac_progress(detail);
    }
    result = media_compressed_video(context, frame);
    return result;
}

static void media_clock_pts_reset(media_compressed_sink *sink, int test, int scheduled,
                                  void (*progress)(const char *))
{
    memset(sink, 0, sizeof(*sink));
    sink->width = 320;
    sink->height = 240;
    sink->explicit_video_pts = 1;
    sink->expected_video_pts[0] = test == 1 ? -1 : (test == 4 ? -1000 : 21000);
    sink->expected_video_pts[1] = test == 1 ? -1 :
        (test == 3 ? 0 : (test == 5 ? 621000 : (test == 6 ? 21000 : 221000)));
    sink->expected_video_pts[2] = test == 1 ? -1 : (test == 5 ? 821000 : 421000);
    sink->inferred_video_mask = test == 2 ? 6U : 0;
    /* Explicit compatibility control: legacy demux may fill unknown packets.
     * Clock mode must not turn this manufactured zero origin into a clock. */
    if (!scheduled && test == 1) {
        sink->expected_video_pts[0] = 0;
        sink->expected_video_pts[1] = 200000;
        sink->expected_video_pts[2] = 400000;
        sink->inferred_video_mask = 6U;
    }
    sink->aac_progress = progress;
}

static BOOL media_clock_pts_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = {
        L"flv-clock-base.flv", L"flv-clock-unknown.flv", L"flv-clock-late-unknown.flv",
        L"flv-clock-backward.flv", L"flv-clock-negative.flv", L"flv-clock-gap.flv",
        L"flv-clock-duplicate.flv"
    };
    media_fixture_source input;
    media_compressed_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_probe_info probe;
    pm_session session;
    unsigned char *data;
    pm_position deadline;
    int bytes;
    int test;
    int iteration;
    int pass;
    int expected_frames;

    session = NULL;
    data = NULL;
    for (test = 0; test < 7; test++) {
        data = media_compressed_load(names[test], &bytes);
        g_media_compressed_error = "clock PTS fixture load";
        if (data == NULL) goto fail;
        for (iteration = 0; iteration < 2; iteration++) {
            media_compressed_init(&input, &sink, &source, &output, &options);
            media_clock_pts_reset(&sink, test, 0, progress);
            input.data = data;
            input.bytes = bytes;
            input.read_chunk = 7;
            memset(&probe, 0, sizeof(probe));
            probe.size = sizeof(probe);
            input.position = 1;
            if (pm_probe(&source, &probe) != PMEDIA_OK || input.position != 1 ||
                probe.stream.container != PMEDIA_CONTAINER_FLV || !probe.stream.has_video ||
                probe.stream.has_audio || probe.stream.video_codec != PMEDIA_CODEC_H264 ||
                probe.stream.width != 320 || probe.stream.height != 240) goto fail;
            source.seek = iteration ? media_fixture_seek : NULL;
            source.tell = iteration ? media_fixture_tell : NULL;
            input.position = 0;
            output.video = media_clock_pts_video;
            _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                      "clock PTS case=%d seekable=%d decode-only control", test, iteration);
            g_media_compressed_error = g_media_compressed_detail;
            if (progress != NULL) progress(g_media_compressed_error);
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
            input.read_mode = 2;
            if (!media_clock_expect(session, &sink, 0, 3, PMEDIA_EOF) ||
                sink.events.errors || sink.events.error_callbacks || sink.events.eof_events != 1 ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
            for (pass = 0; pass < 3; pass++) {
                input.read_mode = 0;
                input.position = 0;
                media_clock_pts_reset(&sink, test, 1, progress);
                options.flags = PMEDIA_OPEN_SCHEDULE_VIDEO;
                _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                          "clock PTS case=%d seekable=%d scheduled pass=%d", test, iteration, pass);
                g_media_compressed_error = g_media_compressed_detail;
                if (progress != NULL) progress(g_media_compressed_error);
                if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
                input.read_mode = 2;
                if (test == 1 || test == 3 || test == 4) {
                    expected_frames = test == 3 ? 1 : 0;
                    if (expected_frames && !media_clock_expect(session, &sink, 1000000, 1, PMEDIA_OK)) goto fail;
                    if (!media_clock_expect(session, &sink, 1000000, expected_frames, PMEDIA_ERROR_FORMAT) ||
                        sink.events.error_callbacks != 1 || sink.events.error_events != 1 ||
                        sink.events.last_error != PMEDIA_ERROR_FORMAT || sink.events.errors ||
                        sink.events.eof_events || strcmp(pm_last_error(session), test == 3 ?
                        "scheduled video presentation timestamp moved backward" :
                        "scheduled video requires a nonnegative presentation timestamp") != 0 ||
                        pm_pump(session, 2000000, 0) != PMEDIA_ERROR_STATE ||
                        pm_pause(session) != PMEDIA_ERROR_STATE || pm_resume(session) != PMEDIA_ERROR_STATE ||
                        pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
                        sink.events.error_callbacks != 1 || sink.events.error_events != 1 ||
                        sink.frames != expected_frames || pm_stop(session) != PMEDIA_OK ||
                        pm_stop(session) != PMEDIA_OK || sink.events.stopped_events != 1 ||
                        pm_close(session) != PMEDIA_OK) goto fail;
                    session = NULL;
                    if (sink.events.eof_events || sink.events.error_callbacks != 1 ||
                        sink.frames != expected_frames) goto fail;
                } else {
                    if (!media_clock_expect(session, &sink, 1000000, 1, PMEDIA_OK)) goto fail;
                    deadline = 1000000 + sink.expected_video_pts[1] - sink.expected_video_pts[0];
                    if (deadline > 1000000 &&
                        !media_clock_expect(session, &sink, deadline - 1, 1, PMEDIA_WOULD_BLOCK)) goto fail;
                    if (!media_clock_expect(session, &sink, deadline, 2, PMEDIA_OK)) goto fail;
                    deadline = 1000000 + sink.expected_video_pts[2] - sink.expected_video_pts[0];
                    if (!media_clock_expect(session, &sink, deadline - 1, 2, PMEDIA_WOULD_BLOCK) ||
                        !media_clock_expect(session, &sink, deadline, 3, PMEDIA_OK) ||
                        !media_clock_expect(session, &sink, deadline, 3, PMEDIA_EOF) ||
                        sink.events.eof_events != 1 || sink.events.errors || sink.events.error_callbacks ||
                        pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK) goto fail;
                    media_clock_pts_reset(&sink, test, 1, progress);
                    if (pm_pump(session, 0, 0) != PMEDIA_OK || sink.frames ||
                        pm_resume(session) != PMEDIA_OK ||
                        !media_clock_expect(session, &sink, 0, 1, PMEDIA_OK) ||
                        pm_stop(session) != PMEDIA_OK || pm_close(session) != PMEDIA_OK) goto fail;
                    session = NULL;
                    if (sink.events.errors || sink.events.error_callbacks || sink.frames != 1 ||
                        sink.events.eof_events) goto fail;
                }
            }
        }
        free(data);
        data = NULL;
    }
    return TRUE;
fail:
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    return FALSE;
}

BOOL test1352_media_clock_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = {
        L"mpeg4-simple.mp4", L"main-vga.mp4", L"h263-cif.avi", L"flv-main-vga.flv"
    };
    static const WCHAR *rejected[] = {
        L"baseline-aac.mp4", L"annexb-main-vga.h264", L"aac-lc.aac", L"mpeg1-mp2.mpg"
    };
    media_fixture_source input;
    media_compressed_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_session session;
    unsigned char *data;
    pm_position maximum;
    int bytes;
    int test;
    int iteration;
    int attempt;
    int result;

    session = NULL;
    data = NULL;
    maximum = (((pm_position)0x7fffffff) << 32) | (pm_position)0xffffffffUL;
    for (test = 0; test < 4; test++) {
        data = media_compressed_load(names[test], &bytes);
        g_media_compressed_error = "scheduled video fixture load";
        if (data == NULL) goto fail;
        for (iteration = 0; iteration < 2; iteration++) {
            media_compressed_init(&input, &sink, &source, &output, &options);
            media_clock_reset_sink(&sink, test);
            input.data = data;
            input.bytes = bytes;
            source.seek = iteration ? media_fixture_seek : NULL;
            source.tell = iteration ? media_fixture_tell : NULL;
            options.flags = PMEDIA_OPEN_SCHEDULE_VIDEO;
            _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                      "scheduled video case=%d seekable=%d open/deadline", test, iteration);
            g_media_compressed_error = g_media_compressed_detail;
            if (progress != NULL) progress(g_media_compressed_error);
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
                pm_get_backend(session) != PMEDIA_BACKEND_SOFT) goto fail;
            input.read_mode = 2;
            if (!media_clock_expect(session, &sink, -1, 0, PMEDIA_ERROR_ARGUMENT) ||
                !media_clock_expect(session, &sink, 1000000, 1, PMEDIA_OK) ||
                !media_clock_expect(session, &sink, 1000000, 1, PMEDIA_WOULD_BLOCK) ||
                pm_pump(session, 1200000, -1) != PMEDIA_ERROR_ARGUMENT ||
                !media_clock_expect(session, &sink, 1199999, 1, PMEDIA_WOULD_BLOCK) ||
                !media_clock_expect(session, &sink, 999999, 1, PMEDIA_ERROR_ARGUMENT) ||
                pm_seek(session, 100000) != PMEDIA_ERROR_NOT_SEEKABLE ||
                pm_resume(session) != PMEDIA_OK ||
                !media_clock_expect(session, &sink, 1200000, 2, PMEDIA_OK) ||
                !media_clock_expect(session, &sink, 1399999, 2, PMEDIA_WOULD_BLOCK) ||
                !media_clock_expect(session, &sink, 1400000, 3, PMEDIA_OK) ||
                !media_clock_expect(session, &sink, 1400000, 3, PMEDIA_EOF) ||
                pm_pump(session, 1400000, 0) != PMEDIA_EOF ||
                sink.events.eof_events != 1 || sink.events.errors) goto fail;
            if (sink.events.error_callbacks || sink.events.error_events) goto fail;

            g_media_compressed_error = "scheduled video explicit/callback pause and pending rewind";
            if (progress != NULL) progress(g_media_compressed_error);
            if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
            media_clock_reset_sink(&sink, test);
            if (!media_clock_expect(session, &sink, 0, 1, PMEDIA_OK) ||
                !media_clock_expect(session, &sink, 0, 1, PMEDIA_WOULD_BLOCK) ||
                pm_pause(session) != PMEDIA_OK || pm_pause(session) != PMEDIA_OK ||
                pm_pump(session, -1, 0) != PMEDIA_OK ||
                pm_pump(session, 9999999, 0) != PMEDIA_OK || sink.frames != 1 ||
                pm_resume(session) != PMEDIA_OK ||
                !media_clock_expect(session, &sink, 9000000, 1, PMEDIA_WOULD_BLOCK) ||
                !media_clock_expect(session, &sink, 9199999, 1, PMEDIA_WOULD_BLOCK)) goto fail;
            sink.callback_result = PMEDIA_CALLBACK_STOP;
            if (!media_clock_expect(session, &sink, 9200000, 2, PMEDIA_OK) ||
                pm_pump(session, 99999999, 0) != PMEDIA_OK || sink.frames != 2 ||
                pm_resume(session) != PMEDIA_OK) goto fail;
            sink.callback_result = 0;
            if (!media_clock_expect(session, &sink, 10000000, 2, PMEDIA_WOULD_BLOCK) ||
                !media_clock_expect(session, &sink, 10200000, 3, PMEDIA_OK) ||
                !media_clock_expect(session, &sink, 10200000, 3, PMEDIA_EOF) ||
                sink.events.eof_events != 1 || sink.events.errors) goto fail;
            if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
            media_clock_reset_sink(&sink, test);
            if (!media_clock_expect(session, &sink, 0, 1, PMEDIA_OK) ||
                !media_clock_expect(session, &sink, 0, 1, PMEDIA_WOULD_BLOCK) ||
                pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK) goto fail;
            media_clock_reset_sink(&sink, test);
            if (pm_pump(session, 100, 0) != PMEDIA_OK || sink.frames ||
                pm_resume(session) != PMEDIA_OK ||
                !media_clock_expect(session, &sink, 0, 1, PMEDIA_OK)) goto fail;

            g_media_compressed_error = "scheduled video INT64 boundary and late frames without dropping";
            if (progress != NULL) progress(g_media_compressed_error);
            if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
            media_clock_reset_sink(&sink, test);
            if (!media_clock_expect(session, &sink, maximum - 400000, 1, PMEDIA_OK) ||
                !media_clock_expect(session, &sink, maximum - 200001, 1, PMEDIA_WOULD_BLOCK) ||
                !media_clock_expect(session, &sink, maximum - 200000, 2, PMEDIA_OK) ||
                !media_clock_expect(session, &sink, maximum, 3, PMEDIA_OK) ||
                !media_clock_expect(session, &sink, maximum, 3, PMEDIA_EOF)) goto fail;
            if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
            media_clock_reset_sink(&sink, test);
            if (!media_clock_expect(session, &sink, 0, 1, PMEDIA_OK) ||
                !media_clock_expect(session, &sink, maximum, 2, PMEDIA_OK) ||
                !media_clock_expect(session, &sink, maximum, 3, PMEDIA_OK) ||
                !media_clock_expect(session, &sink, maximum, 3, PMEDIA_EOF)) goto fail;

            g_media_compressed_error = "scheduled video stop releases pending frame and close stays quiet";
            if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
            media_clock_reset_sink(&sink, test);
            if (!media_clock_expect(session, &sink, 0, 1, PMEDIA_OK) ||
                !media_clock_expect(session, &sink, 0, 1, PMEDIA_WOULD_BLOCK) ||
                pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK ||
                pm_pump(session, maximum, 0) != PMEDIA_ERROR_STATE ||
                pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
                pm_pause(session) != PMEDIA_ERROR_STATE || pm_resume(session) != PMEDIA_ERROR_STATE ||
                sink.frames != 1 || sink.events.stopped_events != 1 || sink.events.errors ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
            if (sink.frames != 1 || sink.events.eof_events || sink.events.errors) goto fail;

            input.read_mode = 0;
            input.position = 0;
            media_clock_reset_sink(&sink, test);
            g_media_compressed_error = "scheduled video negative callback enters one-shot failed state";
            if (progress != NULL) progress(g_media_compressed_error);
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
            sink.callback_result = -1;
            result = PMEDIA_OK;
            for (attempt = 0; attempt < 128 && result == PMEDIA_OK; attempt++)
                result = pm_pump(session, 0, 2000);
            if (result != PMEDIA_ERROR_CALLBACK || sink.frames != 1 ||
                sink.events.errors || sink.events.error_callbacks != 1 ||
                sink.events.error_events != 1 || sink.events.last_error != PMEDIA_ERROR_CALLBACK ||
                pm_pump(session, 0, 0) != PMEDIA_ERROR_STATE ||
                pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
                pm_stop(session) != PMEDIA_OK || pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
            if (sink.events.error_callbacks != 1 || sink.events.error_events != 1 ||
                sink.frames != 1 || sink.events.eof_events) goto fail;
        }
        free(data);
        data = NULL;
    }
    g_media_compressed_error = "scheduled video unsupported input and option guards";
    if (progress != NULL) progress(g_media_compressed_error);
    media_compressed_init(&input, &sink, &source, &output, &options);
    options.flags = 0x40;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_ARGUMENT ||
        input.position || session != NULL) goto fail;
    options.flags = PMEDIA_OPEN_SCHEDULE_VIDEO;
    options.backend = PMEDIA_BACKEND_AUTO;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_ARGUMENT || input.position) goto fail;
    options.backend = PMEDIA_BACKEND_NATIVE;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_ARGUMENT || input.position) goto fail;
    options.backend = PMEDIA_BACKEND_SOFT;
    output.video = NULL;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_ARGUMENT || input.position) goto fail;
    output.video = media_compressed_video;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_UNSUPPORTED || session != NULL) goto fail;
    for (test = 0; test < 4; test++) {
        data = media_compressed_load(rejected[test], &bytes);
        if (data == NULL) goto fail;
        media_compressed_init(&input, &sink, &source, &output, &options);
        input.data = data;
        input.bytes = bytes;
        options.flags = PMEDIA_OPEN_SCHEDULE_VIDEO;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_UNSUPPORTED ||
            session != NULL || sink.frames || sink.events.blocks || sink.events.eof_events) goto fail;
        free(data);
        data = NULL;
    }
    if (!media_clock_pts_contract(progress)) return FALSE;
    g_media_compressed_error = "scheduled video contract passed";
    if (progress != NULL) progress(g_media_compressed_error);
    return TRUE;
fail:
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    return FALSE;
}

static void media_h263_reset_sink(media_compressed_sink *sink, int test)
{
    memset(sink, 0, sizeof(*sink));
    sink->width = test == 0 ? 352 : 640;
    sink->height = test == 0 ? 288 : 480;
}

BOOL test1347_media_h263_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = { L"h263-cif.avi", L"h263p-vga.avi" };
    media_fixture_source input;
    media_compressed_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_probe_info probe;
    pm_probe_info unchanged;
    pm_stream_info info;
    pm_session session;
    unsigned char *data;
    unsigned long video_hash;
    DWORD start;
    int bytes;
    int test;
    int iteration;
    int pass;
    int result;

    session = NULL;
    data = NULL;
    for (test = 0; test < 2; test++) {
        g_media_compressed_error = test == 0 ? "H263 CIF AVI" : "H263+ VGA AVI";
        if (progress != NULL) progress(g_media_compressed_error);
        data = media_compressed_load(names[test], &bytes);
        if (data == NULL) goto fail;
        media_compressed_init(&input, &sink, &source, &output, &options);
        output.video = media_mpeg4_video;
        input.data = data;
        input.bytes = bytes;
        input.read_chunk = 7;
        input.position = 1;
        memset(&probe, 0, sizeof(probe));
        probe.size = sizeof(probe);
        if (pm_probe(&source, &probe) != PMEDIA_OK || input.position != 1 ||
            probe.stream.container != PMEDIA_CONTAINER_AVI || !probe.stream.has_video ||
            probe.stream.has_audio || probe.stream.video_codec != PMEDIA_CODEC_H263 ||
            probe.stream.width != (test == 0 ? 352 : 640) ||
            probe.stream.height != (test == 0 ? 288 : 480)) goto fail;
        for (iteration = 0; iteration < 3; iteration++) {
            input.position = 0;
            input.read_mode = 0;
            source.seek = iteration == 0 ? NULL : media_fixture_seek;
            source.tell = iteration == 0 ? NULL : media_fixture_tell;
            options.backend = iteration == 0 ? PMEDIA_BACKEND_AUTO : PMEDIA_BACKEND_SOFT;
            media_h263_reset_sink(&sink, test);
            g_media_compressed_error = "H263 open/info/pause";
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
                input.position != bytes || pm_get_backend(session) != PMEDIA_BACKEND_SOFT) goto fail;
            memset(&info, 0, sizeof(info));
            info.size = sizeof(info);
            if (pm_get_stream_info(session, &info) != PMEDIA_OK ||
                info.container != PMEDIA_CONTAINER_AVI || info.video_codec != PMEDIA_CODEC_H263 ||
                info.width != sink.width || info.height != sink.height || info.has_audio ||
                pm_pause(session) != PMEDIA_OK || pm_pump(session, 0, 2000) != PMEDIA_OK ||
                sink.frames || sink.events.blocks || pm_resume(session) != PMEDIA_OK) goto fail;
            video_hash = 0;
            for (pass = 0; pass < 2; pass++) {
                g_media_compressed_error = "H263 STOP/resume/pixel/timeline/drain";
                if (pass == 0) {
                    sink.callback_result = PMEDIA_CALLBACK_STOP;
                    start = GetTickCount();
                    while (sink.frames == 0 && GetTickCount() - start < 5000) {
                        if (pm_pump(session, 0, 2000) != PMEDIA_OK) goto fail;
                    }
                    if (sink.frames != 1 || pm_pump(session, 0, 2000) != PMEDIA_OK ||
                        sink.frames != 1 || sink.events.blocks) goto fail;
                    sink.callback_result = PMEDIA_OK;
                    if (pm_resume(session) != PMEDIA_OK) goto fail;
                }
                result = media_contract_drain(session);
                if (sink.assertion[0] && progress != NULL) progress(sink.assertion);
                _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                          "H263 drain: case=%d session=%d pass=%d ok=%d frames=%d errors=%d eof=%d vh=%lu",
                          test, iteration, pass, result, sink.frames, sink.events.errors,
                          sink.events.eof_events, sink.replay_video_hash);
                g_media_compressed_detail[sizeof(g_media_compressed_detail) - 1] = '\0';
                g_media_compressed_error = g_media_compressed_detail;
                if (progress != NULL) progress(g_media_compressed_error);
                if (!result || sink.frames != 3 || sink.events.blocks || sink.events.errors ||
                    sink.events.error_callbacks || sink.events.eof_events != 1 ||
                    pm_pump(session, 0, 2000) != PMEDIA_EOF || sink.events.eof_events != 1) goto fail;
                if (pass == 0) {
                    video_hash = sink.replay_video_hash;
                    input.read_mode = 2;
                    if (pm_seek(session, -1) != PMEDIA_ERROR_ARGUMENT ||
                        pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK) goto fail;
                    media_h263_reset_sink(&sink, test);
                    if (pm_pump(session, 0, 2000) != PMEDIA_OK || sink.frames ||
                        sink.events.eof_events || pm_resume(session) != PMEDIA_OK) goto fail;
                } else if (sink.replay_video_hash != video_hash) goto fail;
            }
            if (pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK ||
                sink.events.stopped_events != 1 || pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
                pm_pump(session, 0, 2000) != PMEDIA_ERROR_STATE ||
                pm_pause(session) != PMEDIA_ERROR_STATE || pm_resume(session) != PMEDIA_ERROR_STATE ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
        g_media_compressed_error = "H263 smaller application limit";
        input.position = 0;
        input.read_mode = 0;
        media_h263_reset_sink(&sink, test);
        options.max_video_width = 160;
        options.max_video_height = 120;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_LIMIT || session != NULL ||
            sink.events.last_error != PMEDIA_ERROR_LIMIT || sink.events.error_callbacks != 1 ||
            sink.frames || sink.events.blocks) goto fail;
        options.max_video_width = 0;
        options.max_video_height = 0;
        input.position = 0;
        media_h263_reset_sink(&sink, test);
        sink.callback_result = -1;
        g_media_compressed_error = "H263 negative video callback";
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
            media_contract_drain(session) || sink.frames != 1 ||
            sink.events.last_error != PMEDIA_ERROR_CALLBACK || sink.events.error_callbacks != 1 ||
            sink.events.error_events != 1 || sink.events.eof_events ||
            pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        input.position = 0;
        input.bytes = 8;
        media_h263_reset_sink(&sink, test);
        memset(&probe, 0xa5, sizeof(probe));
        probe.size = sizeof(probe);
        unchanged = probe;
        g_media_compressed_error = "H263 truncated header preserves probe";
        if (pm_probe(&source, &probe) != PMEDIA_ERROR_FORMAT || input.position != 0 ||
            memcmp(&probe, &unchanged, sizeof(probe)) != 0 ||
            pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_FORMAT || session != NULL ||
            sink.events.last_error != PMEDIA_ERROR_FORMAT || sink.events.error_callbacks != 1 ||
            sink.frames || sink.events.blocks) goto fail;
        free(data);
        data = NULL;
    }
    g_media_compressed_error = "H263 over-VGA probe/open rejects despite enlarged options";
    data = media_compressed_load(L"h263-oversize.avi", &bytes);
    if (data == NULL) goto fail;
    media_compressed_init(&input, &sink, &source, &output, &options);
    input.data = data;
    input.bytes = bytes;
    options.max_video_width = 4096;
    options.max_video_height = 4096;
    memset(&probe, 0xa5, sizeof(probe));
    probe.size = sizeof(probe);
    unchanged = probe;
    if (pm_probe(&source, &probe) != PMEDIA_ERROR_LIMIT || input.position != 0 ||
        memcmp(&probe, &unchanged, sizeof(probe)) != 0 ||
        pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_LIMIT || session != NULL ||
        sink.events.last_error != PMEDIA_ERROR_LIMIT || sink.events.error_callbacks != 1 ||
        sink.frames || sink.events.blocks) goto fail;
    free(data);
    g_media_compressed_error = "H263 contract passed";
    return TRUE;
fail:
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    return FALSE;
}

static int media_annexb_video(void *context, const pm_video_frame *frame)
{
    media_compressed_sink *sink;
    int plane;
    int width;
    int height;
    int x;
    int y;
    int target;
    int value;

    sink = (media_compressed_sink *)context;
    if (frame == NULL || frame->size != sizeof(*frame) ||
        frame->format != PMEDIA_PIXEL_I420 || frame->width != sink->width ||
        frame->height != sink->height || frame->pts_us != -1 ||
        frame->duration_us != sink->video_duration_us ||
        (frame->flags & (PMEDIA_FRAME_INTERLACED | PMEDIA_FRAME_FULL_RANGE | PMEDIA_FRAME_PTS_INFERRED)) ||
        !!(frame->flags & PMEDIA_FRAME_KEY) != (sink->frames % 3 == 0)) goto invalid;
    for (plane = 0; plane < 3; plane++) {
        width = plane == 0 ? frame->width : frame->width / 2;
        height = plane == 0 ? frame->height : frame->height / 2;
        target = plane == 0 ? 81 : (plane == 1 ? 90 : 240);
        if (frame->plane[plane] == NULL || frame->stride[plane] < width) goto invalid;
        for (y = 0; y < height; y += 17) {
            for (x = 0; x < width; x += 17) {
                value = frame->plane[plane][y * frame->stride[plane] + x];
                if (value < target - 1 || value > target + 1) goto invalid;
                sink->replay_video_hash = sink->replay_video_hash * 33UL + value;
            }
        }
    }
    sink->frames++;
    return sink->callback_result;
invalid:
    if (frame != NULL) {
        _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                  "AnnexB frame=%d pts=%I64d duration=%I64d flags=%lu size=%dx%d",
                  sink->frames, frame->pts_us, frame->duration_us, frame->flags,
                  frame->width, frame->height);
        g_media_compressed_detail[sizeof(g_media_compressed_detail) - 1] = '\0';
        g_media_compressed_error = g_media_compressed_detail;
        strcpy(sink->assertion, g_media_compressed_detail);
    }
    sink->events.errors++;
    return -1;
}

BOOL test1349_media_annexb_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = { L"annexb-baseline-aac.h264", L"annexb-main-vga.h264",
        L"annexb-no-timing.h264", L"annexb-repeat-sps.h264",
        L"annexb-high.h264", L"annexb-high422.h264", L"annexb-interlaced.h264", L"annexb-oversize.h264",
        L"annexb-change-no-timing.h264", L"annexb-change-main-vga.h264", L"annexb-change-high.h264",
        L"annexb-change-high422.h264", L"annexb-change-interlaced.h264", L"annexb-change-oversize.h264",
        L"annexb-bad-sps.h264", L"annexb-bad-pps.h264", L"annexb-missing-pps.h264",
        L"annexb-orphan-pps.h264", L"annexb-late-bad-sps.h264", L"annexb-late-bad-pps.h264",
        L"annexb-cut-idr.h264", L"annexb-cut-p.h264", L"annexb-two-frames.h264",
        L"annexb-repeat-pps.h264", L"annexb-change-pps.h264", L"annexb-pps-id1.h264",
        L"annexb-dangling-pps.h264", L"annexb-late-dangling-pps.h264", L"annexb-pps-missing-sps.h264",
        L"annexb-sps-4096.h264", L"annexb-sps-4097.h264", L"annexb-pps-4096.h264",
        L"annexb-pps-4097.h264", L"annexb-late-pps-4097.h264", L"annexb-slice-before-pps.h264" };
    media_fixture_source input;
    media_compressed_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_probe_info probe;
    pm_probe_info unchanged;
    pm_session session;
    unsigned char *data;
    unsigned long hash;
    int bytes;
    int test;
    int iteration;
    int pass;
    int expected;
    int actual;
    int frame_count;
    DWORD start;

    data = NULL;
    session = NULL;
    for (test = 0; test < 35; test++) {
        memset(&sink, 0, sizeof(sink));
        _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail), "AnnexB case=%d", test);
        if (progress != NULL) progress(g_media_compressed_detail);
        g_media_compressed_error = "AnnexB probe/open";
        data = media_compressed_load(names[test], &bytes);
        if (data == NULL) goto fail;
        media_compressed_init(&input, &sink, &source, &output, &options);
        output.video = media_annexb_video;
        input.data = data;
        input.bytes = bytes;
        input.read_chunk = 1;
        memset(&probe, 0xa5, sizeof(probe));
        probe.size = sizeof(probe);
        unchanged = probe;
        if ((test >= 4 && test < 20) || test == 24 || test >= 26) {
            expected = test == 24 ? PMEDIA_ERROR_UNSUPPORTED :
                test == 30 || test == 32 || test == 33 ? PMEDIA_ERROR_LIMIT :
                test >= 14 ? PMEDIA_ERROR_FORMAT :
                test == 7 || test == 13 ? PMEDIA_ERROR_LIMIT : PMEDIA_ERROR_UNSUPPORTED;
            options.max_video_width = options.max_video_height = 4096;
            actual = pm_probe(&source, &probe);
            _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                      "AnnexB reject case=%d expected=%d actual=%d", test, expected, actual);
            g_media_compressed_error = g_media_compressed_detail;
            if (actual != expected || input.position != 0 ||
                memcmp(&probe, &unchanged, sizeof(probe)) ||
                pm_open(&source, &options, &output, &session) != expected || session != NULL ||
                sink.events.error_callbacks != 1 || sink.events.last_error != expected ||
                sink.frames || sink.events.blocks) goto fail;
        } else if (test == 20 || test == 21) {
            input.position = 1;
            if (pm_probe(&source, &probe) != PMEDIA_OK || input.position != 1) goto fail;
            for (iteration = 0; iteration < 3; iteration++) {
                memset(&sink, 0, sizeof(sink));
                sink.width = 320;
                sink.height = 240;
                sink.video_duration_us = 200000;
                input.position = input.read_mode = 0;
                source.seek = iteration == 0 ? NULL : media_fixture_seek;
                source.tell = iteration == 0 ? NULL : media_fixture_tell;
                options.backend = iteration == 0 ? PMEDIA_BACKEND_AUTO : PMEDIA_BACKEND_SOFT;
                if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
                input.read_mode = 2;
                actual = PMEDIA_OK;
                start = GetTickCount();
                while (actual == PMEDIA_OK && GetTickCount() - start < 5000)
                    actual = pm_pump(session, 0, 2000);
                _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                          "AnnexB payload case=%d rc=%d frames=%d", test, actual, sink.frames);
                g_media_compressed_error = g_media_compressed_detail;
                if (progress != NULL) progress(g_media_compressed_detail);
                if (actual != PMEDIA_ERROR_FORMAT || sink.frames != (test == 20 ? 0 : 2) ||
                    sink.events.blocks || sink.events.errors || sink.events.eof_events ||
                    sink.events.error_callbacks != 1 || sink.events.error_events != 1 ||
                    sink.events.last_error != PMEDIA_ERROR_FORMAT || !pm_last_error(session)[0] ||
                    pm_pump(session, 0, 2000) != PMEDIA_ERROR_STATE ||
                    pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
                    pm_resume(session) != PMEDIA_ERROR_STATE ||
                    sink.events.error_callbacks != 1 || sink.events.eof_events ||
                    pm_close(session) != PMEDIA_OK) goto fail;
                session = NULL;
            }
        } else {
            input.position = 1;
            if (pm_probe(&source, &probe) != PMEDIA_OK || input.position != 1 ||
                probe.stream.container != PMEDIA_CONTAINER_RAW || !probe.stream.has_video ||
                probe.stream.has_audio || probe.stream.video_codec != PMEDIA_CODEC_H264 ||
                probe.stream.width != (test == 1 ? 640 : 320) ||
                probe.stream.height != (test == 1 ? 480 : 240)) goto fail;
            frame_count = test == 22 ? 2 : test == 3 ? 6 : 3;
            for (iteration = 0; iteration < 3; iteration++) {
                input.position = input.read_mode = 0;
                source.seek = iteration == 0 ? NULL : media_fixture_seek;
                source.tell = iteration == 0 ? NULL : media_fixture_tell;
                options.backend = iteration == 0 ? PMEDIA_BACKEND_AUTO : PMEDIA_BACKEND_SOFT;
                memset(&sink, 0, sizeof(sink));
                sink.width = test == 1 ? 640 : 320;
                sink.height = test == 1 ? 480 : 240;
                sink.video_duration_us = test == 2 ? 0 : 200000;
                if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
                    pm_get_backend(session) != PMEDIA_BACKEND_SOFT || input.position != bytes) goto fail;
                if (pm_seek(session, -1) != PMEDIA_ERROR_ARGUMENT ||
                    pm_seek(session, 200000) != PMEDIA_ERROR_NOT_SEEKABLE ||
                    sink.frames || sink.events.blocks || sink.events.error_callbacks) goto fail;
                hash = 0;
                for (pass = 0; pass < 3; pass++) {
                    if (pm_pause(session) != PMEDIA_OK || pm_pump(session, 0, 2000) != PMEDIA_OK ||
                        sink.frames || pm_resume(session) != PMEDIA_OK) goto fail;
                    sink.callback_result = PMEDIA_CALLBACK_STOP;
                    start = GetTickCount();
                    while (sink.frames == 0 && GetTickCount() - start < 5000)
                        if (pm_pump(session, 0, 2000) != PMEDIA_OK) goto fail;
                    if (sink.frames != 1 || pm_pump(session, 0, 2000) != PMEDIA_OK || sink.frames != 1) goto fail;
                    sink.callback_result = PMEDIA_OK;
                    if (pm_resume(session) != PMEDIA_OK || !media_contract_drain(session) ||
                        sink.frames != frame_count || sink.events.blocks || sink.events.errors ||
                        sink.events.error_callbacks || sink.events.eof_events != 1 ||
                        pm_pump(session, 0, 2000) != PMEDIA_EOF || sink.events.eof_events != 1) goto fail;
                    if (pass == 0) hash = sink.replay_video_hash;
                    else if (hash != sink.replay_video_hash) goto fail;
                    if (progress != NULL) progress("AnnexB expected frames/duration, unknown PTS, replay hash OK");
                    if (pass < 2) {
                        g_media_compressed_error = "AnnexB seek zero";
                        input.read_mode = 2;
                        if (pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK) goto fail;
                        memset(&sink, 0, sizeof(sink));
                        sink.width = test == 1 ? 640 : 320;
                        sink.height = test == 1 ? 480 : 240;
                        sink.video_duration_us = test == 2 ? 0 : 200000;
                    }
                }
                if (pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK ||
                    sink.events.stopped_events != 1 || pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
                    pm_pump(session, 0, 2000) != PMEDIA_ERROR_STATE ||
                    pm_pause(session) != PMEDIA_ERROR_STATE || pm_resume(session) != PMEDIA_ERROR_STATE ||
                    pm_close(session) != PMEDIA_OK) goto fail;
                session = NULL;
            }
            input.position = input.read_mode = 0;
            memset(&sink, 0, sizeof(sink));
            sink.width = test == 1 ? 640 : 320;
            sink.height = test == 1 ? 480 : 240;
            sink.video_duration_us = test == 2 ? 0 : 200000;
            sink.callback_result = -1;
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK || media_contract_drain(session) ||
                sink.events.last_error != PMEDIA_ERROR_CALLBACK || sink.events.error_callbacks != 1 ||
                sink.events.error_events != 1 || sink.frames != 1 || sink.events.eof_events ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
            input.position = 0;
            input.bytes = 3;
            memset(&sink, 0, sizeof(sink));
            memset(&probe, 0xa5, sizeof(probe));
            probe.size = sizeof(probe);
            unchanged = probe;
            if (pm_probe(&source, &probe) != PMEDIA_ERROR_FORMAT || input.position != 0 ||
                memcmp(&probe, &unchanged, sizeof(probe)) ||
                pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_FORMAT || session != NULL ||
                sink.events.error_callbacks != 1 || sink.frames || sink.events.blocks) goto fail;
        }
        free(data);
        data = NULL;
    }
    return TRUE;
fail:
    if (sink.assertion[0] && progress != NULL) progress(sink.assertion);
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    return FALSE;
}

static void media_flv_reset_sink(media_compressed_sink *sink, int test)
{
    memset(sink, 0, sizeof(*sink));
    sink->width = test == 0 ? 320 : 640;
    sink->height = test == 0 ? 240 : 480;
    sink->channels = test == 0 ? 2 : 0;
    sink->video_start_us = test == 0 ? 21000 : 400000;
}

static int media_flv_audio(void *context, const pm_audio_block *block)
{
    media_compressed_sink *sink;
    pm_position expected;

    sink = (media_compressed_sink *)context;
    expected = sink->events.blocks == 0 ? 0 :
        (pm_position)(21 + ((sink->events.blocks - 1) * 1024 + 24) / 48) * 1000;
    if (block == NULL || block->samples != 1024 || block->pts_us != expected) {
        strcpy(sink->assertion, "FLV AAC millisecond timestamp/sample mismatch");
        sink->events.errors++;
        return -1;
    }
    return media_aac_replay_audio(context, block);
}

BOOL test1348_media_flv_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = { L"flv-h264-aac.flv", L"flv-main-vga.flv" };
    static const WCHAR *rejects[] = { L"flv-oversize.flv", L"flv1-unsupported.flv" };
    media_fixture_source input;
    media_compressed_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_probe_info probe;
    pm_probe_info unchanged;
    pm_stream_info info;
    pm_session session;
    unsigned char *data;
    unsigned char *reference;
    unsigned long video_hash;
    DWORD start;
    int bytes;
    int test;
    int iteration;
    int pass;
    int result;
    int count;
    int expected;

    session = NULL;
    data = NULL;
    reference = (unsigned char *)malloc(122880);
    if (reference == NULL) return FALSE;
    for (test = 0; test < 2; test++) {
        g_media_compressed_error = test == 0 ? "FLV Baseline/AAC" : "FLV Main VGA B-frame";
        if (progress != NULL) progress(g_media_compressed_error);
        data = media_compressed_load(names[test], &bytes);
        if (data == NULL) goto fail;
        media_compressed_init(&input, &sink, &source, &output, &options);
        output.video = media_mpeg4_video;
        output.audio = media_flv_audio;
        input.data = data;
        input.bytes = bytes;
        input.read_chunk = 7;
        input.position = 1;
        memset(&probe, 0, sizeof(probe));
        probe.size = sizeof(probe);
        if (pm_probe(&source, &probe) != PMEDIA_OK || input.position != 1 ||
            probe.stream.container != PMEDIA_CONTAINER_FLV || !probe.stream.has_video ||
            probe.stream.video_codec != PMEDIA_CODEC_H264 ||
            probe.stream.width != (test == 0 ? 320 : 640) ||
            probe.stream.height != (test == 0 ? 240 : 480) ||
            probe.stream.has_audio != (test == 0) || (test == 0 &&
            (probe.stream.audio_codec != PMEDIA_CODEC_AAC_LC ||
             probe.stream.sample_rate != 48000 || probe.stream.channels != 2))) goto fail;
        for (iteration = 0; iteration < 3; iteration++) {
            input.position = 0;
            input.read_mode = 0;
            source.seek = iteration == 0 ? NULL : media_fixture_seek;
            source.tell = iteration == 0 ? NULL : media_fixture_tell;
            options.backend = iteration == 0 ? PMEDIA_BACKEND_AUTO : PMEDIA_BACKEND_SOFT;
            media_flv_reset_sink(&sink, test);
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
                input.position != bytes || pm_get_backend(session) != PMEDIA_BACKEND_SOFT) goto fail;
            memset(&info, 0, sizeof(info));
            info.size = sizeof(info);
            if (pm_get_stream_info(session, &info) != PMEDIA_OK ||
                info.container != PMEDIA_CONTAINER_FLV || info.width != sink.width ||
                info.height != sink.height || info.has_audio != (test == 0) ||
                pm_pause(session) != PMEDIA_OK || pm_pump(session, 0, 2000) != PMEDIA_OK ||
                sink.frames || sink.events.blocks || pm_resume(session) != PMEDIA_OK) goto fail;
            video_hash = 0;
            for (pass = 0; pass < 3; pass++) {
                sink.aac_reference = test == 0 ? reference : NULL;
                sink.aac_reference_bytes = test == 0 ? 122880 : 0;
                sink.aac_compare = pass != 0;
                if (pass == 0) {
                    if (test == 0) sink.audio_callback_result = PMEDIA_CALLBACK_STOP;
                    else sink.callback_result = PMEDIA_CALLBACK_STOP;
                    start = GetTickCount();
                    while ((test == 0 ? sink.events.blocks : sink.frames) == 0 &&
                           GetTickCount() - start < 5000) {
                        if (pm_pump(session, 0, 2000) != PMEDIA_OK) goto fail;
                    }
                    count = test == 0 ? sink.frames : sink.events.blocks;
                    if ((test == 0 ? sink.events.blocks : sink.frames) != 1 ||
                        pm_pump(session, 0, 2000) != PMEDIA_OK ||
                        (test == 0 ? sink.events.blocks : sink.frames) != 1 ||
                        (test == 0 ? sink.frames : sink.events.blocks) != count) goto fail;
                    sink.audio_callback_result = PMEDIA_OK;
                    sink.callback_result = PMEDIA_OK;
                    if (pm_resume(session) != PMEDIA_OK) goto fail;
                }
                result = media_contract_drain(session);
                if (sink.assertion[0] && progress != NULL) progress(sink.assertion);
                _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                          "FLV drain case=%d session=%d pass=%d ok=%d frames=%d blocks=%d samples=%d errors=%d eof=%d vh=%lu pcm_bytes=%d compare=%d",
                          test, iteration, pass, result, sink.frames, sink.events.blocks,
                          sink.events.samples, sink.events.errors, sink.events.eof_events,
                          sink.replay_video_hash, sink.aac_reference_position, sink.aac_compare);
                g_media_compressed_detail[sizeof(g_media_compressed_detail) - 1] = '\0';
                g_media_compressed_error = g_media_compressed_detail;
                if (progress != NULL) progress(g_media_compressed_error);
                if (!result || sink.frames != 3 || sink.events.blocks != (test == 0 ? 30 : 0) ||
                    sink.events.samples != (test == 0 ? 30720 : 0) || sink.events.errors ||
                    sink.events.error_callbacks || sink.events.eof_events != 1 ||
                    (test == 0 && (sink.audio_magnitude < 1000000 ||
                     sink.aac_reference_position != 122880)) ||
                    pm_pump(session, 0, 2000) != PMEDIA_EOF || sink.events.eof_events != 1) goto fail;
                if (pass == 0) video_hash = sink.replay_video_hash;
                else if (sink.replay_video_hash != video_hash) goto fail;
                if (pass < 2) {
                    input.read_mode = 2;
                    if (pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK) goto fail;
                    media_flv_reset_sink(&sink, test);
                    if (pm_pump(session, 0, 2000) != PMEDIA_OK || sink.frames ||
                        sink.events.blocks || sink.events.eof_events || pm_resume(session) != PMEDIA_OK) goto fail;
                }
            }
            if (pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK ||
                sink.events.stopped_events != 1 || pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
                pm_pump(session, 0, 2000) != PMEDIA_ERROR_STATE ||
                pm_pause(session) != PMEDIA_ERROR_STATE || pm_resume(session) != PMEDIA_ERROR_STATE ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
        input.position = 0;
        input.read_mode = 0;
        media_flv_reset_sink(&sink, test);
        if (test == 0) sink.audio_callback_result = -1;
        else sink.callback_result = -1;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
            media_contract_drain(session) || sink.events.last_error != PMEDIA_ERROR_CALLBACK ||
            sink.events.error_callbacks != 1 || sink.events.error_events != 1 || sink.events.eof_events ||
            (test == 0 ? sink.events.blocks : sink.frames) != 1 || pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        input.position = 0;
        input.bytes = 8;
        media_flv_reset_sink(&sink, test);
        memset(&probe, 0xa5, sizeof(probe));
        probe.size = sizeof(probe);
        unchanged = probe;
        if (pm_probe(&source, &probe) != PMEDIA_ERROR_FORMAT || input.position != 0 ||
            memcmp(&probe, &unchanged, sizeof(probe)) != 0 ||
            pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_FORMAT || session != NULL ||
            sink.events.error_callbacks != 1 || sink.frames || sink.events.blocks) goto fail;
        free(data);
        data = NULL;
    }
    for (test = 0; test < 2; test++) {
        g_media_compressed_error = test == 0 ? "FLV over-VGA reject" : "FLV1 unsupported reject";
        if (progress != NULL) progress(g_media_compressed_error);
        data = media_compressed_load(rejects[test], &bytes);
        if (data == NULL) goto fail;
        media_compressed_init(&input, &sink, &source, &output, &options);
        input.data = data;
        input.bytes = bytes;
        options.max_video_width = 4096;
        options.max_video_height = 4096;
        expected = test == 0 ? PMEDIA_ERROR_LIMIT : PMEDIA_ERROR_UNSUPPORTED;
        memset(&probe, 0xa5, sizeof(probe));
        probe.size = sizeof(probe);
        unchanged = probe;
        if (pm_probe(&source, &probe) != expected || input.position != 0 ||
            memcmp(&probe, &unchanged, sizeof(probe)) != 0 ||
            pm_open(&source, &options, &output, &session) != expected || session != NULL ||
            sink.events.last_error != expected || sink.events.error_callbacks != 1 ||
            sink.frames || sink.events.blocks) goto fail;
        free(data);
        data = NULL;
    }
    free(reference);
    return TRUE;
fail:
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    free(reference);
    return FALSE;
}

BOOL test1334_media_mpeg_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = { L"mpeg2-mp2.ts", L"mpeg1-mp2.mpg" };
    static const WCHAR *rejected[] = { L"mpeg2-interlaced.ts", L"mpeg2-oversize.ts" };
    media_fixture_source input;
    media_compressed_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_probe_info probe;
    pm_probe_info unchanged;
    pm_stream_info info;
    pm_session session;
    unsigned char *data;
    int bytes;
    int test;
    int iteration;
    int pass;
    int result;
    int expected;
    DWORD start;

    session = NULL;
    data = NULL;
    for (test = 0; test < 2; test++) {
        g_media_compressed_error = test == 0 ? "TS MPEG2 B-frame + MP2 nonzero timestamps" :
                                              "PS MPEG1 B-frame + MP2 nonzero timestamps";
        if (progress != NULL) progress(g_media_compressed_error);
        data = media_compressed_load(names[test], &bytes);
        if (data == NULL) goto fail;
        media_compressed_init(&input, &sink, &source, &output, &options);
        input.data = data;
        input.bytes = bytes;
        input.read_chunk = 13;
        input.position = 1;
        memset(&probe, 0, sizeof(probe));
        probe.size = sizeof(probe);
        result = pm_probe(&source, &probe);
        _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                  "MPEG probe: result=%d container=%d video=%d %dx%d audio=%d rate=%d channels=%d",
                  result, probe.stream.container, probe.stream.video_codec,
                  probe.stream.width, probe.stream.height, probe.stream.audio_codec,
                  probe.stream.sample_rate, probe.stream.channels);
        g_media_compressed_error = g_media_compressed_detail;
        if (progress != NULL) progress(g_media_compressed_error);
        if (result != PMEDIA_OK || input.position != 1 ||
            probe.stream.container != (test == 0 ? PMEDIA_CONTAINER_MPEG_TS : PMEDIA_CONTAINER_MPEG_PS) ||
            !probe.stream.has_video || !probe.stream.has_audio ||
            probe.stream.video_codec != (test == 0 ? PMEDIA_CODEC_MPEG2_VIDEO : PMEDIA_CODEC_MPEG1_VIDEO) ||
            probe.stream.audio_codec != PMEDIA_CODEC_MP2 || probe.stream.width != 320 ||
            probe.stream.height != 240 || probe.stream.sample_rate != 48000 || probe.stream.channels != 1) goto fail;
        for (iteration = 0; iteration < 3; iteration++) {
            input.position = 0;
            source.seek = iteration == 0 ? NULL : media_fixture_seek;
            source.tell = iteration == 0 ? NULL : media_fixture_tell;
            options.backend = iteration == 0 ? PMEDIA_BACKEND_AUTO : PMEDIA_BACKEND_SOFT;
            memset(&sink, 0, sizeof(sink));
            sink.width = 320;
            sink.height = 240;
            sink.channels = 1;
            sink.video_start_us = 2000000;
            sink.video_duration_us = 40000;
            sink.check_audio_timeline = 1;
            sink.audio_start_us = 1989978;
            sink.inferred_last_frame = test == 1;
            result = pm_open(&source, &options, &output, &session);
            if (result != PMEDIA_OK || pm_get_backend(session) != PMEDIA_BACKEND_SOFT ||
                input.position != bytes) goto fail;
            memset(&info, 0, sizeof(info));
            info.size = sizeof(info);
            if (pm_get_stream_info(session, &info) != PMEDIA_OK ||
                info.container != probe.stream.container || info.video_codec != probe.stream.video_codec ||
                info.audio_codec != PMEDIA_CODEC_MP2 || info.sample_rate != 48000 || info.channels != 1 ||
                pm_pause(session) != PMEDIA_OK || pm_pump(session, 0, 2000) != PMEDIA_OK ||
                sink.frames || sink.events.blocks || pm_resume(session) != PMEDIA_OK) goto fail;
            for (pass = 0; pass < 2; pass++) {
                if (pass == 0) {
                    sink.callback_result = PMEDIA_CALLBACK_STOP;
                    start = GetTickCount();
                    while (sink.frames == 0 && GetTickCount() - start < 5000) {
                        if (pm_pump(session, 0, 2000) != PMEDIA_OK) goto fail;
                    }
                    expected = sink.events.blocks;
                    if (sink.frames != 1 || pm_pump(session, 0, 2000) != PMEDIA_OK ||
                        sink.frames != 1 || sink.events.blocks != expected) goto fail;
                    sink.callback_result = PMEDIA_OK;
                    if (pm_resume(session) != PMEDIA_OK) goto fail;
                }
                result = media_contract_drain(session);
                if (sink.assertion[0] != '\0' && progress != NULL) progress(sink.assertion);
                _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                          "MPEG drain: case=%d iteration=%d pass=%d ok=%d frames=%d blocks=%d samples=%d energy=%lu errors=%d eof=%d",
                          test, iteration, pass, result, sink.frames, sink.events.blocks,
                          sink.events.samples, sink.audio_magnitude, sink.events.errors, sink.events.eof_events);
                g_media_compressed_error = g_media_compressed_detail;
                if (progress != NULL) progress(g_media_compressed_error);
                if (!result || sink.frames != 3 || sink.events.samples != 5760 || sink.events.blocks != 5 ||
                    sink.audio_magnitude < 1000000 || sink.events.errors || sink.events.error_callbacks ||
                    sink.events.eof_events != 1 || pm_pump(session, 0, 2000) != PMEDIA_EOF ||
                    sink.events.eof_events != 1) goto fail;
                if (pass == 0) {
                    g_media_compressed_error = "MPEG seek zero after EOF";
                    if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
                    memset(&sink, 0, sizeof(sink));
                    sink.width = 320;
                    sink.height = 240;
                    sink.channels = 1;
                    sink.video_start_us = 2000000;
                    sink.video_duration_us = 40000;
                    sink.check_audio_timeline = 1;
                    sink.audio_start_us = 1989978;
                    sink.inferred_last_frame = test == 1;
                }
            }
            if (pm_stop(session) != PMEDIA_OK || pm_pump(session, 0, 2000) != PMEDIA_ERROR_STATE ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
        g_media_compressed_error = "truncated MPEG header without output";
        if (progress != NULL) progress(g_media_compressed_error);
        input.position = 0;
        input.bytes = 8;
        memset(&sink, 0, sizeof(sink));
        if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_FORMAT ||
            session != NULL || sink.events.last_error != PMEDIA_ERROR_FORMAT ||
            sink.events.error_callbacks != 1 || sink.frames || sink.events.blocks) goto fail;
        free(data);
        data = NULL;
    }
    for (test = 0; test < 2; test++) {
        g_media_compressed_error = test == 0 ? "reject interlaced MPEG2" : "reject over-VGA MPEG2";
        if (progress != NULL) progress(g_media_compressed_error);
        data = media_compressed_load(rejected[test], &bytes);
        if (data == NULL) goto fail;
        media_compressed_init(&input, &sink, &source, &output, &options);
        input.data = data;
        input.bytes = bytes;
        options.max_video_width = 4096;
        options.max_video_height = 4096;
        memset(&probe, 0xa5, sizeof(probe));
        probe.size = sizeof(probe);
        unchanged = probe;
        expected = test == 0 ? PMEDIA_ERROR_UNSUPPORTED : PMEDIA_ERROR_LIMIT;
        if (pm_probe(&source, &probe) != expected || memcmp(&probe, &unchanged, sizeof(probe)) != 0 ||
            input.position != 0 || pm_open(&source, &options, &output, &session) != expected ||
            session != NULL || sink.events.last_error != expected || sink.events.error_callbacks != 1 ||
            sink.frames || sink.events.blocks) goto fail;
        free(data);
        data = NULL;
    }
    g_media_compressed_error = "MPEG contract passed";
    return TRUE;

fail:
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    return FALSE;
}

typedef struct media_ima_sink {
    media_fixture_output events;
    const unsigned char *reference;
    int channels;
    int samples_per_block;
    int total_frames;
    int cursor;
    int callback_result;
} media_ima_sink;

static int media_ima_audio(void *context, const pm_audio_block *block)
{
    media_ima_sink *sink;
    int frames;
    int i;
    sink = (media_ima_sink *)context;
    frames = sink->samples_per_block - sink->cursor % sink->samples_per_block;
    if (frames > sink->total_frames - sink->cursor) frames = sink->total_frames - sink->cursor;
    if (block == NULL || block->size != sizeof(*block) || block->data == NULL ||
        block->sample_rate != 8000 || block->channels != sink->channels ||
        block->samples != frames || frames <= 0 || block->bytes != frames * sink->channels * 2 ||
        block->pts_us != (pm_position)sink->cursor * 125 ||
        block->duration_us != (pm_position)frames * 125) goto invalid;
    if (sink->reference != NULL) {
        if (memcmp(block->data, sink->reference + sink->cursor * sink->channels * 2,
                   (size_t)block->bytes) != 0) goto invalid;
    } else {
        for (i = 0; i < block->bytes; i++) if (block->data[i] != 0) goto invalid;
    }
    sink->cursor += frames;
    sink->events.blocks++;
    sink->events.samples += frames;
    return sink->callback_result;
invalid:
    sink->events.errors++;
    g_media_contract_error = "IMA PCM bytes/block/PTS assertion";
    return -1;
}

static void media_ima_reset(media_ima_sink *sink, const unsigned char *reference,
                            int channels, int samples_per_block, int total, int cursor)
{
    memset(sink, 0, sizeof(*sink));
    sink->reference = reference;
    sink->channels = channels;
    sink->samples_per_block = samples_per_block;
    sink->total_frames = total;
    sink->cursor = cursor;
}

static void media_ima_put16(unsigned char *data, unsigned int value)
{
    data[0] = (unsigned char)value;
    data[1] = (unsigned char)(value >> 8);
}

static void media_ima_put32(unsigned char *data, unsigned long value)
{
    data[0] = (unsigned char)value;
    data[1] = (unsigned char)(value >> 8);
    data[2] = (unsigned char)(value >> 16);
    data[3] = (unsigned char)(value >> 24);
}

typedef struct media_audio_clock_sink {
    media_fixture_output events;
    unsigned char *reference;
    int reference_bytes;
    int reference_samples[64];
    int reference_blocks;
    int offset;
    int compare;
    int scheduled;
    int rate;
    int channels;
    int response;
    int offers;
} media_audio_clock_sink;

static int media_audio_clock_output(void *context, const pm_audio_block *block)
{
    media_audio_clock_sink *sink;
    int index;
    sink = (media_audio_clock_sink *)context;
    index = sink->events.blocks;
    sink->offers++;
    if (block == NULL || block->data == NULL || block->size != sizeof(*block) ||
        block->sample_rate != sink->rate || block->channels != sink->channels ||
        block->samples < 1 || block->samples > 8192 || block->bytes > 32768 ||
        block->bytes != block->samples * sink->channels * 2 || index >= 64 ||
        block->duration_us != (pm_position)block->samples * 1000000 / sink->rate ||
        (sink->scheduled && block->pts_us != (pm_position)sink->events.samples * 1000000 / sink->rate) ||
        block->bytes > 122880 - sink->offset) goto invalid;
    if (sink->compare) {
        if (index >= sink->reference_blocks || sink->reference_samples[index] != block->samples ||
            block->bytes > sink->reference_bytes - sink->offset ||
            memcmp(block->data, sink->reference + sink->offset, (size_t)block->bytes)) goto invalid;
    } else {
        memcpy(sink->reference + sink->offset, block->data, (size_t)block->bytes);
        sink->reference_samples[index] = block->samples;
    }
    if (sink->scheduled && sink->response == PMEDIA_WOULD_BLOCK) return PMEDIA_WOULD_BLOCK;
    if (sink->response < 0) return sink->response;
    sink->offset += block->bytes;
    sink->events.samples += block->samples;
    sink->events.blocks++;
    return sink->response;
invalid:
    sink->events.errors++;
    return PMEDIA_ERROR_CALLBACK;
}

static BOOL media_audio_clock_expect(pm_session session, media_audio_clock_sink *sink,
                                    pm_position clock, int blocks, int expected)
{
    int attempt;
    int result;
    int previous_offers;
    int previous_blocks;
    result = PMEDIA_OK;
    for (attempt = 0; attempt < 128; attempt++) {
        previous_offers = sink->offers;
        previous_blocks = sink->events.blocks;
        result = pm_pump(session, clock, 2000);
        if (sink->offers - previous_offers > 1 ||
            sink->events.blocks - previous_blocks > 1) return FALSE;
        if (result != PMEDIA_OK ||
            (expected == PMEDIA_OK && sink->events.blocks >= blocks)) break;
    }
    if (result == expected && sink->events.blocks == blocks && !sink->events.errors) return TRUE;
    _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
              "audio clock=%I64d rc=%d expected=%d blocks=%d expected=%d errors=%d",
              clock, result, expected, sink->events.blocks, blocks, sink->events.errors);
    g_media_compressed_detail[sizeof(g_media_compressed_detail) - 1] = '\0';
    g_media_compressed_error = g_media_compressed_detail;
    return FALSE;
}

BOOL test1353_media_audio_clock_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = { NULL, L"aac-lc.aac", L"mp3-mono.mp3", NULL };
    static const WCHAR *rejected[] = {
        L"baseline-aac.mp4", L"mjpeg-mp3.avi", L"amr-nb.amr", L"ima-mono.wav", L"aac-main.aac"
    };
    media_fixture_source input;
    media_audio_clock_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_session session;
    unsigned char *data;
    unsigned char *reference;
    pm_position maximum;
    pm_position deadline;
    int bytes;
    int test;
    int iteration;
    int pass;
    int i;
    int blocks;
    int samples;
    int offers;
    int result;
    char phase[160];

    session = NULL;
    data = NULL;
    reference = (unsigned char *)malloc(122880);
    if (reference == NULL) return FALSE;
    maximum = (((pm_position)0x7fffffff) << 32) | (pm_position)0xffffffffUL;
    for (test = 0; test < 4; test++) {
        if (names[test] != NULL) data = media_compressed_load(names[test], &bytes);
        else {
            bytes = 44 + 5000 * (test == 0 ? 4 : 1);
            data = (unsigned char *)malloc((size_t)bytes);
            if (data != NULL) {
                memcpy(data, g_media_fixture_wav, 44);
                media_ima_put32(data + 4, bytes - 8);
                media_ima_put16(data + 22, test == 0 ? 2 : 1);
                media_ima_put32(data + 24, test == 0 ? 44100 : 8000);
                media_ima_put32(data + 28, test == 0 ? 176400 : 8000);
                media_ima_put16(data + 32, test == 0 ? 4 : 1);
                media_ima_put16(data + 34, test == 0 ? 16 : 8);
                media_ima_put32(data + 40, bytes - 44);
                for (i = 44; i < bytes; i++) data[i] = (unsigned char)(i * 37 + i / 7);
            }
        }
        g_media_compressed_error = "audio clock fixture load";
        if (data == NULL) goto fail;
        media_contract_init(&input, &sink.events, &source, &output, &options);
        memset(&sink, 0, sizeof(sink));
        sink.reference = reference;
        sink.rate = test == 1 ? 48000 : (test == 3 ? 8000 : 44100);
        sink.channels = test == 0 ? 2 : 1;
        input.data = data;
        input.bytes = bytes;
        input.read_chunk = 7;
        output.context = &sink;
        output.audio = media_audio_clock_output;
        _snprintf(phase, sizeof(phase), "audio case=%d decode-only PCM reference", test);
        g_media_compressed_error = "audio decode-only reference";
        if (progress != NULL) progress(phase);
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
        result = PMEDIA_OK;
        for (i = 0; i < 512 && result == PMEDIA_OK; i++) result = pm_pump(session, -1, 2000);
        if (result != PMEDIA_EOF || sink.events.errors || sink.events.error_callbacks ||
            sink.events.samples != (test == 1 ? 30720 : (test == 2 ? 26460 : 5000)) ||
            pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        blocks = sink.events.blocks;
        samples = sink.events.samples;
        sink.reference_blocks = blocks;
        sink.reference_bytes = sink.offset;
        sink.compare = 1;
        sink.scheduled = 1;
        options.flags = PMEDIA_OPEN_SCHEDULE_AUDIO;
        for (iteration = 0; iteration < 2; iteration++) {
            input.position = 0;
            input.read_mode = 0;
            source.seek = iteration ? media_fixture_seek : NULL;
            source.tell = iteration ? media_fixture_tell : NULL;
            memset(&sink.events, 0, sizeof(sink.events));
            sink.offset = 0;
            sink.response = 0;
            _snprintf(phase, sizeof(phase), "audio case=%d seekable=%d exact deadlines, full PCM and rewind", test, iteration);
            if (progress != NULL) progress(phase);
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
            /* After open every replay must consume the DLL-owned cache. */
            input.read_mode = 2;
            for (pass = 0; pass < 2; pass++) {
                if (pass && pm_seek(session, 0) != PMEDIA_OK) goto fail;
                memset(&sink.events, 0, sizeof(sink.events));
                sink.offset = 0;
                if (pm_pump(session, 0, -1) != PMEDIA_ERROR_ARGUMENT) goto fail;
                if (!media_audio_clock_expect(session, &sink, -1, 0, PMEDIA_ERROR_ARGUMENT) ||
                    !media_audio_clock_expect(session, &sink, 1000000, 1, PMEDIA_OK)) goto fail;
                for (i = 1; i < blocks; i++) {
                    deadline = 1000000 + (pm_position)sink.events.samples * 1000000 / sink.rate;
                    if (!media_audio_clock_expect(session, &sink, deadline - 1, i, PMEDIA_WOULD_BLOCK) ||
                        !media_audio_clock_expect(session, &sink, deadline - 1, i, PMEDIA_WOULD_BLOCK) ||
                        !media_audio_clock_expect(session, &sink, 999999, i, PMEDIA_ERROR_ARGUMENT) ||
                        pm_seek(session, 1) != PMEDIA_ERROR_NOT_SEEKABLE ||
                        !media_audio_clock_expect(session, &sink, deadline, i + 1, PMEDIA_OK)) goto fail;
                }
                result = PMEDIA_OK;
                for (i = 0; i < 128 && result == PMEDIA_OK; i++) result = pm_pump(session, maximum, 2000);
                if (result != PMEDIA_EOF || pm_pump(session, maximum, 0) != PMEDIA_EOF ||
                    sink.events.eof_events != 1 || sink.events.samples != samples ||
                    sink.offset != sink.reference_bytes || sink.events.error_callbacks) goto fail;
            }
            if (progress != NULL) progress("audio pause, identical backpressure retry, STOP consumes, cached rewind");
            if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
            memset(&sink.events, 0, sizeof(sink.events));
            sink.offset = 0;
            sink.response = PMEDIA_WOULD_BLOCK;
            if (!media_audio_clock_expect(session, &sink, 0, 0, PMEDIA_WOULD_BLOCK)) goto fail;
            offers = sink.offers;
            if (!media_audio_clock_expect(session, &sink, 0, 0, PMEDIA_WOULD_BLOCK) || sink.offers != offers + 1 ||
                pm_pause(session) != PMEDIA_OK || pm_pump(session, -1, 0) != PMEDIA_OK ||
                sink.offers != offers + 1 || pm_seek(session, 0) != PMEDIA_OK ||
                pm_pump(session, 0, 0) != PMEDIA_OK || sink.offers != offers + 1 ||
                pm_resume(session) != PMEDIA_OK) goto fail;
            sink.response = PMEDIA_CALLBACK_STOP;
            if (!media_audio_clock_expect(session, &sink, 9000000, 1, PMEDIA_OK) ||
                pm_pump(session, maximum, 0) != PMEDIA_OK || sink.events.blocks != 1 ||
                pm_resume(session) != PMEDIA_OK) goto fail;
            sink.response = PMEDIA_OK;
            deadline = (pm_position)sink.events.samples * 1000000 / sink.rate;
            if (!media_audio_clock_expect(session, &sink, 19000000, 1, PMEDIA_WOULD_BLOCK) ||
                pm_resume(session) != PMEDIA_OK ||
                !media_audio_clock_expect(session, &sink, 19000000 + deadline - 1, 1, PMEDIA_WOULD_BLOCK) ||
                !media_audio_clock_expect(session, &sink, 19000000 + deadline, 2, PMEDIA_OK)) goto fail;
            if (progress != NULL) progress("audio retained nonzero block pause and identical backpressure");
            if (!media_audio_clock_expect(session, &sink, 19000000 + deadline, 2, PMEDIA_WOULD_BLOCK) ||
                pm_pause(session) != PMEDIA_OK) goto fail;
            offers = sink.offers;
            if (pm_pump(session, maximum, -1) != PMEDIA_ERROR_ARGUMENT ||
                pm_pump(session, maximum, 0) != PMEDIA_OK || sink.offers != offers ||
                pm_resume(session) != PMEDIA_OK ||
                !media_audio_clock_expect(session, &sink, 29000000 + deadline, 2, PMEDIA_WOULD_BLOCK)) goto fail;
            deadline = 29000000 + (pm_position)sink.events.samples * 1000000 / sink.rate;
            sink.response = PMEDIA_WOULD_BLOCK;
            if (!media_audio_clock_expect(session, &sink, deadline - 1, 2, PMEDIA_WOULD_BLOCK) ||
                sink.offers != offers ||
                !media_audio_clock_expect(session, &sink, deadline, 2, PMEDIA_WOULD_BLOCK) ||
                !media_audio_clock_expect(session, &sink, deadline, 2, PMEDIA_WOULD_BLOCK) ||
                sink.offers != offers + 2) goto fail;
            sink.response = PMEDIA_OK;
            if (!media_audio_clock_expect(session, &sink, deadline, 3, PMEDIA_OK)) goto fail;
            /* Pending second/third block is discarded on zero rewind; near
             * INT64_MAX clocks must use differences, never deadline addition. */
            if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
            memset(&sink.events, 0, sizeof(sink.events));
            sink.offset = 0;
            if (!media_audio_clock_expect(session, &sink, maximum - 1000000, 1, PMEDIA_OK)) goto fail;
            for (i = 1; i < blocks; i++)
                if (!media_audio_clock_expect(session, &sink, maximum, i + 1, PMEDIA_OK)) goto fail;
            if (sink.offset != sink.reference_bytes || pm_seek(session, 0) != PMEDIA_OK) goto fail;
            memset(&sink.events, 0, sizeof(sink.events));
            sink.offset = 0;
            sink.response = -1;
            if (!media_audio_clock_expect(session, &sink, 0, 0, PMEDIA_ERROR_CALLBACK) ||
                sink.events.error_callbacks != 1 || sink.events.error_events != 1 ||
                sink.events.last_error != PMEDIA_ERROR_CALLBACK ||
                pm_pump(session, 0, 0) != PMEDIA_ERROR_STATE || pm_pause(session) != PMEDIA_ERROR_STATE ||
                pm_resume(session) != PMEDIA_ERROR_STATE || pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
                pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK ||
                pm_close(session) != PMEDIA_OK || sink.events.error_callbacks != 1 ||
                sink.events.stopped_events != 1) goto fail;
            session = NULL;
        }
        free(data);
        data = NULL;
    }
    if (progress != NULL) progress("audio option/source guards and unsupported stream boundary");
    media_contract_init(&input, &sink.events, &source, &output, &options);
    options.flags = PMEDIA_OPEN_SCHEDULE_AUDIO;
    output.audio = NULL;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_ARGUMENT || input.position) goto fail;
    output.audio = media_audio_clock_output;
    options.flags = PMEDIA_OPEN_SCHEDULE_AUDIO | PMEDIA_OPEN_SCHEDULE_VIDEO;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_ARGUMENT || input.position) goto fail;
    options.flags = PMEDIA_OPEN_SCHEDULE_AUDIO;
    for (i = 0; i < 3; i++) {
        options.backend = i;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_ARGUMENT || input.position) goto fail;
    }
    options.backend = PMEDIA_BACKEND_SOFT;
    input.read_mode = 1;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_WOULD_BLOCK || session != NULL) goto fail;
    input.read_mode = 2;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_IO || session != NULL) goto fail;
    for (test = 0; test < 5; test++) {
        data = media_compressed_load(rejected[test], &bytes);
        if (data == NULL) goto fail;
        input.data = data;
        input.bytes = bytes;
        input.position = 0;
        input.read_mode = 0;
        memset(&sink.events, 0, sizeof(sink.events));
        if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_UNSUPPORTED || session != NULL ||
            sink.events.blocks || sink.events.error_callbacks != 1 || sink.events.error_events != 1) goto fail;
        free(data);
        data = NULL;
    }
    free(reference);
    if (progress != NULL) progress("pure-audio sample-clock PCM contract passed");
    return TRUE;
fail:
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    free(reference);
    return FALSE;
}

typedef struct media_audio_change_sink {
    media_fixture_output events;
    unsigned char *reference;
    int capture;
    int scheduled;
    int first;
    int second;
    int third;
    int reference_offset;
    int nonzero_samples;
    int distinct_samples;
} media_audio_change_sink;

static const int g_media_audio_change_rates[] = { 48000, 44100, 48000 };
static const int g_media_audio_change_channels[] = { 1, 1, 2 };
static const int g_media_audio_change_blocks[] = { 30, 27, 30 };

static int media_audio_change_output(void *context, const pm_audio_block *block)
{
    media_audio_change_sink *sink;
    int index;
    int format;
    int first_blocks;
    int i;
    sink = (media_audio_change_sink *)context;
    index = sink->events.blocks;
    first_blocks = g_media_audio_change_blocks[sink->first];
    format = sink->first;
    if (index >= first_blocks) {
        if (sink->scheduled && sink->second != sink->first) goto invalid;
        format = sink->second;
        if (format < 0) goto invalid;
        if (index >= first_blocks + g_media_audio_change_blocks[format]) format = sink->third;
        if (format < 0) goto invalid;
    }
    if (block == NULL || block->size != sizeof(*block) || block->data == NULL ||
        block->samples != 1024 || block->sample_rate != g_media_audio_change_rates[format] ||
        block->channels != g_media_audio_change_channels[format] ||
        block->bytes != 2048 * block->channels ||
        block->duration_us != (pm_position)1024 * 1000000 / block->sample_rate ||
        (sink->scheduled && block->pts_us !=
         (pm_position)sink->events.samples * 1000000 / g_media_audio_change_rates[sink->first])) goto invalid;
    if (index < first_blocks) {
        if (sink->reference_offset + block->bytes > first_blocks * 2048 * block->channels) goto invalid;
        if (sink->capture) memcpy(sink->reference + sink->reference_offset, block->data, (size_t)block->bytes);
        else if (memcmp(sink->reference + sink->reference_offset, block->data, (size_t)block->bytes)) goto invalid;
        sink->reference_offset += block->bytes;
    }
    for (i = 0; i < block->samples; i++) {
        int offset;
        offset = i * block->channels * 2;
        if (block->data[offset] || block->data[offset + 1]) sink->nonzero_samples++;
        if (block->channels == 2 &&
            (block->data[offset] != block->data[offset + 2] ||
             block->data[offset + 1] != block->data[offset + 3])) sink->distinct_samples++;
    }
    sink->events.blocks++;
    sink->events.samples += block->samples;
    return PMEDIA_OK;
invalid:
    sink->events.errors++;
    return PMEDIA_ERROR_CALLBACK;
}

static int media_audio_change_pump(pm_session session, media_audio_change_sink *sink,
                                   pm_position clock, int target)
{
    int i;
    int result;
    for (i = 0; i < 1024; i++) {
        result = pm_pump(session, clock, 2000);
        if (result != PMEDIA_OK || (target > 0 && sink->events.blocks >= target)) return result;
    }
    return PMEDIA_ERROR_STATE;
}

static void media_audio_change_reset(media_audio_change_sink *sink)
{
    memset(&sink->events, 0, sizeof(sink->events));
    sink->reference_offset = 0;
    sink->nonzero_samples = 0;
    sink->distinct_samples = 0;
}

BOOL test1354_media_audio_change_contract(void (*progress)(const char *))
{
    static const WCHAR *controls[] = { L"aac-lc.aac", L"aac-lc-44100.aac", L"aac-lc-stereo.aac" };
    static const WCHAR *names[] = {
        L"aac-clock-repeat.aac", L"aac-clock-rate-down.aac", L"aac-clock-rate-up.aac",
        L"aac-clock-stereo.aac", L"aac-clock-mono.aac", L"aac-clock-rate-return.aac"
    };
    static const int segments[6][3] = { {0,0,-1}, {0,1,-1}, {1,0,-1}, {0,2,-1}, {2,0,-1}, {0,1,0} };
    media_fixture_source input;
    media_audio_change_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_stream_info info;
    pm_session session;
    unsigned char *data;
    unsigned char *reference[3];
    pm_position maximum;
    int bytes;
    int test;
    int iteration;
    int pass;
    int i;
    int blocks;
    int result;
    char phase[192];

    session = NULL;
    data = NULL;
    memset(reference, 0, sizeof(reference));
    maximum = (((pm_position)0x7fffffff) << 32) | (pm_position)0xffffffffUL;
    for (test = 0; test < 3; test++) {
        _snprintf(phase, sizeof(phase), "audio change standalone PCM reference=%d", test);
        g_media_compressed_error = "audio change standalone reference";
        if (progress != NULL) progress(phase);
        reference[test] = (unsigned char *)malloc((size_t)(g_media_audio_change_blocks[test] *
                          g_media_audio_change_channels[test] * 2048));
        data = media_compressed_load(controls[test], &bytes);
        if (reference[test] == NULL || data == NULL) goto fail;
        media_contract_init(&input, &sink.events, &source, &output, &options);
        memset(&sink, 0, sizeof(sink));
        sink.reference = reference[test];
        sink.capture = 1;
        sink.first = test;
        sink.second = -1;
        sink.third = -1;
        input.data = data;
        input.bytes = bytes;
        input.read_chunk = 7;
        output.audio = media_audio_change_output;
        output.error = media_compressed_error;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
        result = media_audio_change_pump(session, &sink, -1, 0);
        if (result != PMEDIA_EOF || sink.events.errors || sink.events.error_callbacks ||
            sink.events.blocks != g_media_audio_change_blocks[test] || sink.events.eof_events != 1 ||
            sink.nonzero_samples < 20000 || (test == 2 && sink.distinct_samples < 20000) ||
            pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        free(data);
        data = NULL;
    }
    for (test = 0; test < 6; test++) {
        data = media_compressed_load(names[test], &bytes);
        if (data == NULL) goto fail;
        media_contract_init(&input, &sink.events, &source, &output, &options);
        memset(&sink, 0, sizeof(sink));
        sink.first = segments[test][0];
        sink.second = segments[test][1];
        sink.third = segments[test][2];
        sink.reference = reference[sink.first];
        input.data = data;
        input.bytes = bytes;
        input.read_chunk = 7;
        output.audio = media_audio_change_output;
        output.error = media_compressed_error;
        blocks = g_media_audio_change_blocks[sink.first] + g_media_audio_change_blocks[sink.second];
        if (sink.third >= 0) blocks += g_media_audio_change_blocks[sink.third];
        for (iteration = 0; iteration < 2; iteration++) {
            input.position = 0;
            input.read_mode = 0;
            source.seek = iteration ? media_fixture_seek : NULL;
            source.tell = iteration ? media_fixture_tell : NULL;
            options.flags = 0;
            sink.scheduled = 0;
            media_audio_change_reset(&sink);
            _snprintf(phase, sizeof(phase), "audio change case=%d seekable=%d decode-only keeps all %d blocks", test, iteration, blocks);
            g_media_compressed_error = "audio format change decode-only control";
            if (progress != NULL) progress(phase);
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
            input.read_mode = 2;
            for (pass = 0; pass < 2; pass++) {
                if (pass) {
                    if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
                    media_audio_change_reset(&sink);
                }
                result = media_audio_change_pump(session, &sink, -1, 0);
                if (result != PMEDIA_EOF || sink.events.blocks != blocks ||
                    sink.events.samples != blocks * 1024 || sink.events.errors ||
                    sink.events.error_callbacks || sink.events.eof_events != 1) goto fail;
            }
            if (pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
            input.position = 0;
            input.read_mode = 0;
            options.flags = PMEDIA_OPEN_SCHEDULE_AUDIO;
            sink.scheduled = 1;
            media_audio_change_reset(&sink);
            _snprintf(phase, sizeof(phase), "audio change case=%d seekable=%d scheduled boundary, prefix PCM and terminal state", test, iteration);
            g_media_compressed_error = "scheduled audio format boundary";
            if (progress != NULL) progress(phase);
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
            input.read_mode = 2;
            if (media_audio_change_pump(session, &sink, 0, 1) != PMEDIA_OK || sink.events.blocks != 1 ||
                media_audio_change_pump(session, &sink, 0, 0) != PMEDIA_WOULD_BLOCK || sink.events.blocks != 1 ||
                pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK ||
                pm_pump(session, -1, 0) != PMEDIA_OK || sink.events.blocks != 1 ||
                pm_resume(session) != PMEDIA_OK) goto fail;
            media_audio_change_reset(&sink);
            if (media_audio_change_pump(session, &sink, 0, 1) != PMEDIA_OK) goto fail;
            result = media_audio_change_pump(session, &sink, maximum, 0);
            _snprintf(phase, sizeof(phase), "audio change observed case=%d rc=%d blocks=%d samples=%d errors=%d error_callbacks=%d",
                      test, result, sink.events.blocks, sink.events.samples, sink.events.errors, sink.events.error_callbacks);
            if (progress != NULL) progress(phase);
            if (test == 0) {
                if (result != PMEDIA_EOF || sink.events.blocks != blocks || sink.events.errors ||
                    sink.events.error_callbacks || sink.events.eof_events != 1 || pm_seek(session, 0) != PMEDIA_OK) goto fail;
                media_audio_change_reset(&sink);
                if (media_audio_change_pump(session, &sink, 0, 1) != PMEDIA_OK ||
                    media_audio_change_pump(session, &sink, maximum, 0) != PMEDIA_EOF ||
                    sink.events.blocks != blocks || sink.events.eof_events != 1 || sink.events.errors) goto fail;
            } else {
                if (result != PMEDIA_ERROR_FORMAT || sink.events.blocks != g_media_audio_change_blocks[sink.first] ||
                    sink.events.samples != g_media_audio_change_blocks[sink.first] * 1024 ||
                    sink.events.errors || sink.events.eof_events || sink.events.error_callbacks != 1 ||
                    sink.events.error_events != 1 || sink.events.last_error != PMEDIA_ERROR_FORMAT ||
                    strcmp(pm_last_error(session), "scheduled audio sample format changed") != 0 ||
                    pm_pump(session, maximum, 0) != PMEDIA_ERROR_STATE ||
                    pm_pause(session) != PMEDIA_ERROR_STATE || pm_resume(session) != PMEDIA_ERROR_STATE ||
                    pm_seek(session, 0) != PMEDIA_ERROR_STATE || sink.events.error_callbacks != 1) goto fail;
            }
            if (pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK ||
                sink.events.stopped_events != 1) goto fail;
            memset(&info, 0, sizeof(info));
            info.size = sizeof(info);
            if (pm_get_stream_info(session, &info) != PMEDIA_OK || !info.has_audio || info.has_video ||
                pm_get_backend(session) != PMEDIA_BACKEND_SOFT || pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
        free(data);
        data = NULL;
    }
    for (i = 0; i < 3; i++) free(reference[i]);
    if (progress != NULL) progress("scheduled audio format-change boundary passed; decode-only unchanged");
    return TRUE;
fail:
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    for (i = 0; i < 3; i++) if (reference[i] != NULL) free(reference[i]);
    return FALSE;
}

/* Consumer-only reference capture. The DLL owns scheduling; these fixtures
 * compare every visible video byte and every PCM byte with decode-only. */
typedef struct media_av_reference {
    pm_video_frame video[9];
    unsigned long video_hash[9];
    pm_audio_block audio[64];
    unsigned char pcm[131072];
    int videos;
    int audios;
    int bytes;
} media_av_reference;

typedef struct media_av_sink {
    media_fixture_output events;
    media_av_reference *reference;
    int capture;
    int videos;
    int audios;
    int bytes;
    int offers;
    int audio_result;
    int video_result;
    int last_audio;
} media_av_sink;

static unsigned long media_av_video_hash(const pm_video_frame *frame)
{
    unsigned long hash;
    int plane;
    int x;
    int y;
    int width;
    int height;
    hash = 2166136261UL;
    for (plane = 0; plane < 3; plane++) {
        width = plane ? (frame->width + 1) / 2 : frame->width;
        height = plane ? (frame->height + 1) / 2 : frame->height;
        for (y = 0; y < height; y++)
            for (x = 0; x < width; x++)
                hash = (hash ^ frame->plane[plane][y * frame->stride[plane] + x]) * 16777619UL;
    }
    return hash;
}

static int media_av_video(void *opaque, const pm_video_frame *frame)
{
    media_av_sink *sink;
    media_av_reference *ref;
    pm_video_frame *expected;
    unsigned long hash;
    sink = (media_av_sink *)opaque;
    ref = sink->reference;
    sink->offers++;
    sink->last_audio = 0;
    if (frame == NULL || frame->size != sizeof(*frame) || frame->format != PMEDIA_PIXEL_I420 ||
        frame->width <= 0 || frame->height <= 0 || frame->width > 640 || frame->height > 480 ||
        frame->plane[0] == NULL || frame->plane[1] == NULL || frame->plane[2] == NULL ||
        frame->stride[0] < frame->width || frame->stride[1] < (frame->width + 1) / 2 ||
        frame->stride[2] < (frame->width + 1) / 2 ||
        sink->videos >= (int)(sizeof(ref->video) / sizeof(ref->video[0]))) goto invalid;
    hash = media_av_video_hash(frame);
    if (sink->capture) {
        ref->video[sink->videos] = *frame;
        ref->video_hash[sink->videos] = hash;
    } else {
        if (sink->videos >= ref->videos) goto invalid;
        expected = &ref->video[sink->videos];
        if (frame->width != expected->width || frame->height != expected->height ||
            frame->pts_us != expected->pts_us || frame->duration_us != expected->duration_us ||
            frame->flags != expected->flags || hash != ref->video_hash[sink->videos] ||
            (sink->audios < ref->audios && ref->audio[sink->audios].pts_us <= frame->pts_us)) goto invalid;
    }
    if (sink->video_result == PMEDIA_WOULD_BLOCK || sink->video_result < 0) return sink->video_result;
    sink->videos++;
    if (sink->capture) ref->videos = sink->videos;
    return sink->video_result;
invalid:
    sink->events.errors++;
    return -1;
}

static int media_av_audio(void *opaque, const pm_audio_block *block)
{
    media_av_sink *sink;
    media_av_reference *ref;
    pm_audio_block *expected;
    sink = (media_av_sink *)opaque;
    ref = sink->reference;
    sink->offers++;
    sink->last_audio = 1;
    if (block == NULL || block->size != sizeof(*block) || block->data == NULL ||
        block->sample_rate != 48000 || block->channels != 2 || block->samples != 1024 ||
        block->bytes != 4096 || sink->audios >= 64 || sink->bytes + block->bytes > sizeof(ref->pcm)) goto invalid;
    if (sink->capture) {
        ref->audio[sink->audios] = *block;
        memcpy(ref->pcm + sink->bytes, block->data, (size_t)block->bytes);
    } else {
        if (sink->audios >= ref->audios) goto invalid;
        expected = &ref->audio[sink->audios];
        if (block->pts_us != expected->pts_us || block->duration_us != expected->duration_us ||
            memcmp(ref->pcm + sink->bytes, block->data, (size_t)block->bytes) ||
            (sink->videos < ref->videos && ref->video[sink->videos].pts_us < block->pts_us)) goto invalid;
    }
    if (sink->audio_result == PMEDIA_WOULD_BLOCK || sink->audio_result < 0) return sink->audio_result;
    sink->audios++;
    sink->bytes += block->bytes;
    if (sink->capture) {
        ref->audios = sink->audios;
        ref->bytes = sink->bytes;
    }
    return sink->audio_result;
invalid:
    sink->events.errors++;
    return -1;
}

static int media_av_pump(pm_session session, media_av_sink *sink, pm_position clock)
{
    int result;
    int offers;
    int i;
    offers = sink->offers;
    for (i = 0; i < 2000; i++) {
        result = pm_pump(session, clock, 2000);
        if (sink->offers > offers + 1) return PMEDIA_ERROR_CALLBACK;
        if (result != PMEDIA_OK || sink->offers != offers) return result;
    }
    return PMEDIA_ERROR_LIMIT;
}

BOOL test1355_media_av_clock_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = { L"baseline-aac.mp4", L"mixed-main-aac.mp4" };
    static const WCHAR *rejects[] = { L"main-vga.mp4", L"mjpeg-mp3.avi", L"aac-lc.aac" };
    media_fixture_source input;
    media_av_sink sink;
    media_av_reference *ref;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_stream_info info;
    pm_session session;
    unsigned char *data;
    pm_position pts;
    pm_position previous;
    pm_position maximum;
    int test;
    int seekable;
    int bytes;
    int result;
    int offers;
    int i;
    char phase[160];

    ref = (media_av_reference *)calloc(1, sizeof(*ref));
    data = NULL;
    session = NULL;
    if (ref == NULL) return FALSE;
    maximum = (((pm_position)0x7fffffff) << 32) | (pm_position)0xffffffffUL;
    media_contract_init(&input, &sink.events, &source, &output, &options);
    memset(&sink, 0, sizeof(sink));
    sink.reference = ref;
    output.video = media_av_video;
    output.audio = media_av_audio;
    output.error = media_compressed_error;
    g_media_compressed_error = "mixed flags/callback/backend validation before source read";
    for (i = 3; i < 8; i++) {
        if (i == 4) continue;
        options.flags = i;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_ARGUMENT ||
            session != NULL || input.position || sink.offers) goto fail;
    }
    options.flags = 0x40;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_ARGUMENT ||
        session != NULL || input.position || sink.offers) goto fail;
    options.flags = PMEDIA_OPEN_SCHEDULE_AV;
    options.backend = PMEDIA_BACKEND_AUTO;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_ARGUMENT || input.position) goto fail;
    options.backend = PMEDIA_BACKEND_SOFT;
    output.video = NULL;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_ARGUMENT || input.position) goto fail;
    output.video = media_av_video;
    output.audio = NULL;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_ARGUMENT || input.position) goto fail;
    output.audio = media_av_audio;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_UNSUPPORTED || session != NULL) goto fail;
    for (test = 0; test < 3; test++) {
        data = media_compressed_load(rejects[test], &bytes);
        if (data == NULL) goto fail;
        input.data = data;
        input.bytes = bytes;
        input.position = 0;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_UNSUPPORTED || session != NULL || sink.offers) goto fail;
        free(data);
        data = NULL;
    }
    g_media_compressed_error = "mixed valid filler packet exceeds budget before output";
    data = media_compressed_load_bounded(L"mixed-packet-limit.mp4", &bytes, 524288);
    if (data == NULL) goto fail;
    input.data = data;
    input.bytes = bytes;
    input.position = 0;
    memset(&sink, 0, sizeof(sink));
    sink.reference = ref;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
        media_av_pump(session, &sink, 0) != PMEDIA_ERROR_LIMIT || sink.offers ||
        sink.events.error_callbacks != 1 || sink.events.error_events != 1 || sink.events.eof_events ||
        strcmp(pm_last_error(session), "mixed compressed packet exceeds 256 KiB") ||
        pm_pump(session, 0, 0) != PMEDIA_ERROR_STATE || pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
        pm_stop(session) != PMEDIA_OK || pm_close(session) != PMEDIA_OK) goto fail;
    session = NULL;
    free(data);
    data = NULL;
    for (test = 0; test < 2; test++) {
        data = media_compressed_load(names[test], &bytes);
        if (data == NULL) goto fail;
        input.data = data;
        input.bytes = bytes;
        input.read_chunk = 7;
        input.read_mode = input.position = 0;
        memset(ref, 0, sizeof(*ref));
        memset(&sink, 0, sizeof(sink));
        sink.reference = ref;
        sink.capture = 1;
        options.flags = 0;
        _snprintf(phase, sizeof(phase), "mixed case=%d full decode-only I420/PCM reference", test);
        g_media_compressed_error = "mixed decode-only reference";
        if (progress != NULL) progress(phase);
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
        result = PMEDIA_OK;
        for (i = 0; i < 3000 && result == PMEDIA_OK; i++) result = pm_pump(session, 0, 2000);
        if (result != PMEDIA_EOF || ref->videos != 3 || ref->audios != 29 ||
            ref->bytes != 118784 || sink.events.errors || sink.events.error_callbacks ||
            sink.events.eof_events != 1 || pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        for (i = 0; i < 3; i++)
            if (ref->video[i].pts_us != (pm_position)i * 200000) goto fail;
        for (i = 0; i < 29; i++)
            if (ref->audio[i].pts_us != ((pm_position)i * 1024 * 1000000 + 24000) / 48000) goto fail;
        for (seekable = 0; seekable < 2; seekable++) {
            _snprintf(phase, sizeof(phase), "mixed case=%d seekable=%d deadlines, merge, full bytes, tail EOF", test, seekable);
            if (progress != NULL) progress(phase);
            g_media_compressed_error = "mixed deadline/content contract";
            input.position = input.read_mode = 0;
            source.seek = seekable ? media_fixture_seek : NULL;
            source.tell = seekable ? media_fixture_tell : NULL;
            memset(&sink, 0, sizeof(sink));
            sink.reference = ref;
            options.flags = PMEDIA_OPEN_SCHEDULE_AV;
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK || input.position != bytes ||
                pm_pump(session, -1, 2000) != PMEDIA_ERROR_ARGUMENT ||
                pm_pump(session, 1000000, -1) != PMEDIA_ERROR_ARGUMENT) goto fail;
            input.read_mode = 2;
            previous = 0;
            for (i = 0; i < 32; i++) {
                pts = sink.audios < ref->audios && (sink.videos == ref->videos ||
                       ref->audio[sink.audios].pts_us <= ref->video[sink.videos].pts_us) ?
                       ref->audio[sink.audios].pts_us : ref->video[sink.videos].pts_us;
                offers = sink.offers;
                if (pts > previous && (media_av_pump(session, &sink, 1000000 + pts - 1) != PMEDIA_WOULD_BLOCK ||
                    sink.offers != offers)) goto fail;
                if (media_av_pump(session, &sink, 1000000 + pts) != PMEDIA_OK ||
                    sink.offers != offers + 1 || sink.events.errors ||
                    pm_seek(session, 1) != PMEDIA_ERROR_NOT_SEEKABLE ||
                    pm_resume(session) != PMEDIA_OK ||
                    pm_pump(session, 999999, 0) != PMEDIA_ERROR_ARGUMENT) goto fail;
                previous = pts;
            }
            if (sink.videos != 3 || sink.audios != 29 || sink.bytes != ref->bytes ||
                media_av_pump(session, &sink, maximum) != PMEDIA_EOF || sink.events.eof_events != 1 ||
                pm_pump(session, maximum, 0) != PMEDIA_EOF || sink.events.eof_events != 1) goto fail;
            g_media_compressed_error = "mixed cached rewind, both backpressure heads, STOP/pause and near-max clock";
            if (progress != NULL) progress(g_media_compressed_error);
            if (pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK ||
                pm_pump(session, -1, 0) != PMEDIA_OK || pm_resume(session) != PMEDIA_OK) goto fail;
            memset(&sink, 0, sizeof(sink));
            sink.reference = ref;
            sink.audio_result = PMEDIA_WOULD_BLOCK;
            if (media_av_pump(session, &sink, 0) != PMEDIA_WOULD_BLOCK || sink.offers != 1 || sink.audios || sink.videos ||
                media_av_pump(session, &sink, 0) != PMEDIA_WOULD_BLOCK || sink.offers != 2 || !sink.last_audio) goto fail;
            sink.audio_result = PMEDIA_CALLBACK_STOP;
            if (media_av_pump(session, &sink, 0) != PMEDIA_OK || sink.audios != 1 ||
                pm_pump(session, 9000000, 0) != PMEDIA_OK || sink.offers != 3 || pm_resume(session) != PMEDIA_OK) goto fail;
            sink.audio_result = PMEDIA_OK;
            sink.video_result = PMEDIA_WOULD_BLOCK;
            if (media_av_pump(session, &sink, 9000000) != PMEDIA_WOULD_BLOCK || sink.offers != 4 || sink.last_audio ||
                media_av_pump(session, &sink, 9000000) != PMEDIA_WOULD_BLOCK || sink.offers != 5 || sink.videos) goto fail;
            sink.video_result = PMEDIA_CALLBACK_STOP;
            if (media_av_pump(session, &sink, 9000000) != PMEDIA_OK || sink.videos != 1 ||
                pm_pump(session, 19000000, 0) != PMEDIA_OK || sink.offers != 6 || pm_resume(session) != PMEDIA_OK) goto fail;
            sink.video_result = PMEDIA_OK;
            if (media_av_pump(session, &sink, 19000000) != PMEDIA_WOULD_BLOCK ||
                media_av_pump(session, &sink, 19000000 + ref->audio[1].pts_us - 1) != PMEDIA_WOULD_BLOCK ||
                media_av_pump(session, &sink, 19000000 + ref->audio[1].pts_us) != PMEDIA_OK || sink.audios != 2) goto fail;
            if (pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK || pm_resume(session) != PMEDIA_OK) goto fail;
            memset(&sink, 0, sizeof(sink));
            sink.reference = ref;
            if (media_av_pump(session, &sink, maximum - 1000000) != PMEDIA_OK) goto fail;
            for (i = 1; i < 32; i++) if (media_av_pump(session, &sink, maximum) != PMEDIA_OK) goto fail;
            if (media_av_pump(session, &sink, maximum) != PMEDIA_EOF || sink.videos != 3 || sink.audios != 29 ||
                sink.events.errors || sink.events.error_callbacks || pm_seek(session, 0) != PMEDIA_OK) goto fail;
            memset(&sink, 0, sizeof(sink));
            sink.reference = ref;
            sink.audio_result = PMEDIA_WOULD_BLOCK;
            if (media_av_pump(session, &sink, 0) != PMEDIA_WOULD_BLOCK ||
                pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK ||
                pm_pump(session, -1, 0) != PMEDIA_OK || sink.offers != 1 || pm_resume(session) != PMEDIA_OK) goto fail;
            memset(&sink, 0, sizeof(sink));
            sink.reference = ref;
            sink.video_result = PMEDIA_WOULD_BLOCK;
            if (media_av_pump(session, &sink, 0) != PMEDIA_OK ||
                media_av_pump(session, &sink, 0) != PMEDIA_WOULD_BLOCK || sink.videos || sink.audios != 1 ||
                pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK || sink.events.stopped_events != 1 ||
                pm_pump(session, maximum, 0) != PMEDIA_ERROR_STATE) goto fail;
            memset(&info, 0, sizeof(info));
            info.size = sizeof(info);
            if (pm_get_stream_info(session, &info) != PMEDIA_OK || !info.has_video || !info.has_audio ||
                pm_get_backend(session) != PMEDIA_BACKEND_SOFT || pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
            for (i = 0; i < 2; i++) {
                g_media_compressed_error = "mixed negative callback fatal once, no recovery until close";
                input.read_mode = input.position = 0;
                memset(&sink, 0, sizeof(sink));
                sink.reference = ref;
                if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
                input.read_mode = 2;
                if (i) {
                    if (media_av_pump(session, &sink, 0) != PMEDIA_OK) goto fail;
                    sink.video_result = -1;
                } else sink.audio_result = -1;
                if (media_av_pump(session, &sink, 0) != PMEDIA_ERROR_CALLBACK || sink.events.errors ||
                    sink.events.error_callbacks != 1 || sink.events.error_events != 1 || sink.events.eof_events ||
                    pm_pump(session, maximum, 0) != PMEDIA_ERROR_STATE || pm_pause(session) != PMEDIA_ERROR_STATE ||
                    pm_resume(session) != PMEDIA_ERROR_STATE || pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
                    sink.events.error_callbacks != 1 || pm_stop(session) != PMEDIA_OK || pm_close(session) != PMEDIA_OK) goto fail;
                session = NULL;
            }
        }
        free(data);
        data = NULL;
    }
    free(ref);
    if (progress != NULL) progress("mixed common-PTS schedule and decoder/PCM fidelity passed");
    return TRUE;
fail:
    _snprintf(phase, sizeof(phase), "mixed failure rc/state videos=%d audio=%d offers=%d errors=%d callbacks=%d: %s",
              sink.videos, sink.audios, sink.offers, sink.events.errors, sink.events.error_callbacks,
              session == NULL ? "no session" : pm_last_error(session));
    if (progress != NULL) progress(phase);
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    free(ref);
    return FALSE;
}

BOOL test1356_media_av_timeline_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = { L"baseline-aac.mp4", L"mixed-clock-video-late.mp4",
        L"mixed-clock-audio-late.mp4", L"mixed-clock-shifted.mp4" };
    static const int video_start[] = { 0, 400000, 0, 600000 };
    static const int audio_start[] = { 0, 0, 400000, 600000 };
    media_fixture_source input;
    media_av_sink sink;
    media_av_reference *reference;
    media_av_reference *control;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_session session;
    unsigned char *data;
    pm_position origin;
    pm_position pts;
    pm_position previous;
    pm_position base;
    pm_position maximum;
    int bytes;
    int test;
    int seekable;
    int pass;
    int i;
    int result;
    int offers;
    int first_audio;
    int paused;
    int audio_tail;
    int video_tail;
    char phase[192];

    reference = (media_av_reference *)calloc(1, sizeof(*reference));
    control = (media_av_reference *)calloc(1, sizeof(*control));
    session = NULL;
    data = NULL;
    memset(&sink, 0, sizeof(sink));
    if (reference == NULL || control == NULL) goto fail;
    maximum = (((pm_position)0x7fffffff) << 32) | (pm_position)0xffffffffUL;
    media_contract_init(&input, &sink.events, &source, &output, &options);
    output.video = media_av_video;
    output.audio = media_av_audio;
    output.error = media_compressed_error;
    for (test = 0; test < 4; test++) {
        _snprintf(phase, sizeof(phase), "mixed timeline case=%d decode-only source PTS, priming and full bytes", test);
        g_media_compressed_error = "mixed timeline default source/PCM reference";
        if (progress != NULL) progress(phase);
        data = media_compressed_load(names[test], &bytes);
        if (data == NULL) goto fail;
        input.data = data;
        input.bytes = bytes;
        input.position = input.read_mode = 0;
        input.read_chunk = 7;
        source.seek = media_fixture_seek;
        source.tell = media_fixture_tell;
        options.flags = 0;
        memset(&sink, 0, sizeof(sink));
        memset(reference, 0, sizeof(*reference));
        sink.reference = test ? reference : control;
        sink.capture = 1;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
        input.read_mode = 2;
        result = PMEDIA_OK;
        for (i = 0; i < 3000 && result == PMEDIA_OK; i++) result = pm_pump(session, 0, 2000);
        if (result != PMEDIA_EOF || sink.videos != 3 || sink.audios != 29 ||
            sink.bytes != 118784 || sink.events.errors || sink.events.error_callbacks ||
            sink.events.eof_events != 1 || pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        if (!test) {
            free(data);
            data = NULL;
            continue;
        }
        _snprintf(phase, sizeof(phase), "mixed timeline observed source case=%d video=%d..%d audio=%d..%d samples=%d",
                  test, (int)reference->video[0].pts_us, (int)reference->video[2].pts_us,
                  (int)reference->audio[0].pts_us, (int)reference->audio[28].pts_us, sink.audios * 1024);
        if (progress != NULL) progress(phase);
        if (memcmp(reference->pcm, control->pcm, (size_t)control->bytes)) goto fail;
        for (i = 0; i < 3; i++) {
            if (reference->video[i].pts_us != video_start[test] + (pm_position)i * 200000 ||
                reference->video[i].duration_us != control->video[i].duration_us ||
                reference->video[i].flags != control->video[i].flags ||
                reference->video_hash[i] != control->video_hash[i] ||
                reference->video[i].width != 320 || reference->video[i].height != 240) goto fail;
        }
        for (i = 0; i < 29; i++) {
            if (reference->audio[i].pts_us != audio_start[test] +
                ((pm_position)i * 1024 * 1000000 + 24000) / 48000 ||
                reference->audio[i].duration_us != control->audio[i].duration_us) goto fail;
        }
        origin = video_start[test] < audio_start[test] ? video_start[test] : audio_start[test];
        first_audio = audio_start[test] <= video_start[test];
        for (seekable = 0; seekable < 2; seekable++) {
            _snprintf(phase, sizeof(phase), "mixed timeline case=%d seekable=%d pending-head rewind then both EOF directions", test, seekable);
            g_media_compressed_error = "mixed timeline source-clock/pending rewind";
            if (progress != NULL) progress(phase);
            input.position = input.read_mode = 0;
            source.seek = seekable ? media_fixture_seek : NULL;
            source.tell = seekable ? media_fixture_tell : NULL;
            options.flags = PMEDIA_OPEN_SCHEDULE_AV;
            memset(&sink, 0, sizeof(sink));
            sink.reference = reference;
            if (first_audio) sink.audio_result = PMEDIA_WOULD_BLOCK;
            else sink.video_result = PMEDIA_WOULD_BLOCK;
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK || input.position != bytes) goto fail;
            input.read_mode = 2;
            if (media_av_pump(session, &sink, 7000000) != PMEDIA_WOULD_BLOCK ||
                sink.offers != 1 || sink.audios || sink.videos || sink.last_audio != first_audio ||
                pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK ||
                pm_pump(session, -1, 0) != PMEDIA_OK || sink.offers != 1 || pm_resume(session) != PMEDIA_OK) goto fail;
            for (pass = 0; pass < 2; pass++) {
                if (pass && (pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK ||
                    pm_pump(session, -1, 0) != PMEDIA_OK || pm_resume(session) != PMEDIA_OK)) goto fail;
                memset(&sink, 0, sizeof(sink));
                sink.reference = reference;
                base = pass ? maximum - 2000000 : 5000000;
                previous = origin;
                paused = audio_tail = video_tail = 0;
                g_media_compressed_error = "mixed timeline deadlines/content/pause/tail";
                for (i = 0; i < 32; i++) {
                    pts = sink.audios < reference->audios && (sink.videos == reference->videos ||
                          reference->audio[sink.audios].pts_us <= reference->video[sink.videos].pts_us) ?
                          reference->audio[sink.audios].pts_us : reference->video[sink.videos].pts_us;
                    offers = sink.offers;
                    if (!pass && !paused && i > 0 && pts > previous) {
                        if (pm_pause(session) != PMEDIA_OK || pm_pump(session, maximum, 0) != PMEDIA_OK ||
                            sink.offers != offers || pm_resume(session) != PMEDIA_OK) goto fail;
                        base += 9000000;
                        if (media_av_pump(session, &sink, base + previous - origin) != PMEDIA_WOULD_BLOCK ||
                            sink.offers != offers) goto fail;
                        paused = 1;
                    }
                    if (pts > previous && (media_av_pump(session, &sink, base + pts - origin - 1) != PMEDIA_WOULD_BLOCK ||
                        sink.offers != offers)) goto fail;
                    if (media_av_pump(session, &sink, base + pts - origin) != PMEDIA_OK ||
                        sink.offers != offers + 1 || sink.events.errors || sink.events.eof_events ||
                        (!i && sink.last_audio != first_audio) || pm_seek(session, 1) != PMEDIA_ERROR_NOT_SEEKABLE ||
                        pm_resume(session) != PMEDIA_OK) goto fail;
                    if (sink.audios == 29 && sink.videos < 3) video_tail = 1;
                    if (sink.videos == 3 && sink.audios < 29) audio_tail = 1;
                    previous = pts;
                }
                if (sink.audios != 29 || sink.videos != 3 || sink.bytes != reference->bytes ||
                    video_tail != (test == 1) || audio_tail != (test != 1) ||
                    sink.last_audio != (test != 1) || media_av_pump(session, &sink, maximum) != PMEDIA_EOF ||
                    sink.events.eof_events != 1 || sink.events.errors || sink.events.error_callbacks ||
                    pm_pump(session, maximum, 0) != PMEDIA_EOF || sink.events.eof_events != 1) goto fail;
                _snprintf(phase, sizeof(phase), "mixed timeline case=%d seekable=%d pass=%d 3/29 bytes identical; first=%s tail=%s EOF once",
                          test, seekable, pass, first_audio ? "audio" : "video", video_tail ? "video" : "audio");
                if (progress != NULL) progress(phase);
            }
            if (pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK || sink.events.stopped_events != 1 ||
                pm_pump(session, maximum, 0) != PMEDIA_ERROR_STATE || pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
        free(data);
        data = NULL;
    }
    free(control);
    free(reference);
    if (progress != NULL) progress("mixed relative/common source origins and both EOF tails passed");
    return TRUE;
fail:
    _snprintf(phase, sizeof(phase), "mixed timeline failure: video=%d audio=%d offers=%d errors=%d callbacks=%d: %s",
              sink.videos, sink.audios, sink.offers, sink.events.errors, sink.events.error_callbacks,
              session == NULL ? "no session" : pm_last_error(session));
    phase[sizeof(phase) - 1] = '\0';
    if (progress != NULL) progress(phase);
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    if (control != NULL) free(control);
    if (reference != NULL) free(reference);
    return FALSE;
}

BOOL test1357_media_av_pts_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = { L"baseline-aac.mp4", L"mixed-pts-negative.mp4",
        L"mixed-pts-backward.mp4", L"mixed-pts-gap.mp4", L"mixed-pts-duplicate.mp4",
        L"mixed-pts-fallback.mp4" };
    static const int expected_pts[6][3] = { { 0, 200000, 400000 }, { -100000, 100000, 300000 },
        { 400000, 200000, 400000 }, { 0, 600000, 800000 }, { 200000, 200000, 400000 },
        { 0, 200000, 400000 } };
    media_fixture_source input;
    media_av_sink sink;
    media_av_reference *reference;
    media_av_reference *control;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_session session;
    unsigned char *data;
    pm_position maximum;
    pm_position pts;
    pm_position previous;
    pm_position base;
    int bytes;
    int test;
    int seekable;
    int pass;
    int i;
    int result;
    int offers;
    char phase[192];

    reference = (media_av_reference *)calloc(1, sizeof(*reference));
    control = (media_av_reference *)calloc(1, sizeof(*control));
    session = NULL;
    data = NULL;
    memset(&sink, 0, sizeof(sink));
    if (reference == NULL || control == NULL) goto fail;
    maximum = (((pm_position)0x7fffffff) << 32) | (pm_position)0xffffffffUL;
    media_contract_init(&input, &sink.events, &source, &output, &options);
    output.video = media_av_video;
    output.audio = media_av_audio;
    output.error = media_compressed_error;
    for (test = 0; test < 6; test++) {
        _snprintf(phase, sizeof(phase), "mixed PTS case=%d decode-only best-effort/reference", test);
        g_media_compressed_error = "mixed PTS default reference";
        if (progress != NULL) progress(phase);
        data = media_compressed_load(names[test], &bytes);
        if (data == NULL) goto fail;
        input.data = data;
        input.bytes = bytes;
        input.position = input.read_mode = 0;
        input.read_chunk = 7;
        source.seek = media_fixture_seek;
        source.tell = media_fixture_tell;
        options.flags = 0;
        memset(&sink, 0, sizeof(sink));
        memset(reference, 0, sizeof(*reference));
        sink.reference = test ? reference : control;
        sink.capture = 1;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
        input.read_mode = 2;
        result = PMEDIA_OK;
        for (i = 0; i < 3000 && result == PMEDIA_OK; i++) result = pm_pump(session, 0, 2000);
        if (result != PMEDIA_EOF || sink.videos != 3 || sink.audios != 29 || sink.bytes != 118784 ||
            sink.events.errors || sink.events.error_callbacks || sink.events.eof_events != 1) goto fail;
        _snprintf(phase, sizeof(phase), "mixed PTS observed case=%d video=%d/%d/%d audio=%d..%d",
                  test, (int)sink.reference->video[0].pts_us, (int)sink.reference->video[1].pts_us,
                  (int)sink.reference->video[2].pts_us, (int)sink.reference->audio[0].pts_us,
                  (int)sink.reference->audio[28].pts_us);
        if (progress != NULL) progress(phase);
        if (pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        if (!test) {
            free(data);
            data = NULL;
            continue;
        }
        if (memcmp(reference->pcm, control->pcm, (size_t)control->bytes)) goto fail;
        for (i = 0; i < 3; i++) {
            if (reference->video[i].pts_us != expected_pts[test][i] ||
                reference->video[i].duration_us != control->video[i].duration_us ||
                reference->video[i].flags != control->video[i].flags ||
                reference->video_hash[i] != control->video_hash[i] ||
                reference->video[i].width != 320 || reference->video[i].height != 240) goto fail;
        }
        for (i = 0; i < 29; i++) {
            if (reference->audio[i].pts_us != control->audio[i].pts_us ||
                reference->audio[i].duration_us != control->audio[i].duration_us) goto fail;
        }
        for (seekable = 0; seekable < 2; seekable++) {
            for (pass = 0; pass < 2; pass++) {
                _snprintf(phase, sizeof(phase), "mixed PTS case=%d seekable=%d pass=%d exact prefix/deadlines/terminal", test, seekable, pass);
                g_media_compressed_error = "mixed PTS scheduling/guard lifecycle";
                if (progress != NULL) progress(phase);
                memset(&sink, 0, sizeof(sink));
                sink.reference = reference;
                if (test < 3 || !pass) {
                    input.position = input.read_mode = 0;
                    source.seek = seekable ? media_fixture_seek : NULL;
                    source.tell = seekable ? media_fixture_tell : NULL;
                    options.flags = PMEDIA_OPEN_SCHEDULE_AV;
                    if (pm_open(&source, &options, &output, &session) != PMEDIA_OK || input.position != bytes) goto fail;
                    input.read_mode = 2;
                }
                base = pass ? maximum - 2000000 : 3000000;
                if (test < 3) {
                    result = media_av_pump(session, &sink, 0);
                    for (i = 0; i < 64 && result == PMEDIA_OK; i++) result = media_av_pump(session, &sink, maximum);
                    _snprintf(phase, sizeof(phase), "mixed PTS rejected case=%d rc=%d video=%d audio=%d error=%s",
                              test, result, sink.videos, sink.audios, pm_last_error(session));
                    phase[sizeof(phase) - 1] = '\0';
                    if (progress != NULL) progress(phase);
                    if (result != PMEDIA_ERROR_FORMAT || sink.videos != (test == 2 ? 1 : 0) ||
                        sink.audios != (test == 2 ? 19 : 0) || sink.events.errors || sink.events.eof_events ||
                        sink.events.error_callbacks != 1 || sink.events.error_events != 1 ||
                        sink.events.last_error != PMEDIA_ERROR_FORMAT ||
                        strcmp(pm_last_error(session), "mixed video requires nonnegative nondecreasing presentation timestamps") ||
                        pm_pump(session, maximum, 0) != PMEDIA_ERROR_STATE || pm_pause(session) != PMEDIA_ERROR_STATE ||
                        pm_resume(session) != PMEDIA_ERROR_STATE || pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
                        sink.events.error_callbacks != 1 || sink.events.error_events != 1) goto fail;
                } else {
                    previous = 0;
                    for (i = 0; i < 32; i++) {
                        pts = sink.audios < reference->audios && (sink.videos == reference->videos ||
                              reference->audio[sink.audios].pts_us <= reference->video[sink.videos].pts_us) ?
                              reference->audio[sink.audios].pts_us : reference->video[sink.videos].pts_us;
                        offers = sink.offers;
                        if (pts > previous && (media_av_pump(session, &sink, base + pts - 1) != PMEDIA_WOULD_BLOCK ||
                            sink.offers != offers)) goto fail;
                        if (media_av_pump(session, &sink, base + pts) != PMEDIA_OK || sink.offers != offers + 1 ||
                            sink.events.errors || sink.events.eof_events || pm_seek(session, 1) != PMEDIA_ERROR_NOT_SEEKABLE) goto fail;
                        previous = pts;
                    }
                    if (sink.videos != 3 || sink.audios != 29 || sink.bytes != reference->bytes ||
                        media_av_pump(session, &sink, maximum) != PMEDIA_EOF || sink.events.eof_events != 1 ||
                        sink.events.errors || sink.events.error_callbacks) goto fail;
                    if (!pass) {
                        if (pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK ||
                            pm_pump(session, -1, 0) != PMEDIA_OK || pm_resume(session) != PMEDIA_OK) goto fail;
                        continue;
                    }
                }
                offers = sink.offers;
                if (pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK || sink.events.stopped_events != 1 ||
                    pm_pump(session, maximum, 0) != PMEDIA_ERROR_STATE || pm_close(session) != PMEDIA_OK ||
                    sink.offers != offers) goto fail;
                session = NULL;
            }
        }
        free(data);
        data = NULL;
    }
    free(control);
    free(reference);
    if (progress != NULL) progress("mixed video negative/backward guard, gap/duplicate and best-effort fallback passed");
    return TRUE;
fail:
    _snprintf(phase, sizeof(phase), "mixed PTS failure: video=%d audio=%d offers=%d errors=%d: %s",
              sink.videos, sink.audios, sink.offers, sink.events.errors,
              session == NULL ? "no session" : pm_last_error(session));
    phase[sizeof(phase) - 1] = '\0';
    if (progress != NULL) progress(phase);
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    if (control != NULL) free(control);
    if (reference != NULL) free(reference);
    return FALSE;
}

typedef struct media_config_sink {
    media_av_sink av;
    int channels;
    int limit;
} media_config_sink;

static int media_config_audio(void *opaque, const pm_audio_block *block)
{
    media_config_sink *config;
    media_av_sink *sink;
    media_av_reference *ref;
    config = (media_config_sink *)opaque;
    sink = &config->av;
    ref = sink->reference;
    sink->offers++;
    sink->last_audio = 1;
    if (block == NULL || block->size != sizeof(*block) || block->data == NULL ||
        block->sample_rate != 48000 || block->channels != config->channels || block->samples != 1024 ||
        block->bytes != config->channels * 2048 || sink->audios >= config->limit ||
        sink->bytes + block->bytes > sizeof(ref->pcm)) goto invalid;
    if (sink->capture) {
        ref->audio[sink->audios] = *block;
        memcpy(ref->pcm + sink->bytes, block->data, (size_t)block->bytes);
    } else if (sink->audios >= ref->audios ||
               block->pts_us != ref->audio[sink->audios].pts_us ||
               block->duration_us != ref->audio[sink->audios].duration_us ||
               memcmp(ref->pcm + sink->bytes, block->data, (size_t)block->bytes) ||
               (sink->videos < ref->videos && ref->video[sink->videos].pts_us < block->pts_us)) goto invalid;
    if (sink->audio_result == PMEDIA_WOULD_BLOCK) return PMEDIA_WOULD_BLOCK;
    sink->audios++;
    sink->bytes += block->bytes;
    if (sink->capture) { ref->audios = sink->audios; ref->bytes = sink->bytes; }
    return PMEDIA_OK;
invalid:
    sink->events.errors++;
    return -1;
}

BOOL test1358_media_av_config_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = { L"aac-lc.aac", L"aac-lc-stereo.aac", L"mixed-config-repeat.mp4",
        L"mixed-config-rate-down.mp4", L"mixed-config-mono.mp4", L"mixed-config-return.mp4", L"mixed-config-stereo.mp4" };
    media_fixture_source input;
    media_config_sink sink;
    media_av_reference *refs[3];
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_session session;
    unsigned char *data;
    pm_position maximum;
    pm_position base;
    pm_position pts;
    pm_position previous;
    int bytes;
    int test;
    int seekable;
    int pass;
    int i;
    int result;
    int offers;
    char phase[192];

    for (i = 0; i < 3; i++) refs[i] = (media_av_reference *)calloc(1, sizeof(*refs[i]));
    memset(&sink, 0, sizeof(sink));
    session = NULL;
    data = NULL;
    if (refs[0] == NULL || refs[1] == NULL || refs[2] == NULL) goto fail;
    maximum = (((pm_position)0x7fffffff) << 32) | (pm_position)0xffffffffUL;
    media_contract_init(&input, &sink.av.events, &source, &output, &options);
    output.video = media_av_video;
    output.audio = media_config_audio;
    output.error = media_compressed_error;
    for (test = 0; test < 7; test++) {
        _snprintf(phase, sizeof(phase), "mixed config case=%d references and sample-description transitions", test);
        g_media_compressed_error = "mixed config reference/transition";
        if (progress != NULL) progress(phase);
        data = media_compressed_load(names[test], &bytes);
        if (data == NULL) goto fail;
        input.data = data;
        input.bytes = bytes;
        input.read_chunk = 7;
        if (test < 3) {
            input.position = input.read_mode = 0;
            source.seek = media_fixture_seek;
            source.tell = media_fixture_tell;
            options.flags = 0;
            memset(&sink, 0, sizeof(sink));
            sink.av.reference = refs[test];
            sink.av.capture = 1;
            sink.channels = test == 1 ? 2 : 1;
            sink.limit = test == 2 ? 60 : 30;
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
            input.read_mode = 2;
            result = PMEDIA_OK;
            for (i = 0; i < 3000 && result == PMEDIA_OK; i++) result = pm_pump(session, 0, 2000);
            if (result != PMEDIA_EOF || sink.av.audios != sink.limit || sink.av.videos != (test == 2 ? 3 : 0) ||
                sink.av.events.eof_events != 1 || sink.av.events.errors || sink.av.events.error_callbacks ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
            if (test < 2) { free(data); data = NULL; continue; }
            if (memcmp(refs[2]->pcm, refs[0]->pcm, (size_t)refs[0]->bytes)) goto fail;
            for (i = 0; i < 3; i++) {
                if (refs[2]->video[i].pts_us != 400000 + (pm_position)i * 200000) goto fail;
            }
            for (i = 0; i < 2; i++) {
                memcpy(refs[i]->video, refs[2]->video, sizeof(refs[i]->video));
                memcpy(refs[i]->video_hash, refs[2]->video_hash, sizeof(refs[i]->video_hash));
                refs[i]->videos = 3;
            }
        }
        for (seekable = 0; seekable < 2; seekable++) {
            for (pass = 0; pass < 2; pass++) {
                memset(&sink, 0, sizeof(sink));
                sink.av.reference = refs[test == 2 ? 2 : test == 4 ? 1 : 0];
                sink.channels = test == 4 ? 2 : 1;
                sink.limit = test == 2 ? 60 : 30;
                if (test != 2 || !pass) {
                    input.position = input.read_mode = 0;
                    source.seek = seekable ? media_fixture_seek : NULL;
                    source.tell = seekable ? media_fixture_tell : NULL;
                    options.flags = PMEDIA_OPEN_SCHEDULE_AV;
                    if (pm_open(&source, &options, &output, &session) != PMEDIA_OK || input.position != bytes) goto fail;
                    input.read_mode = 2;
                }
                base = pass ? maximum - 2000000 : 5000000;
                if (test == 2) {
                    previous = 0;
                    for (i = 0; i < 63; i++) {
                        pts = sink.av.audios < 60 && (sink.av.videos == 3 ||
                              refs[2]->audio[sink.av.audios].pts_us <= refs[2]->video[sink.av.videos].pts_us) ?
                              refs[2]->audio[sink.av.audios].pts_us : refs[2]->video[sink.av.videos].pts_us;
                        offers = sink.av.offers;
                        if (pts > previous && (media_av_pump(session, &sink.av, base + pts - 1) != PMEDIA_WOULD_BLOCK ||
                            sink.av.offers != offers)) goto fail;
                        if (media_av_pump(session, &sink.av, base + pts) != PMEDIA_OK ||
                            sink.av.offers != offers + 1 || sink.av.events.errors || sink.av.events.eof_events) goto fail;
                        previous = pts;
                    }
                    if (media_av_pump(session, &sink.av, maximum) != PMEDIA_EOF || sink.av.events.eof_events != 1 ||
                        sink.av.events.error_callbacks || sink.av.bytes != refs[2]->bytes) goto fail;
                    if (!pass) {
                        if (pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK ||
                            pm_pump(session, -1, 0) != PMEDIA_OK || pm_resume(session) != PMEDIA_OK) goto fail;
                        continue;
                    }
                } else {
                    result = media_av_pump(session, &sink.av, 0);
                    for (i = 0; i < 100 && result == PMEDIA_OK; i++) result = media_av_pump(session, &sink.av, maximum);
                    _snprintf(phase, sizeof(phase), "mixed config observed case=%d seekable=%d pass=%d rc=%d video=%d audio=%d errors=%d detail=%s",
                              test, seekable, pass, result, sink.av.videos, sink.av.audios, sink.av.events.errors, pm_last_error(session));
                    phase[sizeof(phase) - 1] = '\0';
                    if (progress != NULL) progress(phase);
                    if (result != PMEDIA_ERROR_FORMAT || sink.av.videos != 2 || sink.av.audios != 30 || sink.av.events.errors ||
                        sink.av.bytes != refs[test == 4 ? 1 : 0]->bytes || sink.av.events.eof_events ||
                        sink.av.events.error_callbacks != 1 || sink.av.events.error_events != 1 ||
                        strcmp(pm_last_error(session), "mixed audio codec configuration changed") ||
                        pm_pump(session, maximum, 0) != PMEDIA_ERROR_STATE || pm_pause(session) != PMEDIA_ERROR_STATE ||
                        pm_resume(session) != PMEDIA_ERROR_STATE || pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
                        sink.av.events.error_callbacks != 1 || sink.av.events.error_events != 1) goto fail;
                }
                if (pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK || sink.av.events.stopped_events != 1 ||
                    pm_close(session) != PMEDIA_OK) goto fail;
                session = NULL;
            }
        }
        free(data);
        data = NULL;
    }
    for (i = 0; i < 3; i++) free(refs[i]);
    if (progress != NULL) progress("mixed identical descriptions accepted; changed AAC config rejected before decode/callback with exact prefix");
    return TRUE;
fail:
    _snprintf(phase, sizeof(phase), "mixed config failure: video=%d audio=%d bytes=%d errors=%d: %s",
              sink.av.videos, sink.av.audios, sink.av.bytes, sink.av.events.errors,
              session == NULL ? "no session" : pm_last_error(session));
    phase[sizeof(phase) - 1] = '\0';
    if (progress != NULL) progress(phase);
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    for (i = 0; i < 3; i++) if (refs[i] != NULL) free(refs[i]);
    return FALSE;
}

static BOOL media_video_change_contract(int external, void (*progress)(const char *))
{
    static const WCHAR *inband[] = { L"mixed-video-repeat.mp4", L"mixed-video-vga.mp4",
        L"mixed-video-oversize.mp4", L"mixed-video-high.mp4", L"mixed-video-high422.mp4",
        L"mixed-video-interlaced.mp4", L"mixed-video-vga.mp4" };
    static const WCHAR *outband[] = { L"mixed-avcc-repeat.mp4", L"mixed-avcc-vga.mp4",
        L"mixed-avcc-oversize.mp4", L"mixed-avcc-high.mp4", L"mixed-avcc-high422.mp4",
        L"mixed-avcc-interlaced.mp4", L"mixed-avcc-vga.mp4" };
    static const WCHAR *short_nal[] = { L"mixed-nal-repeat.mp4", L"mixed-nal-vga.mp4",
        L"mixed-nal-oversize.mp4", L"mixed-nal-high.mp4", L"mixed-nal-high422.mp4",
        L"mixed-nal-interlaced.mp4", L"mixed-nal-vga.mp4" };
    static const WCHAR *return_inband[] = { L"mixed-return-inband-repeat.mp4", L"mixed-return-inband-vga.mp4" };
    static const WCHAR *return_avcc[] = { L"mixed-return-avcc-repeat.mp4", L"mixed-return-avcc-vga.mp4" };
    const WCHAR *const *names;
    const char *guard_message;
    media_fixture_source input;
    media_av_sink sink;
    media_av_reference *refs[3];
    media_av_reference *reference;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_session session;
    unsigned char *data;
    pm_position maximum;
    pm_position base;
    pm_position pts;
    pm_position previous;
    int test;
    int seekable;
    int pass;
    int i;
    int bytes;
    int result;
    int expected;
    int offers;
    int frame_count;
    int returning;
    char phase[192];

    returning = external >= 3;
    frame_count = returning ? 9 : 6;
    names = external == 4 ? return_avcc : external == 3 ? return_inband :
            external == 2 ? short_nal : external ? outband : inband;
    guard_message = external == 1 ? "MP4 H.264 avcC change validation failed" : "MP4 in-band H.264 SPS validation failed";
    for (i = 0; i < 3; i++) refs[i] = (media_av_reference *)calloc(1, sizeof(*refs[i]));
    memset(&sink, 0, sizeof(sink));
    session = NULL;
    data = NULL;
    if (refs[0] == NULL || refs[1] == NULL || refs[2] == NULL) goto fail;
    maximum = (((pm_position)0x7fffffff) << 32) | (pm_position)0xffffffffUL;
    media_contract_init(&input, &sink.events, &source, &output, &options);
    output.video = media_av_video;
    output.audio = media_av_audio;
    output.error = media_compressed_error;
    for (test = 0; test < (returning ? 2 : 7); test++) {
        _snprintf(phase, sizeof(phase), "video change case=%d default reference/output guard", test);
        g_media_compressed_error = "mixed video change reference/guard";
        if (progress != NULL) progress(phase);
        data = media_compressed_load(names[test], &bytes);
        if (data == NULL) goto fail;
        input.data = data;
        input.bytes = bytes;
        input.position = input.read_mode = 0;
        input.read_chunk = 7;
        source.seek = media_fixture_seek;
        source.tell = media_fixture_tell;
        options.flags = 0;
        options.max_video_width = test == 6 ? 320 : 640;
        reference = refs[test < 2 ? test : 2];
        memset(reference, 0, sizeof(*reference));
        memset(&sink, 0, sizeof(sink));
        sink.reference = reference;
        sink.capture = 1;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK || input.position != bytes) goto fail;
        input.read_mode = 2;
        result = PMEDIA_OK;
        for (i = 0; i < 3000 && result == PMEDIA_OK; i++) result = pm_pump(session, 0, 2000);
        expected = test < 2 ? PMEDIA_EOF : (test == 2 || test == 6 ? PMEDIA_ERROR_LIMIT : PMEDIA_ERROR_UNSUPPORTED);
        _snprintf(phase, sizeof(phase), "video change default case=%d rc=%d video=%d audio=%d errors=%d",
                  test, result, sink.videos, sink.audios, sink.events.errors);
        if (progress != NULL) progress(phase);
        if (result != expected || sink.videos != (test < 2 ? frame_count : 3) || sink.audios != 29 || sink.events.errors ||
            sink.events.eof_events != (test < 2 ? 1 : 0) || sink.events.error_callbacks != (test < 2 ? 0 : 1) ||
            sink.events.error_events != (test < 2 ? 0 : 1)) goto fail;
        if (test >= 2 && strcmp(pm_last_error(session), guard_message)) goto fail;
        for (i = 0; i < reference->videos; i++) {
            if (reference->video[i].pts_us != 400000 + (pm_position)i * 200000 ||
                reference->video[i].duration_us != 200000 || reference->video[i].height != (test == 1 && i >= 3 && i < 6 ? 480 : 240) ||
                reference->video[i].width != (test == 1 && i >= 3 && i < 6 ? 640 : 320) ||
                reference->video[i].flags != (i % 3 == 0 ? PMEDIA_FRAME_KEY : 0)) goto fail;
            if (test >= 2 && reference->video_hash[i] != refs[0]->video_hash[i]) goto fail;
            if (returning && i >= 6 && reference->video_hash[i] != refs[0]->video_hash[i - 6]) goto fail;
        }
        if (test && (reference->bytes != refs[0]->bytes || memcmp(reference->pcm, refs[0]->pcm, (size_t)reference->bytes))) goto fail;
        if (test) for (i = 0; i < 29; i++) {
            if (reference->audio[i].pts_us != refs[0]->audio[i].pts_us ||
                reference->audio[i].duration_us != refs[0]->audio[i].duration_us) goto fail;
        }
        /* This explicit parameter validation failure is terminal in default mode
         * too; that does not generalize the policy of other legacy errors. */
        if (test >= 2 && (pm_pump(session, 0, 0) != PMEDIA_ERROR_STATE || pm_pause(session) != PMEDIA_ERROR_STATE ||
            pm_resume(session) != PMEDIA_ERROR_STATE || pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
            sink.events.error_callbacks != 1 || sink.events.error_events != 1 || pm_stop(session) != PMEDIA_OK ||
            pm_stop(session) != PMEDIA_OK || sink.events.stopped_events != 1)) goto fail;
        if (pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        for (seekable = 0; seekable < 2; seekable++) {
            for (pass = 0; pass < 2; pass++) {
                memset(&sink, 0, sizeof(sink));
                sink.reference = reference;
                if (test >= 2 || !pass) {
                    input.position = input.read_mode = 0;
                    source.seek = seekable ? media_fixture_seek : NULL;
                    source.tell = seekable ? media_fixture_tell : NULL;
                    options.flags = PMEDIA_OPEN_SCHEDULE_AV;
                    result = pm_open(&source, &options, &output, &session);
                    if (test >= 2 && test != 5) {
                        /* NOFILLIN stream analysis reaches the changed header
                         * in these short files: require exact open rejection,
                         * not an open-or-pump alternative that could hide drift. */
                        _snprintf(phase, sizeof(phase), "video change scheduled open case=%d seekable=%d pass=%d rc=%d video=%d audio=%d",
                                  test, seekable, pass, result, sink.videos, sink.audios);
                        if (progress != NULL) progress(phase);
                        if (result != expected || session != NULL || input.position != bytes || sink.videos || sink.audios ||
                            sink.events.errors || sink.events.eof_events || sink.events.error_callbacks != 1 ||
                            sink.events.error_events != 1) goto fail;
                        continue;
                    }
                    if (result != PMEDIA_OK || input.position != bytes) goto fail;
                    input.read_mode = 2;
                }
                base = pass ? maximum - (returning ? 3000000 : 2000000) : 5000000;
                if (test < 2) {
                    previous = 0;
                    for (i = 0; i < 29 + frame_count; i++) {
                        pts = sink.audios < 29 && (sink.videos == frame_count ||
                              reference->audio[sink.audios].pts_us <= reference->video[sink.videos].pts_us) ?
                              reference->audio[sink.audios].pts_us : reference->video[sink.videos].pts_us;
                        offers = sink.offers;
                        if (pts > previous && (media_av_pump(session, &sink, base + pts - 1) != PMEDIA_WOULD_BLOCK ||
                            sink.offers != offers)) goto fail;
                        if ((sink.videos == 3 || (returning && sink.videos == 6)) &&
                            pts == reference->video[sink.videos].pts_us) {
                            sink.video_result = PMEDIA_WOULD_BLOCK;
                            if (media_av_pump(session, &sink, base + pts) != PMEDIA_WOULD_BLOCK ||
                                sink.offers != offers + 1 || sink.videos != (pts == reference->video[3].pts_us ? 3 : 6) || pm_pause(session) != PMEDIA_OK ||
                                pm_pump(session, -1, 0) != PMEDIA_OK || pm_resume(session) != PMEDIA_OK) goto fail;
                            offers++;
                            sink.video_result = PMEDIA_OK;
                        }
                        if (media_av_pump(session, &sink, base + pts) != PMEDIA_OK || sink.offers != offers + 1 ||
                            sink.events.errors || sink.events.eof_events) goto fail;
                        previous = pts;
                    }
                    if (media_av_pump(session, &sink, maximum) != PMEDIA_EOF ||
                        media_av_pump(session, &sink, maximum) != PMEDIA_EOF || sink.events.eof_events != 1 ||
                        sink.events.error_callbacks || sink.bytes != reference->bytes) goto fail;
                    if (!pass) {
                        if (pm_pause(session) != PMEDIA_OK || pm_seek(session, 0) != PMEDIA_OK ||
                            pm_pump(session, -1, 0) != PMEDIA_OK || pm_resume(session) != PMEDIA_OK) goto fail;
                        continue;
                    }
                } else {
                    /* The fixed interlaced input opens successfully: require
                     * the new parameters to fail before any changed frame. */
                    result = media_av_pump(session, &sink, 0);
                    for (i = 0; i < 100 && result == PMEDIA_OK; i++) result = media_av_pump(session, &sink, maximum);
                    _snprintf(phase, sizeof(phase), "video change scheduled %s case=%d seekable=%d pass=%d rc=%d video=%d audio=%d errors=%d",
                              external == 1 ? "avcC" : "SPS", test, seekable, pass, result, sink.videos, sink.audios, sink.events.errors);
                    if (progress != NULL) progress(phase);
                    /* Stream analysis exposes B-frame delay. Decoding ahead
                     * reaches the bad SPS before the two queued prefix frames
                     * can be received; no attempt to flush after fatal error. */
                    if (result != PMEDIA_ERROR_UNSUPPORTED || sink.videos != 1 || sink.audios != 19 || sink.events.errors ||
                        sink.bytes != 19 * 4096 || sink.events.eof_events || sink.events.error_callbacks != 1 ||
                        sink.events.error_events != 1 || pm_pump(session, maximum, 0) != PMEDIA_ERROR_STATE ||
                        pm_pause(session) != PMEDIA_ERROR_STATE || pm_resume(session) != PMEDIA_ERROR_STATE ||
                        pm_seek(session, 0) != PMEDIA_ERROR_STATE || sink.events.error_callbacks != 1 ||
                        sink.events.error_events != 1 ||
                        strcmp(pm_last_error(session), guard_message)) goto fail;
                }
                if (pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK || sink.events.stopped_events != 1 ||
                    pm_close(session) != PMEDIA_OK) goto fail;
                session = NULL;
            }
        }
        free(data);
        data = NULL;
    }
    for (i = 0; i < 3; i++) free(refs[i]);
    if (progress != NULL) progress(returning ? "mixed original video parameters restored; nine frames, exact bytes, deadlines and replay preserved" :
        external == 2 ? "mixed four-to-two byte NAL framing accepted; in-band SPS guards, bytes and lifecycle preserved" :
        external ? "mixed external avcC repeat/VGA accepted, out-of-bound descriptions rejected with exact prefix and lifecycle" :
        "mixed in-band repeat/VGA accepted, out-of-bound parameters rejected with exact prefix and lifecycle");
    return TRUE;
fail:
    _snprintf(phase, sizeof(phase), "video change failure: video=%d audio=%d bytes=%d errors=%d: %s",
              sink.videos, sink.audios, sink.bytes, sink.events.errors, session == NULL ? "no session" : pm_last_error(session));
    phase[sizeof(phase) - 1] = '\0';
    if (progress != NULL) progress(phase);
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    for (i = 0; i < 3; i++) if (refs[i] != NULL) free(refs[i]);
    return FALSE;
}

BOOL test1359_media_video_change_contract(void (*progress)(const char *))
{
    return media_video_change_contract(0, progress);
}

BOOL test1360_media_video_config_contract(void (*progress)(const char *))
{
    return media_video_change_contract(1, progress);
}

BOOL test1361_media_video_nal_contract(void (*progress)(const char *))
{
    return media_video_change_contract(2, progress);
}

BOOL test1362_media_video_return_contract(void (*progress)(const char *))
{
    if (progress != NULL) progress("AVC3 in-band parameter return");
    if (!media_video_change_contract(3, progress)) return FALSE;
    if (progress != NULL) progress("AVC1 external description 1-2-1 return");
    return media_video_change_contract(4, progress);
}

static BOOL media_ima_reject(const unsigned char *data, int bytes, int expected)
{
    media_fixture_source input;
    media_ima_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_probe_info probe;
    pm_probe_info unchanged;
    pm_session session;
    int backend;
    media_contract_init(&input, &sink.events, &source, &output, &options);
    input.data = data;
    input.bytes = bytes;
    input.position = 1;
    memset(&probe, 0xa5, sizeof(probe));
    probe.size = sizeof(probe);
    unchanged = probe;
    if (pm_probe(&source, &probe) != expected || input.position != 1 ||
        memcmp(&probe, &unchanged, sizeof(probe)) != 0) return FALSE;
    output.audio = media_ima_audio;
    for (backend = 0; backend < 2; backend++) {
        input.position = 0;
        memset(&sink, 0, sizeof(sink));
        options.backend = backend == 0 ? PMEDIA_BACKEND_AUTO : PMEDIA_BACKEND_SOFT;
        session = NULL;
        if (pm_open(&source, &options, &output, &session) != expected || session != NULL ||
            sink.events.blocks || sink.events.samples || sink.events.errors ||
            sink.events.error_callbacks != 1 || sink.events.last_error != expected) {
            if (session != NULL) pm_close(session);
            return FALSE;
        }
    }
    return TRUE;
}

BOOL test1337_media_ima_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = { L"ima-mono.wav", L"ima-stereo.wav" };
    static const WCHAR *pcm_names[] = { L"ima-mono.pcm", L"ima-stereo.pcm" };
    media_fixture_source input;
    media_ima_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_probe_info probe;
    pm_stream_info info;
    pm_session session;
    unsigned char *data;
    unsigned char *pcm;
    unsigned char *damaged;
    unsigned char *large;
    int bytes;
    int pcm_bytes;
    int test;
    int iteration;
    int pass;
    int channels;
    int samples_per_block;
    int target;
    int mode;

    session = NULL;
    data = NULL;
    pcm = NULL;
    damaged = NULL;
    large = NULL;
    for (test = 0; test < 2; test++) {
        g_media_contract_error = test == 0 ? "IMA mono exact PCM and fact trim" :
                                           "IMA distinct stereo channel groups";
        if (progress != NULL) progress(g_media_contract_error);
        data = media_compressed_load(names[test], &bytes);
        pcm = media_compressed_load(pcm_names[test], &pcm_bytes);
        if (data == NULL || pcm == NULL || bytes != (test == 0 ? 1596 : 2620) ||
            pcm_bytes != (test == 0 ? 6102 : 10100)) goto fail;
        channels = test + 1;
        samples_per_block = test == 0 ? 1017 : 505;
        media_contract_init(&input, &sink.events, &source, &output, &options);
        input.data = data;
        input.bytes = bytes;
        input.read_chunk = 5;
        input.position = 1;
        output.audio = media_ima_audio;
        memset(&probe, 0, sizeof(probe));
        probe.size = sizeof(probe);
        if (pm_probe(&source, &probe) != PMEDIA_OK || input.position != 1 ||
            probe.stream.container != PMEDIA_CONTAINER_WAV || probe.stream.has_video ||
            !probe.stream.has_audio || probe.stream.audio_codec != PMEDIA_CODEC_IMA_ADPCM ||
            probe.stream.channels != channels || probe.stream.sample_rate != 8000 ||
            probe.stream.bits_per_sample != 4 || probe.stream.duration_us != 300000 ||
            !probe.capabilities.soft_audio_available) goto fail;
        for (iteration = 0; iteration < 3; iteration++) {
            input.position = 0;
            source.seek = iteration == 0 ? NULL : media_fixture_seek;
            source.tell = iteration == 0 ? NULL : media_fixture_tell;
            options.backend = iteration == 0 ? PMEDIA_BACKEND_AUTO : PMEDIA_BACKEND_SOFT;
            media_ima_reset(&sink, pcm, channels, samples_per_block, 2400, 0);
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
                pm_get_backend(session) != PMEDIA_BACKEND_SOFT || input.position != bytes) goto fail;
            memset(&info, 0, sizeof(info));
            info.size = sizeof(info);
            if (pm_get_stream_info(session, &info) != PMEDIA_OK || info.duration_us != 300000 ||
                info.audio_codec != PMEDIA_CODEC_IMA_ADPCM || info.channels != channels ||
                pm_pause(session) != PMEDIA_OK || pm_pump(session, 0, 2000) != PMEDIA_OK ||
                sink.events.blocks || pm_resume(session) != PMEDIA_OK) goto fail;
            for (pass = 0; pass < 2; pass++) {
                sink.callback_result = PMEDIA_CALLBACK_STOP;
                if (pm_pump(session, 0, 2000) != PMEDIA_OK || sink.events.blocks != 1 ||
                    pm_pump(session, 0, 2000) != PMEDIA_OK || sink.events.blocks != 1) goto fail;
                sink.callback_result = PMEDIA_OK;
                if (pm_resume(session) != PMEDIA_OK || !media_contract_drain(session) ||
                    sink.cursor != 2400 || sink.events.samples != 2400 ||
                    sink.events.blocks != (test == 0 ? 3 : 5) || sink.events.errors ||
                    sink.events.error_callbacks || sink.events.eof_events != 1 ||
                    pm_pump(session, 0, 2000) != PMEDIA_EOF || sink.events.eof_events != 1) goto fail;
                if (pass == 0) {
                    if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
                    media_ima_reset(&sink, pcm, channels, samples_per_block, 2400, 0);
                }
            }
            g_media_contract_error = "IMA intra-block/boundary/end seek exact PCM";
            for (mode = 0; mode < 6; mode++) {
                target = mode == 0 ? 1 : mode == 1 ? samples_per_block - 1 :
                         mode == 2 ? samples_per_block : mode == 3 ? samples_per_block + 1 : 2400;
                if (pm_seek(session, mode == 5 ? (pm_position)9223372036854775807 :
                            (pm_position)target * 125) != PMEDIA_OK) goto fail;
                media_ima_reset(&sink, pcm, channels, samples_per_block, 2400, target);
                if (!media_contract_drain(session) || sink.cursor != 2400 ||
                    sink.events.samples != 2400 - target || sink.events.errors ||
                    sink.events.error_callbacks || sink.events.eof_events != 1) goto fail;
            }
            if (pm_stop(session) != PMEDIA_OK || pm_pump(session, 0, 2000) != PMEDIA_ERROR_STATE ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
        source.seek = media_fixture_seek;
        source.tell = media_fixture_tell;
        input.position = 0;
        media_ima_reset(&sink, pcm, channels, samples_per_block, 2400, 0);
        sink.callback_result = -1;
        g_media_contract_error = "IMA negative callback";
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
            pm_pump(session, 0, 2000) != PMEDIA_ERROR_CALLBACK || sink.events.blocks != 1 ||
            sink.events.last_error != PMEDIA_ERROR_CALLBACK || sink.events.error_callbacks != 1 ||
            pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        damaged = (unsigned char *)malloc((size_t)bytes + 12);
        if (damaged == NULL) goto fail;
        g_media_contract_error = "IMA malformed block/index/fmt/fact rejects before output";
        if (progress != NULL) progress(g_media_contract_error);
        for (mode = 0; mode < 10; mode++) {
            memcpy(damaged, data, (size_t)bytes);
            if (mode == 0) damaged[62] = 89;
            if (mode == 1) damaged[60 + 512 + channels * 4 - 1] = 1;
            if (mode == 2) media_ima_put16(damaged + 38, samples_per_block - 1);
            if (mode == 3) media_ima_put16(damaged + 32, 511);
            if (mode == 4) media_ima_put16(damaged + 34, 3);
            if (mode == 5) media_ima_put16(damaged + 36, 1);
            if (mode == 6) media_ima_put32(damaged + 48, 0);
            if (mode == 7) media_ima_put32(damaged + 48, 0xffffffffUL);
            if (mode == 8) media_ima_put32(damaged + 56, bytes - 61);
            if (mode == 9) media_ima_put32(damaged + 44, 2);
            if (!media_ima_reject(damaged, bytes, PMEDIA_ERROR_FORMAT)) goto fail;
        }
        if (!media_ima_reject(data, bytes - 1, PMEDIA_ERROR_FORMAT)) goto fail;
        memcpy(damaged, data, (size_t)bytes);
        memcpy(damaged + 40, "JUNK", 4);
        memcpy(damaged + bytes, "fact", 4);
        media_ima_put32(damaged + 4, bytes + 4);
        media_ima_put32(damaged + bytes + 4, 0xffffffffUL);
        media_ima_put32(damaged + bytes + 8, 2400);
        if (!media_ima_reject(damaged, bytes + 12, PMEDIA_ERROR_FORMAT)) goto fail;
        media_ima_put32(damaged + bytes + 4, 4);
        input.data = damaged;
        input.bytes = bytes + 12;
        input.position = 0;
        media_ima_reset(&sink, pcm, channels, samples_per_block, 2400, 0);
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
            !media_contract_drain(session) || sink.cursor != 2400 || sink.events.errors ||
            sink.events.eof_events != 1 || pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        input.bytes = bytes;
        g_media_contract_error = "IMA without fact emits all coded samples";
        memcpy(damaged, data, (size_t)bytes);
        memcpy(damaged + 40, "JUNK", 4);
        input.data = damaged;
        input.position = 0;
        media_ima_reset(&sink, pcm, channels, samples_per_block, pcm_bytes / (channels * 2), 0);
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
            !media_contract_drain(session) || sink.cursor != pcm_bytes / (channels * 2) ||
            sink.events.errors || sink.events.eof_events != 1 || pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        if (test == 0) {
            g_media_contract_error = "IMA bounded full-block capacity and oversized reject";
            if (progress != NULL) progress(g_media_contract_error);
            large = (unsigned char *)calloc(1, 2108);
            if (large == NULL) goto fail;
            memcpy(large, data, 60);
            media_ima_put32(large + 4, 2100);
            media_ima_put16(large + 32, 2048);
            media_ima_put16(large + 38, 4089);
            media_ima_put32(large + 56, 2048);
            if (!media_ima_reject(large, 2108, PMEDIA_ERROR_LIMIT)) goto fail;
            media_ima_put32(large + 4, 1076);
            media_ima_put16(large + 32, 1024);
            media_ima_put16(large + 38, 2041);
            media_ima_put32(large + 48, 2041);
            media_ima_put32(large + 56, 1024);
            input.data = large;
            input.bytes = 1084;
            input.position = 0;
            media_ima_reset(&sink, NULL, 1, 2041, 2041, 0);
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK ||
                !media_contract_drain(session) || sink.events.samples != 2041 ||
                sink.events.blocks != 1 || sink.events.errors || pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
            free(large);
            large = NULL;
        }
        free(damaged);
        damaged = NULL;
        free(pcm);
        pcm = NULL;
        free(data);
        data = NULL;
    }
    g_media_contract_error = "IMA PCM/block/seek contract passed";
    return TRUE;
fail:
    if (session != NULL) pm_close(session);
    if (large != NULL) free(large);
    if (damaged != NULL) free(damaged);
    if (pcm != NULL) free(pcm);
    if (data != NULL) free(data);
    return FALSE;
}

BOOL test1335_media_amr_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = { L"amr-nb.amr", L"amr-wb.amr" };
    media_fixture_source input;
    media_compressed_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_probe_info probe;
    pm_probe_info unchanged;
    pm_stream_info info;
    pm_session session;
    unsigned char *data;
    int bytes;
    int test;
    int iteration;
    int pass;
    int result;
    int expected_blocks;
    int frame_samples;
    int rate;
    int codec;
    unsigned long first_pcm_hash;
    DWORD start;

    session = NULL;
    data = NULL;
    for (test = 0; test < 2; test++) {
        g_media_compressed_error = test == 0 ? "AMR-NB mono 8k" : "AMR-WB mono 16k";
        if (progress != NULL) progress(g_media_compressed_error);
        data = media_compressed_load(names[test], &bytes);
        if (data == NULL) goto fail;
        frame_samples = test == 0 ? 160 : 320;
        expected_blocks = test == 0 ? 7 : 6;
        rate = test == 0 ? 8000 : 16000;
        codec = test == 0 ? PMEDIA_CODEC_AMR_NB : PMEDIA_CODEC_AMR_WB;
        media_compressed_init(&input, &sink, &source, &output, &options);
        input.data = data;
        input.bytes = bytes;
        input.read_chunk = 1;
        input.position = 1;
        memset(&probe, 0, sizeof(probe));
        probe.size = sizeof(probe);
        result = pm_probe(&source, &probe);
        if (result != PMEDIA_OK || input.position != 1 || probe.stream.container != PMEDIA_CONTAINER_AMR ||
            probe.stream.has_video || !probe.stream.has_audio || probe.stream.audio_codec != codec ||
            probe.stream.channels != 1 || probe.stream.sample_rate != rate) goto fail;
        for (iteration = 0; iteration < 3; iteration++) {
            first_pcm_hash = 0;
            input.position = 0;
            source.seek = iteration == 0 ? NULL : media_fixture_seek;
            source.tell = iteration == 0 ? NULL : media_fixture_tell;
            options.backend = iteration == 0 ? PMEDIA_BACKEND_AUTO : PMEDIA_BACKEND_SOFT;
            memset(&sink, 0, sizeof(sink));
            sink.channels = 1;
            sink.sample_rate = rate;
            sink.amr_frame_samples = frame_samples;
            result = pm_open(&source, &options, &output, &session);
            if (result != PMEDIA_OK || pm_get_backend(session) != PMEDIA_BACKEND_SOFT ||
                input.position != bytes) goto fail;
            memset(&info, 0, sizeof(info));
            info.size = sizeof(info);
            if (pm_get_stream_info(session, &info) != PMEDIA_OK || info.has_video || !info.has_audio ||
                info.container != PMEDIA_CONTAINER_AMR || info.audio_codec != codec ||
                info.channels != 1 || info.sample_rate != rate || pm_pause(session) != PMEDIA_OK ||
                pm_pump(session, 0, 2000) != PMEDIA_OK || sink.events.blocks || sink.frames ||
                pm_resume(session) != PMEDIA_OK) goto fail;
            for (pass = 0; pass < 2; pass++) {
                if (pass == 0) {
                    sink.audio_callback_result = PMEDIA_CALLBACK_STOP;
                    start = GetTickCount();
                    while (sink.events.blocks == 0 && GetTickCount() - start < 5000) {
                        if (pm_pump(session, 0, 2000) != PMEDIA_OK) goto fail;
                    }
                    if (sink.events.blocks != 1 || pm_pump(session, 0, 2000) != PMEDIA_OK ||
                        sink.events.blocks != 1) goto fail;
                    sink.audio_callback_result = PMEDIA_OK;
                    if (pm_resume(session) != PMEDIA_OK) goto fail;
                }
                result = media_contract_drain(session);
                if (sink.assertion[0] && progress != NULL) progress(sink.assertion);
                _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                          "AMR drain: case=%d iteration=%d pass=%d ok=%d blocks=%d samples=%d energy=%lu crossings=%d errors=%d eof=%d",
                          test, iteration, pass, result, sink.events.blocks, sink.events.samples,
                          sink.audio_magnitude, sink.amr_zero_crossings, sink.events.errors, sink.events.eof_events);
                g_media_compressed_error = g_media_compressed_detail;
                if (progress != NULL) progress(g_media_compressed_error);
                /* Independent desktop decode: energy ~1.97M/3.23M, tail crossings 87/70.
                 * Allow fixed float-to-S16/decoder rounding, not silent or wrong-rate PCM. */
                if (!result || sink.frames || sink.events.blocks != expected_blocks ||
                    sink.events.samples != expected_blocks * frame_samples ||
                    sink.audio_magnitude < (test == 0 ? 1750000UL : 2900000UL) ||
                    sink.audio_magnitude > (test == 0 ? 2160000UL : 3550000UL) ||
                    sink.amr_zero_crossings < (test == 0 ? 70 : 60) ||
                    sink.amr_zero_crossings > (test == 0 ? 100 : 80) ||
                    sink.events.errors || sink.events.error_callbacks || sink.events.eof_events != 1 ||
                    pm_pump(session, 0, 2000) != PMEDIA_EOF || sink.events.eof_events != 1) goto fail;
                if (pass == 0) {
                    first_pcm_hash = sink.amr_pcm_hash;
                    g_media_compressed_error = "AMR seek zero after EOF";
                    if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
                    memset(&sink, 0, sizeof(sink));
                    sink.channels = 1;
                    sink.sample_rate = rate;
                    sink.amr_frame_samples = frame_samples;
                } else if (sink.amr_pcm_hash != first_pcm_hash) {
                    g_media_compressed_error = "AMR seek replay PCM differs from fresh decoder";
                    goto fail;
                }
            }
            if (pm_stop(session) != PMEDIA_OK || pm_pump(session, 0, 2000) != PMEDIA_ERROR_STATE ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
        g_media_compressed_error = "AMR negative audio callback propagates";
        if (progress != NULL) progress(g_media_compressed_error);
        input.position = 0;
        memset(&sink, 0, sizeof(sink));
        sink.channels = 1;
        sink.sample_rate = rate;
        sink.amr_frame_samples = frame_samples;
        sink.audio_callback_result = -1;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
        start = GetTickCount();
        result = PMEDIA_OK;
        while (result == PMEDIA_OK && GetTickCount() - start < 5000)
            result = pm_pump(session, 0, 2000);
        if (result != PMEDIA_ERROR_CALLBACK || sink.events.blocks != 1 || sink.frames ||
            sink.events.last_error != PMEDIA_ERROR_CALLBACK || sink.events.error_callbacks != 1 ||
            pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
        g_media_compressed_error = "truncated AMR header: unchanged probe and no output";
        if (progress != NULL) progress(g_media_compressed_error);
        input.position = 0;
        input.bytes = 4;
        memset(&sink, 0, sizeof(sink));
        memset(&probe, 0xa5, sizeof(probe));
        probe.size = sizeof(probe);
        unchanged = probe;
        if (pm_probe(&source, &probe) != PMEDIA_ERROR_FORMAT || input.position != 0 ||
            memcmp(&probe, &unchanged, sizeof(probe)) ||
            pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_FORMAT || session != NULL ||
            sink.events.last_error != PMEDIA_ERROR_FORMAT || sink.events.error_callbacks != 1 ||
            sink.frames || sink.events.blocks) goto fail;
        free(data);
        data = NULL;
    }
    g_media_compressed_error = "AMR contract passed";
    return TRUE;

fail:
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    return FALSE;
}

BOOL test1333_media_mjpeg_mp3_contract(void (*progress)(const char *))
{
    static const WCHAR *names[] = { L"mjpeg-mp3.avi", L"mp3-mono.mp3" };
    media_fixture_source input;
    media_compressed_sink sink;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_probe_info probe;
    pm_probe_info unchanged;
    pm_stream_info info;
    pm_session session;
    unsigned char *data;
    int bytes;
    int test;
    int pass;
    int iteration;
    int result;
    int expected_samples;
    DWORD start;

    session = NULL;
    data = NULL;
    for (test = 0; test < 2; test++) {
        g_media_compressed_error = test == 0 ? "AVI MJPEG full-range + MP3 stereo" :
                                              "raw MP3 44.1k mono and gapless sample count";
        if (progress != NULL) progress(g_media_compressed_error);
        data = media_compressed_load(names[test], &bytes);
        if (data == NULL) goto fail;
        media_compressed_init(&input, &sink, &source, &output, &options);
        input.data = data;
        input.bytes = bytes;
        input.read_chunk = 7;
        input.position = 1;
        memset(&probe, 0, sizeof(probe));
        probe.size = sizeof(probe);
        result = pm_probe(&source, &probe);
        if (progress != NULL) progress(result == PMEDIA_OK ? "probe OK" : "probe failed");
        if (result != PMEDIA_OK || input.position != 1 ||
            probe.stream.container != (test == 0 ? PMEDIA_CONTAINER_AVI : PMEDIA_CONTAINER_RAW) ||
            probe.stream.has_video != (test == 0) || !probe.stream.has_audio ||
            probe.stream.audio_codec != PMEDIA_CODEC_MP3 ||
            probe.stream.channels != (test == 0 ? 2 : 1) ||
            probe.stream.sample_rate != (test == 0 ? 48000 : 44100) ||
            (test == 0 && (probe.stream.video_codec != PMEDIA_CODEC_MJPEG ||
             probe.stream.width != 320 || probe.stream.height != 240))) goto fail;
        for (iteration = 0; iteration < 3; iteration++) {
            input.position = 0;
            source.seek = iteration == 0 ? NULL : media_fixture_seek;
            source.tell = iteration == 0 ? NULL : media_fixture_tell;
            options.backend = test == 0 ? PMEDIA_BACKEND_AUTO : PMEDIA_BACKEND_SOFT;
            memset(&sink, 0, sizeof(sink));
            sink.width = 320;
            sink.height = 240;
            sink.channels = test == 0 ? 2 : 1;
            sink.full_range = test == 0;
            /* Pinned AVI mux has a zero-length slot after its first frame. */
            sink.video_gap_us = test == 0 ? 200000 : 0;
            sink.sample_rate = test == 0 ? 48000 : 44100;
            result = pm_open(&source, &options, &output, &session);
            if (result != PMEDIA_OK || pm_get_backend(session) != PMEDIA_BACKEND_SOFT ||
                input.position != bytes) goto fail;
            memset(&info, 0, sizeof(info));
            info.size = sizeof(info);
            if (pm_get_stream_info(session, &info) != PMEDIA_OK ||
                info.container != probe.stream.container ||
                info.audio_codec != PMEDIA_CODEC_MP3 || info.sample_rate != sink.sample_rate ||
                info.channels != sink.channels || pm_pause(session) != PMEDIA_OK ||
                pm_pump(session, 0, 2000) != PMEDIA_OK || sink.events.blocks != 0 ||
                sink.frames != 0 || pm_resume(session) != PMEDIA_OK) goto fail;
            for (pass = 0; pass < 2; pass++) {
                if (test == 1 && pass == 0) {
                    sink.audio_callback_result = PMEDIA_CALLBACK_STOP;
                    start = GetTickCount();
                    while (sink.events.blocks == 0 && GetTickCount() - start < 5000) {
                        if (pm_pump(session, 0, 2000) != PMEDIA_OK) goto fail;
                    }
                    if (sink.events.blocks != 1 || pm_pump(session, 0, 2000) != PMEDIA_OK ||
                        sink.events.blocks != 1) goto fail;
                    sink.audio_callback_result = PMEDIA_OK;
                    if (pm_resume(session) != PMEDIA_OK) goto fail;
                }
                result = media_contract_drain(session);
                if (sink.assertion[0] != '\0' && progress != NULL) progress(sink.assertion);
                _snprintf(g_media_compressed_detail, sizeof(g_media_compressed_detail),
                          "MJPEG/MP3 drain: case=%d iteration=%d pass=%d ok=%d frames=%d samples=%d energy=%lu errors=%d eof=%d",
                          test, iteration, pass, result, sink.frames, sink.events.samples,
                          sink.audio_magnitude, sink.events.errors, sink.events.eof_events);
                g_media_compressed_error = g_media_compressed_detail;
                if (progress != NULL) progress(g_media_compressed_error);
                expected_samples = test == 0 ? 29952 : 26460;
                if (!result || sink.events.errors || sink.events.error_callbacks ||
                    sink.frames != (test == 0 ? 3 : 0) || sink.events.samples != expected_samples ||
                    sink.audio_magnitude < 1000000 || sink.events.eof_events != 1 ||
                    pm_pump(session, 0, 2000) != PMEDIA_EOF || sink.events.eof_events != 1) goto fail;
                if (pass == 0) {
                    if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
                    memset(&sink, 0, sizeof(sink));
                    sink.width = 320;
                    sink.height = 240;
                    sink.channels = test == 0 ? 2 : 1;
                    sink.full_range = test == 0;
                    sink.video_gap_us = test == 0 ? 200000 : 0;
                    sink.sample_rate = test == 0 ? 48000 : 44100;
                }
            }
            if (pm_stop(session) != PMEDIA_OK ||
                pm_pump(session, 0, 2000) != PMEDIA_ERROR_STATE ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
        g_media_compressed_error = "reject truncated AVI/MP3 header without output";
        if (progress != NULL) progress(g_media_compressed_error);
        input.position = 0;
        input.bytes = 8;
        memset(&sink, 0, sizeof(sink));
        if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_FORMAT ||
            session != NULL || sink.events.error_callbacks != 1 ||
            sink.events.last_error != PMEDIA_ERROR_FORMAT || sink.frames || sink.events.blocks) goto fail;
        free(data);
        data = NULL;
    }
    g_media_compressed_error = "reject MJPEG 4:2:2 and application dimension limit";
    if (progress != NULL) progress(g_media_compressed_error);
    data = media_compressed_load(L"mjpeg422.avi", &bytes);
    if (data == NULL) goto fail;
    media_compressed_init(&input, &sink, &source, &output, &options);
    input.data = data;
    input.bytes = bytes;
    memset(&probe, 0xa5, sizeof(probe));
    probe.size = sizeof(probe);
    unchanged = probe;
    if (pm_probe(&source, &probe) != PMEDIA_ERROR_UNSUPPORTED ||
        memcmp(&probe, &unchanged, sizeof(probe)) != 0 ||
        pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_UNSUPPORTED ||
        session != NULL || sink.events.error_callbacks != 1 || sink.frames || sink.events.blocks) goto fail;
    free(data);
    data = media_compressed_load(names[0], &bytes);
    if (data == NULL) goto fail;
    media_compressed_init(&input, &sink, &source, &output, &options);
    input.data = data;
    input.bytes = bytes;
    options.max_video_width = 160;
    options.max_video_height = 120;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_ERROR_LIMIT ||
        session != NULL || sink.events.last_error != PMEDIA_ERROR_LIMIT ||
        sink.events.error_callbacks != 1 || sink.frames || sink.events.blocks) goto fail;
    free(data);
    g_media_compressed_error = "MJPEG/MP3 contract passed";
    return TRUE;

fail:
    if (session != NULL) pm_close(session);
    if (data != NULL) free(data);
    return FALSE;
}

static unsigned long media_mp4_be32(const unsigned char *p)
{
    return ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16) |
           ((unsigned long)p[2] << 8) | (unsigned long)p[3];
}

static void media_mp4_put32(unsigned char *p, unsigned long value)
{
    p[0] = (unsigned char)((value >> 24) & 0xff);
    p[1] = (unsigned char)((value >> 16) & 0xff);
    p[2] = (unsigned char)((value >> 8) & 0xff);
    p[3] = (unsigned char)(value & 0xff);
}

static BOOL media_mp4_find_box(const unsigned char *buf, int start, int end,
                               const char tag[4], int *out_off, int *out_size)
{
    int pos;
    unsigned long size;

    pos = start;
    while (pos + 8 <= end) {
        size = media_mp4_be32(buf + pos);
        if (size < 8 || size > (unsigned long)(end - pos)) return FALSE;
        if (memcmp(buf + pos + 4, tag, 4) == 0) {
            *out_off = pos;
            *out_size = (int)size;
            return TRUE;
        }
        pos += (int)size;
    }
    return FALSE;
}

static BOOL media_mp4_find_video_tables(const unsigned char *buf, int bytes,
                                        int *out_stsz, int *out_stco,
                                        int *out_mdat, int *out_mdat_size)
{
    int moov_off, moov_sz;
    int pos, moov_end;
    unsigned long size;
    int mdia_off, mdia_sz;
    int hdlr_off, hdlr_sz;
    int minf_off, minf_sz;
    int stbl_off, stbl_sz;
    int stsz_off, stsz_sz;
    int stco_off, stco_sz;

    if (!media_mp4_find_box(buf, 0, bytes, "moov", &moov_off, &moov_sz)) return FALSE;
    if (!media_mp4_find_box(buf, 0, bytes, "mdat", out_mdat, out_mdat_size)) return FALSE;
    pos = moov_off + 8;
    moov_end = moov_off + moov_sz;
    while (pos + 8 <= moov_end) {
        size = media_mp4_be32(buf + pos);
        if (size < 8 || size > (unsigned long)(moov_end - pos)) return FALSE;
        if (memcmp(buf + pos + 4, "trak", 4) == 0) {
            if (media_mp4_find_box(buf, pos + 8, pos + (int)size, "mdia", &mdia_off, &mdia_sz) &&
                media_mp4_find_box(buf, mdia_off + 8, mdia_off + mdia_sz, "hdlr", &hdlr_off, &hdlr_sz) &&
                hdlr_sz >= 20 && memcmp(buf + hdlr_off + 16, "vide", 4) == 0 &&
                media_mp4_find_box(buf, mdia_off + 8, mdia_off + mdia_sz, "minf", &minf_off, &minf_sz) &&
                media_mp4_find_box(buf, minf_off + 8, minf_off + minf_sz, "stbl", &stbl_off, &stbl_sz) &&
                media_mp4_find_box(buf, stbl_off + 8, stbl_off + stbl_sz, "stsz", &stsz_off, &stsz_sz) &&
                media_mp4_find_box(buf, stbl_off + 8, stbl_off + stbl_sz, "stco", &stco_off, &stco_sz)) {
                *out_stsz = stsz_off;
                *out_stco = stco_off;
                return TRUE;
            }
        }
        pos += (int)size;
    }
    return FALSE;
}

static BOOL media_mp4_verify_prefix(const media_av_reference *got,
                                    const media_av_reference *ref,
                                    int expected_videos,
                                    int expected_audios_min,
                                    int expected_audios_max)
{
    int i;

    if (got->videos != expected_videos) return FALSE;
    if (got->audios < expected_audios_min || got->audios > expected_audios_max) return FALSE;
    for (i = 0; i < expected_videos; i++) {
        if (got->video[i].width != ref->video[i].width ||
            got->video[i].height != ref->video[i].height ||
            got->video[i].pts_us != ref->video[i].pts_us ||
            got->video[i].duration_us != ref->video[i].duration_us ||
            got->video[i].flags != ref->video[i].flags ||
            got->video_hash[i] != ref->video_hash[i]) return FALSE;
    }
    for (i = 0; i < got->audios; i++) {
        if (got->audio[i].pts_us != ref->audio[i].pts_us ||
            got->audio[i].duration_us != ref->audio[i].duration_us) return FALSE;
    }
    if (got->bytes > ref->bytes) return FALSE;
    if (got->bytes > 0 && memcmp(got->pcm, ref->pcm, (size_t)got->bytes) != 0) return FALSE;
    return TRUE;
}

static BOOL media_mp4_verify_terminal(pm_session session, const media_av_sink *sink,
                                      const char *expected_error, pm_position maximum)
{
    if (sink->events.errors || sink->events.eof_events ||
        sink->events.error_callbacks != 1 || sink->events.error_events != 1 ||
        sink->events.last_error != PMEDIA_ERROR_FORMAT ||
        strcmp(pm_last_error(session), expected_error) != 0 ||
        pm_pump(session, maximum, 0) != PMEDIA_ERROR_STATE ||
        pm_pause(session) != PMEDIA_ERROR_STATE ||
        pm_resume(session) != PMEDIA_ERROR_STATE ||
        pm_seek(session, 0) != PMEDIA_ERROR_STATE ||
        sink->events.error_callbacks != 1 || sink->events.error_events != 1 ||
        pm_stop(session) != PMEDIA_OK || pm_stop(session) != PMEDIA_OK ||
        sink->events.stopped_events != 1) return FALSE;
    return TRUE;
}

BOOL test1387_media_mp4_nal_truncation_contract(void (*progress)(const char *))
{
    static const char *case_names[10] = {
        "zero-nal-length", "overlong-nal-length", "trailing-partial-length",
        "short-sample-lt-prefix", "truncated-slice-in-valid-nal",
        "truncated-mdat-mid-sample", "truncated-mdat-at-sample-boundary",
        "truncated-mdat-before-sample", "first-sample-zero-nal-length",
        "first-sample-overlong-nal-length"
    };
    static const char *case_errors[10] = {
        "MP4 H.264 NAL length framing is invalid",
        "MP4 H.264 NAL length framing is invalid",
        "MP4 H.264 NAL length framing is invalid",
        "MP4 H.264 NAL length framing is invalid",
        "MP4 H.264 sample decoding failed",
        "MP4 H.264 sample is truncated or corrupt",
        "MP4 H.264 sample is truncated",
        "MP4 H.264 sample is truncated",
        "MP4 H.264 NAL length framing is invalid",
        "MP4 H.264 NAL length framing is invalid"
    };
    static const char *vga_names[3] = {
        "vga-truncated-at-sample2", "vga-truncated-mid-sample2", "vga-zero-nal-sample2"
    };
    static const char *vga_errors[3] = {
        "MP4 H.264 sample is truncated",
        "MP4 H.264 sample is truncated or corrupt",
        "MP4 H.264 NAL length framing is invalid"
    };
    media_fixture_source input;
    media_av_sink sink;
    media_av_reference *ref;
    media_av_reference *got;
    media_av_reference *vga_ref;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_session session;
    unsigned char *base_data;
    unsigned char *relocated;
    unsigned char *work;
    unsigned char *vga_data;
    int base_bytes;
    int relocated_bytes;
    int work_bytes;
    int vga_bytes;
    int stsz_off, stco_off, mdat_off, mdat_sz;
    int vga_stsz, vga_stco, vga_mdat, vga_mdat_sz;
    int s0_off, s0_sz, s2_off, s2_sz;
    int vga_s0_sz, vga_s1_sz, vga_s2_off, vga_s2_sz;
    pm_position maximum, clock_base, pts, previous;
    int test, mode, seekable, pass, i, result, offers;
    int expected_videos, min_audios, max_audios;
    char phase[224];

    session = NULL;
    base_data = NULL;
    relocated = NULL;
    work = NULL;
    vga_data = NULL;
    ref = (media_av_reference *)calloc(1, sizeof(*ref));
    got = (media_av_reference *)calloc(1, sizeof(*got));
    vga_ref = (media_av_reference *)calloc(1, sizeof(*vga_ref));
    memset(&sink, 0, sizeof(sink));
    if (ref == NULL || got == NULL || vga_ref == NULL) goto fail;
    maximum = (((pm_position)0x7fffffff) << 32) | (pm_position)0xffffffffUL;
    media_contract_init(&input, &sink.events, &source, &output, &options);
    output.video = media_av_video;
    output.audio = media_av_audio;
    output.error = media_compressed_error;

    g_media_compressed_error = "load baseline-aac.mp4 and capture reference";
    if (progress != NULL) progress(g_media_compressed_error);
    base_data = media_compressed_load(L"baseline-aac.mp4", &base_bytes);
    if (base_data == NULL ||
        !media_mp4_find_video_tables(base_data, base_bytes, &stsz_off, &stco_off, &mdat_off, &mdat_sz)) goto fail;
    if (media_mp4_be32(base_data + stsz_off + 16) != 3 ||
        media_mp4_be32(base_data + stco_off + 12) != 3) goto fail;
    s0_sz = (int)media_mp4_be32(base_data + stsz_off + 20);
    s2_sz = (int)media_mp4_be32(base_data + stsz_off + 28);
    s0_off = (int)media_mp4_be32(base_data + stco_off + 16);
    s2_off = (int)media_mp4_be32(base_data + stco_off + 24);
    if (s0_sz < 16 || s2_sz < 11 || s0_off + s0_sz > base_bytes || s2_off + s2_sz > base_bytes) goto fail;

    input.data = base_data;
    input.bytes = base_bytes;
    input.position = input.read_mode = 0;
    input.read_chunk = 7;
    source.seek = media_fixture_seek;
    source.tell = media_fixture_tell;
    options.flags = 0;
    sink.reference = ref;
    sink.capture = 1;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_OK || input.position != base_bytes) goto fail;
    result = PMEDIA_OK;
    for (i = 0; i < 3000 && result == PMEDIA_OK; i++) result = pm_pump(session, 0, 2000);
    if (result != PMEDIA_EOF || ref->videos != 3 || ref->audios != 29 ||
        sink.events.errors || sink.events.eof_events != 1 || pm_close(session) != PMEDIA_OK) goto fail;
    session = NULL;

    /* Relocate video sample[2] to the end of mdat so complete control and tail
     * truncation keep all 30 audio samples completely intact. */
    relocated_bytes = base_bytes + s2_sz;
    relocated = (unsigned char *)malloc((size_t)(relocated_bytes + 16));
    work = (unsigned char *)malloc((size_t)(relocated_bytes + 16));
    if (relocated == NULL || work == NULL) goto fail;
    memcpy(relocated, base_data, (size_t)base_bytes);
    memcpy(relocated + base_bytes, base_data + s2_off, (size_t)s2_sz);
    media_mp4_put32(relocated + mdat_off, (unsigned long)(mdat_sz + s2_sz));
    media_mp4_put32(relocated + stco_off + 24, (unsigned long)base_bytes);

    g_media_compressed_error = "complete relocated MP4 boundary control (default + scheduled + rewind)";
    if (progress != NULL) progress(g_media_compressed_error);
    input.data = relocated;
    input.bytes = relocated_bytes;
    input.position = input.read_mode = 0;
    options.flags = 0;
    memset(got, 0, sizeof(*got));
    memset(&sink, 0, sizeof(sink));
    sink.reference = got;
    sink.capture = 1;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_OK || input.position != relocated_bytes) goto fail;
    input.read_mode = 2;
    for (pass = 0; pass < 2; pass++) {
        if (pass) {
            if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
            memset(got, 0, sizeof(*got));
            memset(&sink, 0, sizeof(sink));
            sink.reference = got;
            sink.capture = 1;
        }
        result = PMEDIA_OK;
        for (i = 0; i < 3000 && result == PMEDIA_OK; i++) result = pm_pump(session, 0, 2000);
        if (result != PMEDIA_EOF || pm_pump(session, 0, 0) != PMEDIA_EOF ||
            sink.events.eof_events != 1 || sink.events.error_callbacks ||
            !media_mp4_verify_prefix(got, ref, 3, 29, 29)) goto fail;
    }
    if (pm_close(session) != PMEDIA_OK) goto fail;
    session = NULL;

    for (seekable = 0; seekable < 2; seekable++) {
        input.position = input.read_mode = 0;
        source.seek = seekable ? media_fixture_seek : NULL;
        source.tell = seekable ? media_fixture_tell : NULL;
        options.flags = PMEDIA_OPEN_SCHEDULE_AV;
        memset(&sink, 0, sizeof(sink));
        sink.reference = ref;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK || input.position != relocated_bytes) goto fail;
        input.read_mode = 2;
        for (pass = 0; pass < 2; pass++) {
            if (pass) {
                if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
                memset(&sink, 0, sizeof(sink));
                sink.reference = ref;
            }
            clock_base = pass ? maximum - 2000000 : 5000000;
            previous = 0;
            for (i = 0; i < 32; i++) {
                pts = sink.audios < 29 && (sink.videos == 3 ||
                      ref->audio[sink.audios].pts_us <= ref->video[sink.videos].pts_us) ?
                      ref->audio[sink.audios].pts_us : ref->video[sink.videos].pts_us;
                offers = sink.offers;
                if (pts > previous && (media_av_pump(session, &sink, clock_base + pts - 1) != PMEDIA_WOULD_BLOCK ||
                    sink.offers != offers)) goto fail;
                if (media_av_pump(session, &sink, clock_base + pts) != PMEDIA_OK ||
                    sink.offers != offers + 1 || sink.events.errors || sink.events.eof_events) goto fail;
                previous = pts;
            }
            if (media_av_pump(session, &sink, maximum) != PMEDIA_EOF ||
                media_av_pump(session, &sink, maximum) != PMEDIA_EOF ||
                sink.events.eof_events != 1 || sink.events.error_callbacks ||
                sink.videos != 3 || sink.audios != 29 || sink.bytes != ref->bytes) goto fail;
        }
        if (pm_stop(session) != PMEDIA_OK || pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
    }

    for (test = 0; test < 10; test++) {
        if (test < 5 || test >= 8) {
            memcpy(work, base_data, (size_t)base_bytes);
            work_bytes = base_bytes;
        } else {
            memcpy(work, relocated, (size_t)relocated_bytes);
            work_bytes = relocated_bytes;
        }
        if (test == 0) {
            media_mp4_put32(work + s2_off, 0);
        } else if (test == 1) {
            media_mp4_put32(work + s2_off, (unsigned long)(s2_sz - 4 + 1));
        } else if (test == 2) {
            media_mp4_put32(work + s2_off, (unsigned long)(s2_sz - 4 - 2));
        } else if (test == 3) {
            media_mp4_put32(work + stsz_off + 28, 2);
        } else if (test == 4) {
            media_mp4_put32(work + stsz_off + 28, 7);
            media_mp4_put32(work + s2_off, 3);
        } else if (test == 5) {
            work_bytes = base_bytes + 7;
        } else if (test == 6) {
            work_bytes = base_bytes;
        } else if (test == 7) {
            media_mp4_put32(work + mdat_off, (unsigned long)(mdat_sz + 4 + s2_sz));
            media_mp4_put32(work + stco_off + 24, (unsigned long)(base_bytes + 4));
            work_bytes = base_bytes;
        } else if (test == 8) {
            media_mp4_put32(work + s0_off, 0);
        } else if (test == 9) {
            media_mp4_put32(work + s0_off, (unsigned long)(s0_sz - 4 + 1));
        }
        expected_videos = test >= 8 ? 0 : 2;
        for (mode = 0; mode < 3; mode++) {
            seekable = mode == 1 ? 0 : 1;
            input.data = work;
            input.bytes = work_bytes;
            input.position = input.read_mode = 0;
            input.read_chunk = 7;
            source.seek = seekable ? media_fixture_seek : NULL;
            source.tell = seekable ? media_fixture_tell : NULL;
            options.flags = mode == 0 ? 0 : PMEDIA_OPEN_SCHEDULE_AV;
            memset(got, 0, sizeof(*got));
            memset(&sink, 0, sizeof(sink));
            sink.reference = mode == 0 ? got : ref;
            sink.capture = mode == 0 ? 1 : 0;
            _snprintf(phase, sizeof(phase), "mp4 boundary case=%d(%s) mode=%d", test, case_names[test], mode);
            g_media_compressed_error = case_names[test];
            if (progress != NULL) progress(phase);
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK || input.position != work_bytes) goto fail;
            input.read_mode = 2;
            result = PMEDIA_OK;
            if (mode == 0) {
                for (i = 0; i < 3000 && result == PMEDIA_OK; i++) result = pm_pump(session, 0, 2000);
                min_audios = test >= 8 ? 0 : (test >= 5 && test <= 7 ? 29 : 18);
                max_audios = test >= 8 ? 1 : 29;
            } else {
                result = media_av_pump(session, &sink, 0);
                for (i = 0; i < 200 && result == PMEDIA_OK; i++) result = media_av_pump(session, &sink, maximum);
                min_audios = test >= 8 ? 0 : 10;
                max_audios = test >= 8 ? 0 : 10;
            }
            _snprintf(phase, sizeof(phase), "observed case=%s mode=%d rc=%d v=%d a=%d err=%s",
                      case_names[test], mode, result, sink.videos, sink.audios, pm_last_error(session));
            phase[sizeof(phase) - 1] = '\0';
            if (progress != NULL) progress(phase);
            if (result != PMEDIA_ERROR_FORMAT ||
                !media_mp4_verify_terminal(session, &sink, case_errors[test], maximum)) goto fail;
            if (mode == 0) {
                if (!media_mp4_verify_prefix(got, ref, expected_videos, min_audios, max_audios)) goto fail;
            } else {
                if (sink.videos != expected_videos || sink.audios < min_audios || sink.audios > max_audios ||
                    sink.bytes != sink.audios * 4096) goto fail;
            }
            if (pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
    }

    /* Video-only B-frame MP4 (main-vga.mp4): valid complete control vs tail
     * truncation and zero NAL length in default and scheduled-video modes. */
    g_media_compressed_error = "main-vga.mp4 complete control and truncation boundaries";
    if (progress != NULL) progress(g_media_compressed_error);
    vga_data = media_compressed_load(L"main-vga.mp4", &vga_bytes);
    if (vga_data == NULL ||
        !media_mp4_find_video_tables(vga_data, vga_bytes, &vga_stsz, &vga_stco, &vga_mdat, &vga_mdat_sz)) goto fail;
    vga_s0_sz = (int)media_mp4_be32(vga_data + vga_stsz + 20);
    vga_s1_sz = (int)media_mp4_be32(vga_data + vga_stsz + 24);
    vga_s2_sz = (int)media_mp4_be32(vga_data + vga_stsz + 28);
    vga_s2_off = (int)media_mp4_be32(vga_data + vga_stco + 16) + vga_s0_sz + vga_s1_sz;
    if (vga_s2_off + vga_s2_sz != vga_bytes || vga_s2_sz < 12) goto fail;

    output.audio = NULL;
    for (mode = 0; mode < 2; mode++) {
        input.data = vga_data;
        input.bytes = vga_bytes;
        input.position = input.read_mode = 0;
        source.seek = media_fixture_seek;
        source.tell = media_fixture_tell;
        options.flags = mode == 0 ? 0 : PMEDIA_OPEN_SCHEDULE_VIDEO;
        memset(mode == 0 ? vga_ref : got, 0, sizeof(*got));
        memset(&sink, 0, sizeof(sink));
        sink.reference = mode == 0 ? vga_ref : got;
        sink.capture = 1;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
        input.read_mode = 2;
        result = PMEDIA_OK;
        for (i = 0; i < 1000 && (result == PMEDIA_OK || result == PMEDIA_WOULD_BLOCK); i++) {
            result = pm_pump(session, mode == 0 ? 0 : (pm_position)i * 200000, 2000);
        }
        if (result != PMEDIA_EOF || sink.videos != 3 || sink.events.eof_events != 1 ||
            sink.events.error_callbacks || (mode == 1 && !media_mp4_verify_prefix(got, vga_ref, 3, 0, 0)) ||
            pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
    }

    for (test = 0; test < 3; test++) {
        memcpy(work, vga_data, (size_t)vga_bytes);
        work_bytes = test == 0 ? vga_s2_off : (test == 1 ? vga_s2_off + 8 : vga_bytes);
        if (test == 2) media_mp4_put32(work + vga_s2_off, 0);
        for (mode = 0; mode < 2; mode++) {
            input.data = work;
            input.bytes = work_bytes;
            input.position = input.read_mode = 0;
            source.seek = mode == 0 ? media_fixture_seek : NULL;
            source.tell = mode == 0 ? media_fixture_tell : NULL;
            options.flags = mode == 0 ? 0 : PMEDIA_OPEN_SCHEDULE_VIDEO;
            memset(got, 0, sizeof(*got));
            memset(&sink, 0, sizeof(sink));
            sink.reference = got;
            sink.capture = 1;
            _snprintf(phase, sizeof(phase), "vga boundary case=%s mode=%d", vga_names[test], mode);
            g_media_compressed_error = vga_names[test];
            if (progress != NULL) progress(phase);
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
            input.read_mode = 2;
            result = PMEDIA_OK;
            for (i = 0; i < 1000 && (result == PMEDIA_OK || result == PMEDIA_WOULD_BLOCK); i++) {
                result = pm_pump(session, mode == 0 ? 0 : (pm_position)i * 200000, 2000);
            }
            _snprintf(phase, sizeof(phase), "observed vga=%s mode=%d rc=%d v=%d err=%s",
                      vga_names[test], mode, result, sink.videos, pm_last_error(session));
            phase[sizeof(phase) - 1] = '\0';
            if (progress != NULL) progress(phase);
            if (result != PMEDIA_ERROR_FORMAT ||
                !media_mp4_verify_terminal(session, &sink, vga_errors[test], maximum) ||
                got->videos > 1 ||
                !media_mp4_verify_prefix(got, vga_ref, got->videos, 0, 0) ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
    }

    free(vga_data);
    free(work);
    free(relocated);
    free(base_data);
    free(vga_ref);
    free(got);
    free(ref);
    g_media_compressed_error = "MP4 bad NAL length and truncated sample boundary contract passed";
    if (progress != NULL) progress(g_media_compressed_error);
    return TRUE;

fail:
    _snprintf(phase, sizeof(phase), "mp4 nal/truncation failure: video=%d audio=%d err=%s",
              sink.videos, sink.audios, session == NULL ? "no session" : pm_last_error(session));
    phase[sizeof(phase) - 1] = '\0';
    if (progress != NULL) progress(phase);
    if (session != NULL) pm_close(session);
    if (vga_data != NULL) free(vga_data);
    if (work != NULL) free(work);
    if (relocated != NULL) free(relocated);
    if (base_data != NULL) free(base_data);
    if (vga_ref != NULL) free(vga_ref);
    if (got != NULL) free(got);
    if (ref != NULL) free(ref);
    return FALSE;
}

static BOOL media_mp4_find_track_tables(const unsigned char *buf, int bytes,
                                        const char hdlr_tag[4],
                                        int *out_trak, int *out_mdia,
                                        int *out_minf, int *out_stbl,
                                        int *out_stsz, int *out_stco)
{
    int moov_off, moov_sz;
    int pos, moov_end;
    unsigned long size;
    int mdia_off, mdia_sz;
    int hdlr_off, hdlr_sz;
    int minf_off, minf_sz;
    int stbl_off, stbl_sz;
    int stsz_off, stsz_sz;
    int stco_off, stco_sz;

    if (!media_mp4_find_box(buf, 0, bytes, "moov", &moov_off, &moov_sz)) return FALSE;
    pos = moov_off + 8;
    moov_end = moov_off + moov_sz;
    while (pos + 8 <= moov_end) {
        size = media_mp4_be32(buf + pos);
        if (size < 8 || size > (unsigned long)(moov_end - pos)) return FALSE;
        if (memcmp(buf + pos + 4, "trak", 4) == 0) {
            if (media_mp4_find_box(buf, pos + 8, pos + (int)size, "mdia", &mdia_off, &mdia_sz) &&
                media_mp4_find_box(buf, mdia_off + 8, mdia_off + mdia_sz, "hdlr", &hdlr_off, &hdlr_sz) &&
                hdlr_sz >= 20 && memcmp(buf + hdlr_off + 16, hdlr_tag, 4) == 0 &&
                media_mp4_find_box(buf, mdia_off + 8, mdia_off + mdia_sz, "minf", &minf_off, &minf_sz) &&
                media_mp4_find_box(buf, minf_off + 8, minf_off + minf_sz, "stbl", &stbl_off, &stbl_sz) &&
                media_mp4_find_box(buf, stbl_off + 8, stbl_off + stbl_sz, "stsz", &stsz_off, &stsz_sz) &&
                media_mp4_find_box(buf, stbl_off + 8, stbl_off + stbl_sz, "stco", &stco_off, &stco_sz)) {
                if (out_trak != NULL) *out_trak = pos;
                if (out_mdia != NULL) *out_mdia = mdia_off;
                if (out_minf != NULL) *out_minf = minf_off;
                if (out_stbl != NULL) *out_stbl = stbl_off;
                if (out_stsz != NULL) *out_stsz = stsz_off;
                if (out_stco != NULL) *out_stco = stco_off;
                return TRUE;
            }
        }
        pos += (int)size;
    }
    return FALSE;
}

static BOOL media_mp4_insert_audio_ctts(const unsigned char *base, int base_bytes,
                                        const int *counts, const int *offsets, int entry_count,
                                        unsigned char *out, int out_cap, int *out_bytes)
{
    int moov_off, moov_sz;
    int v_trak, v_mdia, v_minf, v_stbl, v_stsz, v_stco;
    int a_trak, a_mdia, a_minf, a_stbl, a_stsz, a_stco;
    int stbl_sz, insert_at, ctts_sz;
    int v_cnt, a_cnt, i;
    int stco_pos;

    if (!media_mp4_find_box(base, 0, base_bytes, "moov", &moov_off, &moov_sz)) return FALSE;
    if (!media_mp4_find_track_tables(base, base_bytes, "vide",
            &v_trak, &v_mdia, &v_minf, &v_stbl, &v_stsz, &v_stco)) return FALSE;
    if (!media_mp4_find_track_tables(base, base_bytes, "soun",
            &a_trak, &a_mdia, &a_minf, &a_stbl, &a_stsz, &a_stco)) return FALSE;
    stbl_sz = (int)media_mp4_be32(base + a_stbl);
    insert_at = a_stbl + stbl_sz;
    ctts_sz = 16 + entry_count * 8;
    if (base_bytes + ctts_sz > out_cap || insert_at > base_bytes) return FALSE;

    memcpy(out, base, (size_t)insert_at);
    media_mp4_put32(out + insert_at, (unsigned long)ctts_sz);
    memcpy(out + insert_at + 4, "ctts", 4);
    media_mp4_put32(out + insert_at + 8, 0x01000000UL); /* version=1 signed offsets */
    media_mp4_put32(out + insert_at + 12, (unsigned long)entry_count);
    for (i = 0; i < entry_count; i++) {
        media_mp4_put32(out + insert_at + 16 + i * 8, (unsigned long)counts[i]);
        media_mp4_put32(out + insert_at + 20 + i * 8, (unsigned long)offsets[i]);
    }
    memcpy(out + insert_at + ctts_sz, base + insert_at, (size_t)(base_bytes - insert_at));

    /* Bump enclosing box sizes by ctts_sz. */
    media_mp4_put32(out + moov_off, media_mp4_be32(out + moov_off) + (unsigned long)ctts_sz);
    media_mp4_put32(out + a_trak, media_mp4_be32(out + a_trak) + (unsigned long)ctts_sz);
    media_mp4_put32(out + a_mdia, media_mp4_be32(out + a_mdia) + (unsigned long)ctts_sz);
    media_mp4_put32(out + a_minf, media_mp4_be32(out + a_minf) + (unsigned long)ctts_sz);
    media_mp4_put32(out + a_stbl, media_mp4_be32(out + a_stbl) + (unsigned long)ctts_sz);

    /* Bump all chunk offsets in both video and audio stco boxes by ctts_sz. */
    stco_pos = v_stco >= insert_at ? v_stco + ctts_sz : v_stco;
    v_cnt = (int)media_mp4_be32(out + stco_pos + 12);
    for (i = 0; i < v_cnt; i++) {
        media_mp4_put32(out + stco_pos + 16 + i * 4,
                media_mp4_be32(out + stco_pos + 16 + i * 4) + (unsigned long)ctts_sz);
    }
    stco_pos = a_stco >= insert_at ? a_stco + ctts_sz : a_stco;
    a_cnt = (int)media_mp4_be32(out + stco_pos + 12);
    for (i = 0; i < a_cnt; i++) {
        media_mp4_put32(out + stco_pos + 16 + i * 4,
                media_mp4_be32(out + stco_pos + 16 + i * 4) + (unsigned long)ctts_sz);
    }
    *out_bytes = base_bytes + ctts_sz;
    return TRUE;
}

BOOL test1389_media_mp4_audio_boundary_contract(void (*progress)(const char *))
{
    static const char *trunc_names[6] = {
        "audio-mdat-mid-sample28",
        "audio-mdat-at-sample28",
        "audio-mdat-at-sample29",
        "audio-mdat-before-chunk3",
        "audio-truncated-frame-sample28",
        "audio-truncated-frame-sample1"
    };
    static const char *trunc_errors[6] = {
        "MP4 AAC sample is truncated or corrupt",
        "MP4 AAC sample is truncated",
        "MP4 AAC sample is truncated",
        "MP4 AAC sample is truncated",
        "MP4 AAC sample decoding failed",
        "MP4 AAC sample decoding failed"
    };
    static const int ctts_zero_cnt[1] = { 30 };
    static const int ctts_zero_off[1] = { 0 };
    static const int ctts_neg_cnt[1] = { 30 };
    static const int ctts_neg_off[1] = { -4096 };
    static const int ctts_back_cnt[2] = { 1, 29 };
    static const int ctts_back_off[2] = { 4096, 0 };
    media_fixture_source input;
    media_av_sink sink;
    media_av_reference *ref;
    media_av_reference *got;
    pm_source_callbacks source;
    pm_output_callbacks output;
    pm_open_options options;
    pm_session session;
    unsigned char *base_data;
    unsigned char *work;
    int base_bytes;
    int work_bytes;
    int a_stsz, a_stco;
    int chunk3_off, s28_off, s29_off;
    pm_position maximum, clock_base, pts, previous;
    int test, mode, seekable, pass, i, result, offers;
    int exp_v, exp_a;
    char phase[224];

    session = NULL;
    base_data = NULL;
    work = NULL;
    ref = (media_av_reference *)calloc(1, sizeof(*ref));
    got = (media_av_reference *)calloc(1, sizeof(*got));
    memset(&sink, 0, sizeof(sink));
    if (ref == NULL || got == NULL) goto fail;
    maximum = (((pm_position)0x7fffffff) << 32) | (pm_position)0xffffffffUL;
    media_contract_init(&input, &sink.events, &source, &output, &options);
    output.video = media_av_video;
    output.audio = media_av_audio;
    output.error = media_compressed_error;

    g_media_compressed_error = "load baseline-aac.mp4 audio tables and reference";
    if (progress != NULL) progress(g_media_compressed_error);
    base_data = media_compressed_load(L"baseline-aac.mp4", &base_bytes);
    if (base_data == NULL ||
        !media_mp4_find_track_tables(base_data, base_bytes, "soun",
                NULL, NULL, NULL, NULL, &a_stsz, &a_stco)) goto fail;
    if (media_mp4_be32(base_data + a_stsz + 16) != 30 ||
        media_mp4_be32(base_data + a_stco + 12) != 4) goto fail;
    chunk3_off = (int)media_mp4_be32(base_data + a_stco + 28);
    s28_off = chunk3_off;
    for (i = 20; i < 28; i++) s28_off += (int)media_mp4_be32(base_data + a_stsz + 20 + i * 4);
    s29_off = s28_off + (int)media_mp4_be32(base_data + a_stsz + 20 + 28 * 4);
    if (s29_off + (int)media_mp4_be32(base_data + a_stsz + 20 + 29 * 4) != base_bytes) goto fail;

    work = (unsigned char *)malloc((size_t)(base_bytes + 128));
    if (work == NULL) goto fail;

    input.data = base_data;
    input.bytes = base_bytes;
    input.position = input.read_mode = 0;
    input.read_chunk = 7;
    source.seek = media_fixture_seek;
    source.tell = media_fixture_tell;
    options.flags = 0;
    sink.reference = ref;
    sink.capture = 1;
    if (pm_open(&source, &options, &output, &session) != PMEDIA_OK || input.position != base_bytes) goto fail;
    result = PMEDIA_OK;
    for (i = 0; i < 3000 && result == PMEDIA_OK; i++) result = pm_pump(session, 0, 2000);
    if (result != PMEDIA_EOF || ref->videos != 3 || ref->audios != 29 ||
        sink.events.errors || sink.events.eof_events != 1 || pm_close(session) != PMEDIA_OK) goto fail;
    session = NULL;

    /* 1. Valid zero-offset audio CTTS control (default + scheduled + cached rewind). */
    g_media_compressed_error = "audio zero-CTTS valid complete control";
    if (progress != NULL) progress(g_media_compressed_error);
    if (!media_mp4_insert_audio_ctts(base_data, base_bytes, ctts_zero_cnt, ctts_zero_off, 1,
            work, base_bytes + 128, &work_bytes)) goto fail;
    for (seekable = 0; seekable < 2; seekable++) {
        input.data = work;
        input.bytes = work_bytes;
        input.position = input.read_mode = 0;
        source.seek = seekable ? media_fixture_seek : NULL;
        source.tell = seekable ? media_fixture_tell : NULL;
        options.flags = PMEDIA_OPEN_SCHEDULE_AV;
        memset(&sink, 0, sizeof(sink));
        sink.reference = ref;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK || input.position != work_bytes) goto fail;
        input.read_mode = 2;
        for (pass = 0; pass < 2; pass++) {
            if (pass) {
                if (pm_seek(session, 0) != PMEDIA_OK) goto fail;
                memset(&sink, 0, sizeof(sink));
                sink.reference = ref;
            }
            clock_base = pass ? maximum - 2000000 : 5000000;
            previous = 0;
            for (i = 0; i < 32; i++) {
                pts = sink.audios < 29 && (sink.videos == 3 ||
                      ref->audio[sink.audios].pts_us <= ref->video[sink.videos].pts_us) ?
                      ref->audio[sink.audios].pts_us : ref->video[sink.videos].pts_us;
                offers = sink.offers;
                if (pts > previous && (media_av_pump(session, &sink, clock_base + pts - 1) != PMEDIA_WOULD_BLOCK ||
                    sink.offers != offers)) goto fail;
                if (media_av_pump(session, &sink, clock_base + pts) != PMEDIA_OK ||
                    sink.offers != offers + 1 || sink.events.errors || sink.events.eof_events) goto fail;
                previous = pts;
            }
            if (media_av_pump(session, &sink, maximum) != PMEDIA_EOF ||
                media_av_pump(session, &sink, maximum) != PMEDIA_EOF ||
                sink.events.eof_events != 1 || sink.events.error_callbacks ||
                sink.videos != 3 || sink.audios != 29 || sink.bytes != ref->bytes) goto fail;
        }
        if (pm_stop(session) != PMEDIA_OK || pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;
    }

    /* 2. Six audio-side truncation & corrupt-sample boundary cases. */
    for (test = 0; test < 6; test++) {
        memcpy(work, base_data, (size_t)base_bytes);
        work_bytes = base_bytes;
        if (test == 0) {
            work_bytes = s28_off + 64;
        } else if (test == 1) {
            work_bytes = s28_off;
        } else if (test == 2) {
            work_bytes = s29_off;
        } else if (test == 3) {
            media_mp4_put32(work + a_stco + 28, (unsigned long)(base_bytes + 4));
        } else if (test == 4) {
            media_mp4_put32(work + a_stsz + 20 + 28 * 4, 4);
        } else if (test == 5) {
            media_mp4_put32(work + a_stsz + 20 + 1 * 4, 3);
        }
        for (mode = 0; mode < 3; mode++) {
            seekable = mode == 1 ? 0 : 1;
            input.data = work;
            input.bytes = work_bytes;
            input.position = input.read_mode = 0;
            input.read_chunk = 7;
            source.seek = seekable ? media_fixture_seek : NULL;
            source.tell = seekable ? media_fixture_tell : NULL;
            options.flags = mode == 0 ? 0 : PMEDIA_OPEN_SCHEDULE_AV;
            memset(got, 0, sizeof(*got));
            memset(&sink, 0, sizeof(sink));
            sink.reference = mode == 0 ? got : ref;
            sink.capture = mode == 0 ? 1 : 0;
            _snprintf(phase, sizeof(phase), "mp4 audio case=%d(%s) mode=%d", test, trunc_names[test], mode);
            g_media_compressed_error = trunc_names[test];
            if (progress != NULL) progress(phase);
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK || input.position != work_bytes) goto fail;
            input.read_mode = 2;
            result = PMEDIA_OK;
            if (mode == 0) {
                for (i = 0; i < 3000 && result == PMEDIA_OK; i++) result = pm_pump(session, 0, 2000);
            } else {
                result = media_av_pump(session, &sink, 0);
                for (i = 0; i < 200 && result == PMEDIA_OK; i++) result = media_av_pump(session, &sink, maximum);
            }
            if (test == 0 || test == 1 || test == 4) {
                exp_v = 3; exp_a = 27;
            } else if (test == 2) {
                exp_v = 3; exp_a = 28;
            } else if (test == 3) {
                exp_v = mode == 0 ? 3 : 2; exp_a = 19;
            } else {
                exp_v = mode == 0 ? 1 : 0; exp_a = 0;
            }
            _snprintf(phase, sizeof(phase), "observed audio=%s mode=%d rc=%d v=%d a=%d err=%s",
                      trunc_names[test], mode, result, sink.videos, sink.audios, pm_last_error(session));
            phase[sizeof(phase) - 1] = '\0';
            if (progress != NULL) progress(phase);
            if (result != PMEDIA_ERROR_FORMAT ||
                !media_mp4_verify_terminal(session, &sink, trunc_errors[test], maximum)) goto fail;
            if (mode == 0) {
                if (!media_mp4_verify_prefix(got, ref, exp_v, exp_a, exp_a)) goto fail;
            } else {
                if (sink.videos != exp_v || sink.audios != exp_a || sink.bytes != exp_a * 4096) goto fail;
            }
            if (pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
    }

    /* 3. Audio-side negative and backward PTS in mixed scheduled mode. Clear
     * the audio track's edts box (rename to free) so MOV edit-list trimming
     * does not discard negative-PTS samples before the decoder sees them. */
    for (test = 0; test < 2; test++) {
        int a_trak, edts_off, edts_sz;
        unsigned long trak_sz;

        if (test == 0) {
            if (!media_mp4_insert_audio_ctts(base_data, base_bytes, ctts_neg_cnt, ctts_neg_off, 1,
                    work, base_bytes + 128, &work_bytes)) goto fail;
        } else {
            if (!media_mp4_insert_audio_ctts(base_data, base_bytes, ctts_back_cnt, ctts_back_off, 2,
                    work, base_bytes + 128, &work_bytes)) goto fail;
        }
        if (!media_mp4_find_track_tables(work, work_bytes, "soun",
                &a_trak, NULL, NULL, NULL, NULL, NULL)) goto fail;
        trak_sz = media_mp4_be32(work + a_trak);
        if (media_mp4_find_box(work, a_trak + 8, a_trak + (int)trak_sz, "edts",
                &edts_off, &edts_sz)) {
            memcpy(work + edts_off + 4, "free", 4);
        }
        /* Default decode-only control: unchanged 3 video + all 30 untrimmed AAC blocks. */
        g_media_compressed_error = test == 0 ? "audio-pts-negative default control" : "audio-pts-backward default control";
        if (progress != NULL) progress(g_media_compressed_error);
        input.data = work;
        input.bytes = work_bytes;
        input.position = input.read_mode = 0;
        source.seek = media_fixture_seek;
        source.tell = media_fixture_tell;
        options.flags = 0;
        memset(got, 0, sizeof(*got));
        memset(&sink, 0, sizeof(sink));
        sink.reference = got;
        sink.capture = 1;
        if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
        result = PMEDIA_OK;
        for (i = 0; i < 3000 && result == PMEDIA_OK; i++) result = pm_pump(session, 0, 2000);
        if (result != PMEDIA_EOF || got->videos != 3 || got->audios != 30 ||
            pm_close(session) != PMEDIA_OK) goto fail;
        session = NULL;

        for (seekable = 0; seekable < 2; seekable++) {
            input.position = input.read_mode = 0;
            source.seek = seekable ? media_fixture_seek : NULL;
            source.tell = seekable ? media_fixture_tell : NULL;
            options.flags = PMEDIA_OPEN_SCHEDULE_AV;
            memset(got, 0, sizeof(*got));
            memset(&sink, 0, sizeof(sink));
            sink.reference = got;
            sink.capture = 1;
            _snprintf(phase, sizeof(phase), "mp4 audio pts=%s seekable=%d",
                      test == 0 ? "negative" : "backward", seekable);
            g_media_compressed_error = test == 0 ? "audio-pts-negative" : "audio-pts-backward";
            if (progress != NULL) progress(phase);
            if (pm_open(&source, &options, &output, &session) != PMEDIA_OK) goto fail;
            input.read_mode = 2;
            result = media_av_pump(session, &sink, 0);
            for (i = 0; i < 200 && result == PMEDIA_OK; i++) result = media_av_pump(session, &sink, maximum);
            exp_v = test == 0 ? 0 : 1;
            exp_a = test == 0 ? 0 : 1;
            _snprintf(phase, sizeof(phase), "observed audio-pts=%s seekable=%d rc=%d v=%d a=%d err=%s",
                      test == 0 ? "negative" : "backward", seekable, result,
                      sink.videos, sink.audios, pm_last_error(session));
            phase[sizeof(phase) - 1] = '\0';
            if (progress != NULL) progress(phase);
            if (result != PMEDIA_ERROR_FORMAT ||
                !media_mp4_verify_terminal(session, &sink,
                        "mixed audio requires nonnegative nondecreasing presentation timestamps",
                        maximum) ||
                got->videos != exp_v || got->audios != exp_a ||
                pm_close(session) != PMEDIA_OK) goto fail;
            session = NULL;
        }
    }

    free(work);
    free(base_data);
    free(got);
    free(ref);
    g_media_compressed_error = "MP4 audio truncation, corrupt AAC and audio PTS boundary contract passed";
    if (progress != NULL) progress(g_media_compressed_error);
    return TRUE;

fail:
    _snprintf(phase, sizeof(phase), "mp4 audio boundary failure: video=%d audio=%d err=%s",
              sink.videos, sink.audios, session == NULL ? "no session" : pm_last_error(session));
    phase[sizeof(phase) - 1] = '\0';
    if (progress != NULL) progress(phase);
    if (session != NULL) pm_close(session);
    if (work != NULL) free(work);
    if (base_data != NULL) free(base_data);
    if (got != NULL) free(got);
    if (ref != NULL) free(ref);
    return FALSE;
}

typedef struct media_virtual_wav_source {
    pm_position total_bytes;
    pm_position data_bytes;
    pm_position pos;
    pm_position total_read;
    int sample_rate;
    int channels;
    int block_after_bytes;
    int blocks_remaining;
    int max_chunk;
    int fail_io;
    unsigned char header[44];
} media_virtual_wav_source;

static short media_virtual_wav_sample(pm_position frame_index, int channel)
{
    unsigned long v;
    v = (unsigned long)((frame_index * 37 + channel * 13) & 0x7FFF);
    return (short)((int)v - 16384);
}

static void media_virtual_wav_init(media_virtual_wav_source *src,
                                   pm_position data_bytes,
                                   int sample_rate,
                                   int channels)
{
    unsigned long riff_size;
    unsigned long byte_rate;
    unsigned short block_align;
    unsigned long data_u32;

    memset(src, 0, sizeof(*src));
    src->data_bytes = data_bytes;
    src->total_bytes = data_bytes + 44;
    src->sample_rate = sample_rate;
    src->channels = channels;
    block_align = (unsigned short)(channels * 2);
    byte_rate = (unsigned long)sample_rate * (unsigned long)block_align;
    riff_size = (unsigned long)(data_bytes + 36);
    data_u32 = (unsigned long)data_bytes;

    memcpy(src->header, "RIFF", 4);
    src->header[4] = (unsigned char)(riff_size & 0xff);
    src->header[5] = (unsigned char)((riff_size >> 8) & 0xff);
    src->header[6] = (unsigned char)((riff_size >> 16) & 0xff);
    src->header[7] = (unsigned char)((riff_size >> 24) & 0xff);
    memcpy(src->header + 8, "WAVEfmt ", 8);
    src->header[16] = 16; src->header[17] = 0; src->header[18] = 0; src->header[19] = 0;
    src->header[20] = 1;  src->header[21] = 0;
    src->header[22] = (unsigned char)channels; src->header[23] = 0;
    src->header[24] = (unsigned char)(sample_rate & 0xff);
    src->header[25] = (unsigned char)((sample_rate >> 8) & 0xff);
    src->header[26] = (unsigned char)((sample_rate >> 16) & 0xff);
    src->header[27] = (unsigned char)((sample_rate >> 24) & 0xff);
    src->header[28] = (unsigned char)(byte_rate & 0xff);
    src->header[29] = (unsigned char)((byte_rate >> 8) & 0xff);
    src->header[30] = (unsigned char)((byte_rate >> 16) & 0xff);
    src->header[31] = (unsigned char)((byte_rate >> 24) & 0xff);
    src->header[32] = (unsigned char)(block_align & 0xff);
    src->header[33] = (unsigned char)((block_align >> 8) & 0xff);
    src->header[34] = 16; src->header[35] = 0;
    memcpy(src->header + 36, "data", 4);
    src->header[40] = (unsigned char)(data_u32 & 0xff);
    src->header[41] = (unsigned char)((data_u32 >> 8) & 0xff);
    src->header[42] = (unsigned char)((data_u32 >> 16) & 0xff);
    src->header[43] = (unsigned char)((data_u32 >> 24) & 0xff);
}

static int media_virtual_wav_read(void *ctx, unsigned char *dst, int cap, int *out_read)
{
    media_virtual_wav_source *src;
    pm_position remaining;
    int amount;
    int i;
    int frame_bytes;

    src = (media_virtual_wav_source *)ctx;
    if (src == NULL || dst == NULL || out_read == NULL || cap < 0) return PMEDIA_ERROR_ARGUMENT;
    *out_read = 0;
    if (src->fail_io) return PMEDIA_ERROR_IO;
    if (src->pos >= src->total_bytes) return PMEDIA_EOF;
    if (src->blocks_remaining > 0 && src->block_after_bytes == 0) {
        src->blocks_remaining--;
        return PMEDIA_WOULD_BLOCK;
    }
    remaining = src->total_bytes - src->pos;
    amount = remaining > (pm_position)cap ? cap : (int)remaining;
    if (src->max_chunk > 0 && amount > src->max_chunk) amount = src->max_chunk;
    if (src->blocks_remaining > 0 && src->block_after_bytes > 0 && amount > src->block_after_bytes) {
        amount = src->block_after_bytes;
    }
    frame_bytes = src->channels * 2;
    for (i = 0; i < amount; i++) {
        pm_position p;
        p = src->pos + i;
        if (p < 44) {
            dst[i] = src->header[(int)p];
        } else {
            pm_position rel;
            pm_position frame_idx;
            int ch;
            int byte_in_sample;
            short s;
            rel = p - 44;
            frame_idx = rel / (pm_position)frame_bytes;
            ch = (int)((rel % (pm_position)frame_bytes) / 2);
            byte_in_sample = (int)(rel & 1);
            s = media_virtual_wav_sample(frame_idx, ch);
            dst[i] = byte_in_sample == 0 ? (unsigned char)(s & 0xff)
                                         : (unsigned char)(((unsigned short)s >> 8) & 0xff);
        }
    }
    src->pos += amount;
    src->total_read += amount;
    if (src->blocks_remaining > 0 && src->block_after_bytes > 0) {
        src->block_after_bytes -= amount;
        if (src->block_after_bytes < 0) src->block_after_bytes = 0;
    }
    *out_read = amount;
    return src->pos >= src->total_bytes ? PMEDIA_EOF : PMEDIA_OK;
}

static int media_virtual_wav_seek(void *ctx, pm_position offset, int origin, pm_position *out_pos)
{
    media_virtual_wav_source *src;
    pm_position target;

    src = (media_virtual_wav_source *)ctx;
    if (src == NULL || out_pos == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (origin == PMEDIA_SEEK_SET) target = offset;
    else if (origin == PMEDIA_SEEK_CUR) target = src->pos + offset;
    else if (origin == PMEDIA_SEEK_END) target = src->total_bytes + offset;
    else return PMEDIA_ERROR_ARGUMENT;
    if (target < 0 || target > src->total_bytes) return PMEDIA_ERROR_IO;
    src->pos = target;
    *out_pos = target;
    return PMEDIA_OK;
}

static int media_virtual_wav_tell(void *ctx, pm_position *out_pos)
{
    media_virtual_wav_source *src;
    src = (media_virtual_wav_source *)ctx;
    if (src == NULL || out_pos == NULL) return PMEDIA_ERROR_ARGUMENT;
    *out_pos = src->pos;
    return PMEDIA_OK;
}

static int media_virtual_wav_size(void *ctx, pm_position *out_size)
{
    media_virtual_wav_source *src;
    src = (media_virtual_wav_source *)ctx;
    if (src == NULL || out_size == NULL) return PMEDIA_ERROR_ARGUMENT;
    *out_size = src->total_bytes;
    return PMEDIA_OK;
}

typedef struct media_stream_test_sink {
    int video_frames;
    int audio_blocks;
    int total_audio_samples;
    unsigned long video_hash;
    unsigned long audio_hash;
    int error_events;
    int eof_events;
    pm_position last_audio_pts;
    pm_position last_video_pts;
    short first_samples[8];
    int first_sample_count;
} media_stream_test_sink;

static unsigned long media_stream_fnv(unsigned long h, const unsigned char *p, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        h ^= (unsigned long)p[i];
        h *= 16777619UL;
    }
    return h;
}

static int media_stream_sink_audio(void *ctx, const pm_audio_block *block)
{
    media_stream_test_sink *s;
    const short *pcm;
    int i;

    s = (media_stream_test_sink *)ctx;
    if (s == NULL || block == NULL || block->data == NULL || block->bytes <= 0) return -1;
    s->audio_blocks++;
    s->total_audio_samples += block->samples;
    s->last_audio_pts = block->pts_us;
    s->audio_hash = media_stream_fnv(s->audio_hash, block->data, block->bytes);
    pcm = (const short *)block->data;
    s->first_sample_count = block->samples * block->channels;
    if (s->first_sample_count > 8) s->first_sample_count = 8;
    for (i = 0; i < s->first_sample_count; i++) {
        s->first_samples[i] = pcm[i];
    }
    return PMEDIA_OK;
}

static int media_stream_sink_video(void *ctx, const pm_video_frame *frame)
{
    media_stream_test_sink *s;
    int y;

    s = (media_stream_test_sink *)ctx;
    if (s == NULL || frame == NULL || frame->plane[0] == NULL) return -1;
    s->video_frames++;
    s->last_video_pts = frame->pts_us;
    for (y = 0; y < frame->height; y++) {
        s->video_hash = media_stream_fnv(s->video_hash,
                                         frame->plane[0] + y * frame->stride[0],
                                         frame->width);
    }
    return PMEDIA_OK;
}

static void media_stream_sink_event(void *ctx, int ev, int val)
{
    media_stream_test_sink *s;
    (void)val;
    s = (media_stream_test_sink *)ctx;
    if (s == NULL) return;
    if (ev == PMEDIA_EVENT_EOF) s->eof_events++;
    if (ev == PMEDIA_EVENT_ERROR) s->error_events++;
}

typedef struct media_throttled_buf_source {
    const unsigned char *data;
    int bytes;
    int pos;
    int step_bytes;
    int block_every_n_reads;
    int read_count;
    int blocked_total;
    int force_io_error;
} media_throttled_buf_source;

static int media_throttled_read(void *ctx, unsigned char *dst, int cap, int *out_read)
{
    media_throttled_buf_source *src;
    int remain;
    int take;

    src = (media_throttled_buf_source *)ctx;
    if (src == NULL || dst == NULL || out_read == NULL || cap < 0) return PMEDIA_ERROR_ARGUMENT;
    *out_read = 0;
    if (src->force_io_error) return PMEDIA_ERROR_IO;
    if (src->pos >= src->bytes) return PMEDIA_EOF;
    src->read_count++;
    if (src->block_every_n_reads > 0 && (src->read_count % src->block_every_n_reads) == 0) {
        src->blocked_total++;
        return PMEDIA_WOULD_BLOCK;
    }
    remain = src->bytes - src->pos;
    take = remain > cap ? cap : remain;
    if (src->step_bytes > 0 && take > src->step_bytes) take = src->step_bytes;
    memcpy(dst, src->data + src->pos, (size_t)take);
    src->pos += take;
    *out_read = take;
    return src->pos >= src->bytes ? PMEDIA_EOF : PMEDIA_OK;
}

static int media_throttled_seek(void *ctx, pm_position offset, int origin, pm_position *out_pos)
{
    media_throttled_buf_source *src;
    pm_position target;

    src = (media_throttled_buf_source *)ctx;
    if (src == NULL || out_pos == NULL) return PMEDIA_ERROR_ARGUMENT;
    if (origin == PMEDIA_SEEK_SET) target = offset;
    else if (origin == PMEDIA_SEEK_CUR) target = (pm_position)src->pos + offset;
    else if (origin == PMEDIA_SEEK_END) target = (pm_position)src->bytes + offset;
    else return PMEDIA_ERROR_ARGUMENT;
    if (target < 0 || target > (pm_position)src->bytes) return PMEDIA_ERROR_IO;
    src->pos = (int)target;
    *out_pos = target;
    return PMEDIA_OK;
}

static int media_throttled_tell(void *ctx, pm_position *out_pos)
{
    media_throttled_buf_source *src;
    src = (media_throttled_buf_source *)ctx;
    if (src == NULL || out_pos == NULL) return PMEDIA_ERROR_ARGUMENT;
    *out_pos = (pm_position)src->pos;
    return PMEDIA_OK;
}

static int media_throttled_size(void *ctx, pm_position *out_size)
{
    media_throttled_buf_source *src;
    src = (media_throttled_buf_source *)ctx;
    if (src == NULL || out_size == NULL) return PMEDIA_ERROR_ARGUMENT;
    *out_size = (pm_position)src->bytes;
    return PMEDIA_OK;
}

BOOL test1403_media_streaming_io_contract(void (*progress)(const char *))
{
    media_virtual_wav_source vwav;
    pm_source_callbacks src_cb;
    pm_output_callbacks out_cb;
    pm_open_options opts;
    pm_probe_info pinfo;
    pm_stream_info sinfo;
    media_stream_test_sink sink;
    pm_session session;
    unsigned char *file_buf;
    int file_bytes;
    int res;
    int i;
    int wb_seen;
    pm_position target_frame;
    char phase[256];

    session = NULL;
    file_buf = NULL;
    g_media_compressed_error = "streaming I/O ABI version check";

    if ((pm_abi_version() >> 16) != 1UL || pm_abi_version() < 0x00010004UL) {
        g_media_compressed_error = "pm_abi_version < 0x00010004UL";
        goto fail;
    }

    /* 1. Argument/flag guards. */
    media_virtual_wav_init(&vwav, (pm_position)(20 * 1024 * 1024), 44100, 2);
    memset(&src_cb, 0, sizeof(src_cb));
    src_cb.size = sizeof(src_cb);
    src_cb.context = &vwav;
    src_cb.read = media_virtual_wav_read;
    src_cb.seek = media_virtual_wav_seek;
    src_cb.tell = media_virtual_wav_tell;
    src_cb.size_callback = media_virtual_wav_size;

    memset(&pinfo, 0, sizeof(pinfo));
    pinfo.size = sizeof(pinfo);
    if (pm_probe_ex(&src_cb, 0x100UL, &pinfo) != PMEDIA_ERROR_ARGUMENT) {
        g_media_compressed_error = "pm_probe_ex accepted unknown flag";
        goto fail;
    }

    memset(&sink, 0, sizeof(sink));
    sink.audio_hash = 2166136261UL;
    sink.video_hash = 2166136261UL;
    memset(&out_cb, 0, sizeof(out_cb));
    out_cb.size = sizeof(out_cb);
    out_cb.context = &sink;
    out_cb.audio = media_stream_sink_audio;
    out_cb.video = media_stream_sink_video;
    out_cb.event = media_stream_sink_event;

    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.backend = PMEDIA_BACKEND_SOFT;
    opts.flags = PMEDIA_OPEN_STREAMING_IO | PMEDIA_OPEN_SCHEDULE_VIDEO;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_ERROR_ARGUMENT || session != NULL) {
        g_media_compressed_error = "pm_open accepted combined STREAMING_IO + SCHEDULE_VIDEO";
        goto fail;
    }
    opts.backend = PMEDIA_BACKEND_NATIVE;
    opts.flags = PMEDIA_OPEN_STREAMING_IO;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_ERROR_UNSUPPORTED || session != NULL ||
        sink.error_events != 1) {
        g_media_compressed_error = "pm_open accepted NATIVE + STREAMING_IO";
        goto fail;
    }
    memset(&sink, 0, sizeof(sink));
    sink.audio_hash = 2166136261UL;
    sink.video_hash = 2166136261UL;

    /* 2. >16 MiB (20 MiB) virtual WAV: legacy pm_probe fails LIMIT,
     *    streaming pm_probe_ex succeeds reading <4 KiB and restores pos. */
    vwav.pos = 1234;
    if (pm_probe(&src_cb, &pinfo) != PMEDIA_ERROR_LIMIT) {
        g_media_compressed_error = "legacy pm_probe did not reject 20 MiB input with LIMIT";
        goto fail;
    }
    vwav.pos = 777;
    vwav.total_read = 0;
    memset(&pinfo, 0, sizeof(pinfo));
    pinfo.size = sizeof(pinfo);
    res = pm_probe_ex(&src_cb, PMEDIA_OPEN_STREAMING_IO, &pinfo);
    if (res != PMEDIA_OK || vwav.pos != 777 || vwav.total_read > 4096 ||
        pinfo.stream.container != PMEDIA_CONTAINER_WAV ||
        pinfo.stream.sample_rate != 44100 || pinfo.stream.channels != 2 ||
        pinfo.stream.file_size != vwav.total_bytes) {
        g_media_compressed_error = "pm_probe_ex STREAMING_IO failed on 20 MiB virtual WAV";
        goto fail;
    }
    if (progress != NULL) progress("20MiB WAV streaming probe OK");

    /* 3. Open 20 MiB WAV streaming, verify start samples, seek to 60s and >18 MiB,
     *    inject mid-chunk WOULD_BLOCK, seek near EOF and drain cleanly. */
    vwav.pos = 0;
    vwav.total_read = 0;
    opts.backend = PMEDIA_BACKEND_AUTO;
    opts.flags = PMEDIA_OPEN_STREAMING_IO;
    res = pm_open(&src_cb, &opts, &out_cb, &session);
    if (res != PMEDIA_OK || session == NULL || pm_get_backend(session) != PMEDIA_BACKEND_SOFT) {
        g_media_compressed_error = "pm_open STREAMING_IO failed on 20 MiB virtual WAV";
        goto fail;
    }
    memset(&sinfo, 0, sizeof(sinfo));
    sinfo.size = sizeof(sinfo);
    if (pm_get_stream_info(session, &sinfo) != PMEDIA_OK || sinfo.file_size != vwav.total_bytes) {
        g_media_compressed_error = "stream info mismatch on 20 MiB WAV";
        goto fail;
    }
    if (pm_pump(session, 0, 0) != PMEDIA_OK || sink.audio_blocks != 1 ||
        sink.last_audio_pts != 0 ||
        sink.first_samples[0] != media_virtual_wav_sample(0, 0) ||
        sink.first_samples[1] != media_virtual_wav_sample(0, 1)) {
        g_media_compressed_error = "initial 20 MiB WAV block mismatch";
        goto fail;
    }

    /* Seek to 60s (~10.5 MiB into file). */
    if (pm_seek(session, (pm_position)60000000) != PMEDIA_OK) {
        g_media_compressed_error = "seek to 60s failed on 20 MiB WAV";
        goto fail;
    }
    target_frame = ((pm_position)60000000 * 44100) / 1000000;
    if (pm_pump(session, 0, 0) != PMEDIA_OK ||
        sink.first_samples[0] != media_virtual_wav_sample(target_frame, 0) ||
        sink.first_samples[1] != media_virtual_wav_sample(target_frame, 1)) {
        g_media_compressed_error = "60s seek sample verification mismatch";
        goto fail;
    }

    /* Seek past 18 MiB (108s, well beyond old 16 MiB RAM limit) + mid-chunk WOULD_BLOCK. */
    if (pm_seek(session, (pm_position)108000000) != PMEDIA_OK) {
        g_media_compressed_error = "seek past 18 MiB failed on 20 MiB WAV";
        goto fail;
    }
    target_frame = ((pm_position)108000000 * 44100) / 1000000;
    vwav.block_after_bytes = 1000;
    vwav.blocks_remaining = 2;
    if (pm_pump(session, 0, 0) != PMEDIA_WOULD_BLOCK ||
        pm_pump(session, 0, 0) != PMEDIA_WOULD_BLOCK ||
        sink.error_events != 0) {
        g_media_compressed_error = "mid-chunk WOULD_BLOCK did not suspend cleanly on 20 MiB WAV";
        goto fail;
    }
    if (pm_pump(session, 0, 0) != PMEDIA_OK ||
        sink.first_samples[0] != media_virtual_wav_sample(target_frame, 0) ||
        sink.first_samples[1] != media_virtual_wav_sample(target_frame, 1)) {
        g_media_compressed_error = "post-WOULD_BLOCK sample mismatch past 18 MiB";
        goto fail;
    }

    /* Seek near EOF, drain to EOF, then rewind to 0 and verify replay. */
    if (pm_seek(session, sinfo.duration_us - 20000) != PMEDIA_OK) {
        g_media_compressed_error = "near-EOF seek failed on 20 MiB WAV";
        goto fail;
    }
    for (i = 0; i < 64; i++) {
        res = pm_pump(session, 0, 0);
        if (res == PMEDIA_EOF) break;
        if (res != PMEDIA_OK) {
            g_media_compressed_error = "unexpected pump error draining 20 MiB WAV tail";
            goto fail;
        }
    }
    if (res != PMEDIA_EOF || sink.eof_events != 1) {
        g_media_compressed_error = "20 MiB WAV did not reach EOF cleanly";
        goto fail;
    }
    if (pm_seek(session, 0) != PMEDIA_OK || pm_pump(session, 0, 0) != PMEDIA_OK ||
        sink.first_samples[0] != media_virtual_wav_sample(0, 0)) {
        g_media_compressed_error = "rewind after EOF failed on 20 MiB WAV";
        goto fail;
    }
    if (vwav.total_read > (pm_position)(256 * 1024)) {
        g_media_compressed_error = "streaming 20 MiB WAV read unexpectedly large byte volume";
        goto fail;
    }
    if (pm_close(session) != PMEDIA_OK) {
        g_media_compressed_error = "pm_close failed on 20 MiB WAV";
        goto fail;
    }
    session = NULL;
    if (progress != NULL) progress("20MiB WAV seek/WOULD_BLOCK/EOF OK");

    /* 4. Non-seekable forward-only streaming WAV:
     *    (a) WOULD_BLOCK during open must fail immediately without hanging;
     *    (b) WOULD_BLOCK during pump suspends cleanly and resumes to exact sample count. */
    media_virtual_wav_init(&vwav, 16384, 8000, 1);
    vwav.max_chunk = 333;
    vwav.block_after_bytes = 0;
    vwav.blocks_remaining = 3;
    src_cb.seek = NULL;
    src_cb.tell = NULL;
    src_cb.size_callback = NULL;
    memset(&sink, 0, sizeof(sink));
    sink.audio_hash = 2166136261UL;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_WOULD_BLOCK || session != NULL) {
        g_media_compressed_error = "forward-only streaming WAV open did not reject WOULD_BLOCK";
        goto fail;
    }
    media_virtual_wav_init(&vwav, 16384, 8000, 1);
    vwav.max_chunk = 333;
    vwav.block_after_bytes = 0;
    vwav.blocks_remaining = 0;
    memset(&sink, 0, sizeof(sink));
    sink.audio_hash = 2166136261UL;
    res = pm_open(&src_cb, &opts, &out_cb, &session);
    if (res != PMEDIA_OK || session == NULL) {
        g_media_compressed_error = "forward-only streaming WAV open failed";
        goto fail;
    }
    if (pm_seek(session, 50000) != PMEDIA_ERROR_NOT_SEEKABLE) {
        g_media_compressed_error = "forward-only WAV seek did not fail with NOT_SEEKABLE";
        goto fail;
    }
    vwav.block_after_bytes = 500;
    vwav.blocks_remaining = 3;
    wb_seen = 0;
    for (i = 0; i < 400; i++) {
        res = pm_pump(session, 0, 0);
        if (res == PMEDIA_WOULD_BLOCK) { wb_seen++; continue; }
        if (res == PMEDIA_EOF) break;
        if (res != PMEDIA_OK) {
            g_media_compressed_error = "forward-only WAV pump failed";
            goto fail;
        }
    }
    if (res != PMEDIA_EOF || sink.total_audio_samples != 8192 || sink.error_events != 0) {
        g_media_compressed_error = "forward-only WAV total samples mismatch";
        goto fail;
    }
    pm_close(session);
    session = NULL;
    if (progress != NULL) progress("forward-only WAV streaming OK");

    /* 5. Streaming WAV IMA ADPCM exact match + intra-block seek if fixture present. */
    file_buf = media_compressed_load(L"ima-mono.wav", &file_bytes);
    if (file_buf != NULL && file_bytes > 0) {
        media_throttled_buf_source tsrc;
        media_stream_test_sink ref_sink;
        pm_output_callbacks ref_out;

        memset(&ref_sink, 0, sizeof(ref_sink));
        ref_sink.audio_hash = 2166136261UL;
        memset(&ref_out, 0, sizeof(ref_out));
        ref_out.size = sizeof(ref_out);
        ref_out.context = &ref_sink;
        ref_out.audio = media_stream_sink_audio;

        memset(&tsrc, 0, sizeof(tsrc));
        tsrc.data = file_buf;
        tsrc.bytes = file_bytes;
        memset(&src_cb, 0, sizeof(src_cb));
        src_cb.size = sizeof(src_cb);
        src_cb.context = &tsrc;
        src_cb.read = media_throttled_read;
        src_cb.seek = media_throttled_seek;
        src_cb.tell = media_throttled_tell;
        src_cb.size_callback = media_throttled_size;

        opts.backend = PMEDIA_BACKEND_SOFT;
        opts.flags = 0;
        if (pm_open(&src_cb, &opts, &ref_out, &session) != PMEDIA_OK) {
            g_media_compressed_error = "ima-mono.wav memory reference open failed";
            goto fail;
        }
        while ((res = pm_pump(session, 0, 0)) == PMEDIA_OK) {}
        if (res != PMEDIA_EOF) {
            g_media_compressed_error = "ima-mono.wav memory reference EOF failed";
            goto fail;
        }
        pm_close(session);
        session = NULL;

        tsrc.pos = 0;
        tsrc.step_bytes = 64;
        tsrc.block_every_n_reads = 5;
        memset(&sink, 0, sizeof(sink));
        sink.audio_hash = 2166136261UL;
        opts.flags = PMEDIA_OPEN_STREAMING_IO;
        /* Open without throttling during header parse, then throttle during pump. */
        tsrc.block_every_n_reads = 0;
        if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_OK) {
            g_media_compressed_error = "ima-mono.wav streaming open failed";
            goto fail;
        }
        tsrc.block_every_n_reads = 4;
        wb_seen = 0;
        for (i = 0; i < 400; i++) {
            res = pm_pump(session, 0, 0);
            if (res == PMEDIA_WOULD_BLOCK) { wb_seen++; continue; }
            if (res == PMEDIA_EOF) break;
            if (res != PMEDIA_OK) {
                g_media_compressed_error = "ima-mono.wav streaming pump failed";
                goto fail;
            }
        }
        if (res != PMEDIA_EOF || wb_seen < 1 ||
            sink.total_audio_samples != ref_sink.total_audio_samples ||
            sink.audio_hash != ref_sink.audio_hash) {
            g_media_compressed_error = "ima-mono.wav streaming PCM hash/sample mismatch";
            goto fail;
        }
        /* Intra-block seek check. */
        tsrc.block_every_n_reads = 0;
        if (pm_seek(session, 100000) != PMEDIA_OK || pm_pump(session, 0, 0) != PMEDIA_OK ||
            sink.last_audio_pts < 95000 || sink.last_audio_pts > 105000) {
            g_media_compressed_error = "ima-mono.wav streaming non-zero seek failed";
            goto fail;
        }
        pm_close(session);
        session = NULL;
        free(file_buf);
        file_buf = NULL;
        if (progress != NULL) progress("IMA WAV streaming exact match + seek OK");
    }

    /* 6. FFmpeg streaming AVIO tests (active when FFmpeg backend is compiled in, e.g. ARMV4I). */
    file_buf = media_compressed_load(L"baseline-aac.mp4", &file_bytes);
    if (file_buf != NULL && file_bytes > 0) {
        media_throttled_buf_source tsrc;
        memset(&tsrc, 0, sizeof(tsrc));
        tsrc.data = file_buf;
        tsrc.bytes = file_bytes;
        memset(&src_cb, 0, sizeof(src_cb));
        src_cb.size = sizeof(src_cb);
        src_cb.context = &tsrc;
        src_cb.read = media_throttled_read;
        src_cb.seek = media_throttled_seek;
        src_cb.tell = media_throttled_tell;
        src_cb.size_callback = media_throttled_size;

        tsrc.pos = 123;
        memset(&pinfo, 0, sizeof(pinfo));
        pinfo.size = sizeof(pinfo);
        res = pm_probe_ex(&src_cb, PMEDIA_OPEN_STREAMING_IO, &pinfo);
        if (res == PMEDIA_OK) {
            media_stream_test_sink ref_sink;
            pm_output_callbacks ref_out;

            if (tsrc.pos != 123 || pinfo.stream.container != PMEDIA_CONTAINER_MP4 ||
                !pinfo.stream.has_video || !pinfo.stream.has_audio) {
                g_media_compressed_error = "MP4 streaming probe metadata/position restore failed";
                goto fail;
            }

            /* Reference memory decode. */
            memset(&ref_sink, 0, sizeof(ref_sink));
            ref_sink.audio_hash = 2166136261UL;
            ref_sink.video_hash = 2166136261UL;
            memset(&ref_out, 0, sizeof(ref_out));
            ref_out.size = sizeof(ref_out);
            ref_out.context = &ref_sink;
            ref_out.audio = media_stream_sink_audio;
            ref_out.video = media_stream_sink_video;
            tsrc.pos = 0;
            opts.backend = PMEDIA_BACKEND_SOFT;
            opts.flags = 0;
            if (pm_open(&src_cb, &opts, &ref_out, &session) != PMEDIA_OK) {
                g_media_compressed_error = "MP4 memory reference open failed";
                goto fail;
            }
            while ((res = pm_pump(session, 0, 0)) == PMEDIA_OK) {}
            if (res != PMEDIA_EOF || ref_sink.video_frames < 1 || ref_sink.audio_blocks < 1) {
                g_media_compressed_error = "MP4 memory reference decode failed";
                goto fail;
            }
            pm_close(session);
            session = NULL;

            /* Streaming MP4 decode with frequent WOULD_BLOCK injection. */
            tsrc.pos = 0;
            tsrc.step_bytes = 256;
            tsrc.block_every_n_reads = 0;
            memset(&sink, 0, sizeof(sink));
            sink.audio_hash = 2166136261UL;
            sink.video_hash = 2166136261UL;
            opts.backend = PMEDIA_BACKEND_SOFT;
            opts.flags = PMEDIA_OPEN_STREAMING_IO;
            if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_OK) {
                g_media_compressed_error = "MP4 streaming open failed";
                goto fail;
            }
            tsrc.block_every_n_reads = 3;
            wb_seen = 0;
            for (i = 0; i < 800; i++) {
                res = pm_pump(session, 0, 0);
                if (res == PMEDIA_WOULD_BLOCK) { wb_seen++; continue; }
                if (res == PMEDIA_EOF) break;
                if (res != PMEDIA_OK) {
                    g_media_compressed_error = "MP4 streaming pump failed under WOULD_BLOCK";
                    goto fail;
                }
            }
            if (res != PMEDIA_EOF || wb_seen < 1 ||
                sink.video_frames != ref_sink.video_frames ||
                sink.audio_blocks != ref_sink.audio_blocks ||
                sink.video_hash != ref_sink.video_hash ||
                sink.audio_hash != ref_sink.audio_hash) {
                g_media_compressed_error = "MP4 streaming frame/audio hashes diverged from reference";
                goto fail;
            }

            /* Non-zero seek + seek(0) on streaming MP4. */
            tsrc.block_every_n_reads = 0;
            if (pm_seek(session, 100000) != PMEDIA_OK) {
                g_media_compressed_error = "MP4 streaming non-zero seek failed";
                goto fail;
            }
            sink.video_frames = 0;
            sink.audio_blocks = 0;
            for (i = 0; i < 2000; i++) {
                res = pm_pump(session, 0, 0);
                if (res != PMEDIA_OK) break;
            }
            if (res != PMEDIA_EOF || sink.video_frames < 1 || sink.audio_blocks < 1) {
                g_media_compressed_error = "MP4 streaming post-seek decode failed";
                goto fail;
            }
            if (pm_seek(session, 0) != PMEDIA_OK) {
                g_media_compressed_error = "MP4 streaming rewind to 0 failed";
                goto fail;
            }
            sink.video_frames = 0;
            sink.audio_blocks = 0;
            for (i = 0; i < 2000; i++) {
                res = pm_pump(session, 0, 0);
                if (res != PMEDIA_OK) break;
            }
            if (res != PMEDIA_EOF || sink.video_frames != ref_sink.video_frames) {
                g_media_compressed_error = "MP4 streaming rewind frame count mismatch";
                goto fail;
            }
            pm_close(session);
            session = NULL;
            if (progress != NULL) progress("FFmpeg MP4 streaming + WOULD_BLOCK + seek OK");

            /* Non-seekable forward MP3 stream with WOULD_BLOCK + IO error check. */
            free(file_buf);
            file_buf = media_compressed_load(L"mp3-mono.mp3", &file_bytes);
            if (file_buf != NULL && file_bytes > 0) {
                memset(&tsrc, 0, sizeof(tsrc));
                tsrc.data = file_buf;
                tsrc.bytes = file_bytes;
                src_cb.seek = NULL;
                src_cb.tell = NULL;
                src_cb.size_callback = NULL;

                /* Reference memory decode of mp3-mono.mp3. */
                memset(&ref_sink, 0, sizeof(ref_sink));
                ref_sink.audio_hash = 2166136261UL;
                opts.flags = 0;
                if (pm_open(&src_cb, &opts, &ref_out, &session) != PMEDIA_OK) {
                    g_media_compressed_error = "mp3-mono.mp3 memory reference open failed";
                    goto fail;
                }
                while ((res = pm_pump(session, 0, 0)) == PMEDIA_OK) {}
                if (res != PMEDIA_EOF || ref_sink.total_audio_samples < 1) {
                    g_media_compressed_error = "mp3-mono.mp3 memory reference EOF failed";
                    goto fail;
                }
                pm_close(session);
                session = NULL;

                /* Forward-only streaming decode with WOULD_BLOCK. */
                tsrc.pos = 0;
                tsrc.step_bytes = 512;
                tsrc.block_every_n_reads = 0;
                memset(&sink, 0, sizeof(sink));
                sink.audio_hash = 2166136261UL;
                opts.flags = PMEDIA_OPEN_STREAMING_IO;
                if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_OK) {
                    g_media_compressed_error = "mp3-mono.mp3 forward streaming open failed";
                    goto fail;
                }
                if (pm_seek(session, 10000) != PMEDIA_ERROR_NOT_SEEKABLE) {
                    g_media_compressed_error = "mp3-mono.mp3 forward seek did not fail NOT_SEEKABLE";
                    goto fail;
                }
                tsrc.block_every_n_reads = 2;
                wb_seen = 0;
                for (i = 0; i < 600; i++) {
                    res = pm_pump(session, 0, 0);
                    if (res == PMEDIA_WOULD_BLOCK) { wb_seen++; continue; }
                    if (res == PMEDIA_EOF) break;
                    if (res != PMEDIA_OK) {
                        g_media_compressed_error = "mp3-mono.mp3 forward streaming pump failed";
                        goto fail;
                    }
                }
                if (res != PMEDIA_EOF ||
                    sink.total_audio_samples != ref_sink.total_audio_samples ||
                    sink.audio_hash != ref_sink.audio_hash) {
                    g_media_compressed_error = "mp3-mono.mp3 forward streaming hash mismatch";
                    goto fail;
                }
                pm_close(session);
                session = NULL;

                /* IO error fail-closed during streaming pump (use >64 KiB stream
                 * so pm_open does not consume the whole fixture before pump). */
                {
                    unsigned char *big_mp3;
                    int big_bytes;
                    int off;
                    big_bytes = file_bytes * 16;
                    big_mp3 = (unsigned char *)malloc((size_t)big_bytes);
                    if (big_mp3 == NULL) {
                        g_media_compressed_error = "alloc big MP3 buffer failed";
                        goto fail;
                    }
                    for (off = 0; off < big_bytes; off += file_bytes) {
                        memcpy(big_mp3 + off, file_buf, (size_t)file_bytes);
                    }
                    tsrc.data = big_mp3;
                    tsrc.bytes = big_bytes;
                    tsrc.pos = 0;
                    tsrc.step_bytes = 512;
                    tsrc.block_every_n_reads = 0;
                    tsrc.force_io_error = 0;
                    memset(&sink, 0, sizeof(sink));
                    sink.audio_hash = 2166136261UL;
                    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_OK) {
                        free(big_mp3);
                        g_media_compressed_error = "mp3-mono.mp3 IO-error test open failed";
                        goto fail;
                    }
                    tsrc.force_io_error = 1;
                    for (i = 0; i < 256; i++) {
                        res = pm_pump(session, 0, 0);
                        if (res < 0 || res == PMEDIA_EOF) break;
                    }
                    pm_close(session);
                    session = NULL;
                    free(big_mp3);
                    if (res != PMEDIA_ERROR_IO || sink.error_events < 1) {
                        g_media_compressed_error = "streaming IO error did not fail closed with PMEDIA_ERROR_IO";
                        goto fail;
                    }
                }
                if (progress != NULL) progress("FFmpeg MP3 forward streaming + IO fail-closed OK");
            }
        } else if (res != PMEDIA_ERROR_UNSUPPORTED) {
            g_media_compressed_error = "MP4 streaming probe returned unexpected error";
            goto fail;
        }
        if (file_buf != NULL) { free(file_buf); file_buf = NULL; }
    }

    g_media_compressed_error = "Media ABI 1.4 streaming I/O, >16 MiB source, non-zero seek and WOULD_BLOCK contract passed";
    if (progress != NULL) progress(g_media_compressed_error);
    return TRUE;

fail:
    _snprintf(phase, sizeof(phase), "media1403 failure: %s (err=%s)",
              g_media_compressed_error == NULL ? "unknown" : g_media_compressed_error,
              session == NULL ? "no session" : pm_last_error(session));
    phase[sizeof(phase) - 1] = '\0';
    if (progress != NULL) progress(phase);
    if (session != NULL) pm_close(session);
    if (file_buf != NULL) free(file_buf);
    return FALSE;
}

BOOL test1404_media_waveout_sink_clock_contract(void (*progress)(const char *))
{
    media_virtual_wav_source vwav;
    pm_source_callbacks src_cb;
    pm_output_callbacks out_cb;
    pm_open_options opts;
    media_stream_test_sink sink;
    pm_session session;
    pm_position clk1;
    pm_position clk2;
    pm_position clk_pause1;
    pm_position clk_pause2;
    pm_position clk_seek;
    int vol;
    int muted;
    int res;
    int i;
    int wb_seen;
    int rep;
    unsigned char *file_buf;
    int file_bytes;
    char detail[128];
    char phase[256];

    session = NULL;
    file_buf = NULL;
    g_media_compressed_error = "ABI 1.5 version check";

    if (pm_abi_version() < 0x00010005UL) {
        g_media_compressed_error = "pm_abi_version < 0x00010005UL";
        goto fail;
    }

    /* 1. Flag and parameter validation guards (no audio hardware needed).
     *    Use a 2.0s virtual 44.1kHz stereo WAV so hardware wavedev2 DMA rings
     *    plus our 4 WAVEHDR slots always saturate cleanly before EOF. */
    media_virtual_wav_init(&vwav, (pm_position)(44100 * 4 * 2), 44100, 2);
    memset(&src_cb, 0, sizeof(src_cb));
    src_cb.size = sizeof(src_cb);
    src_cb.context = &vwav;
    src_cb.read = media_virtual_wav_read;
    src_cb.seek = media_virtual_wav_seek;
    src_cb.tell = media_virtual_wav_tell;
    src_cb.size_callback = media_virtual_wav_size;

    memset(&sink, 0, sizeof(sink));
    sink.audio_hash = 2166136261UL;
    memset(&out_cb, 0, sizeof(out_cb));
    out_cb.size = sizeof(out_cb);
    out_cb.context = &sink;
    out_cb.audio = media_stream_sink_audio;
    out_cb.video = media_stream_sink_video;
    out_cb.event = media_stream_sink_event;

    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.backend = PMEDIA_BACKEND_SOFT;
    opts.flags = PMEDIA_OPEN_AUDIO_WAVEOUT | PMEDIA_OPEN_SCHEDULE_AUDIO;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_ERROR_ARGUMENT || session != NULL) {
        g_media_compressed_error = "pm_open accepted AUDIO_WAVEOUT | SCHEDULE_AUDIO";
        goto fail;
    }
    opts.flags = PMEDIA_OPEN_AUDIO_WAVEOUT | PMEDIA_OPEN_SCHEDULE_VIDEO;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_ERROR_ARGUMENT || session != NULL) {
        g_media_compressed_error = "pm_open accepted AUDIO_WAVEOUT | SCHEDULE_VIDEO";
        goto fail;
    }
    opts.flags = PMEDIA_OPEN_AUDIO_WAVEOUT | PMEDIA_OPEN_SCHEDULE_AV;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_ERROR_ARGUMENT || session != NULL) {
        g_media_compressed_error = "pm_open accepted AUDIO_WAVEOUT | SCHEDULE_AV";
        goto fail;
    }
    opts.backend = PMEDIA_BACKEND_NATIVE;
    opts.flags = PMEDIA_OPEN_AUDIO_WAVEOUT;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_ERROR_UNSUPPORTED || session != NULL) {
        g_media_compressed_error = "pm_open accepted NATIVE + AUDIO_WAVEOUT";
        goto fail;
    }

    /* Volume/mute/clock argument guards on a plain SOFT session (no hardware). */
    vwav.pos = 0;
    opts.backend = PMEDIA_BACKEND_SOFT;
    opts.flags = PMEDIA_OPEN_STREAMING_IO;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_OK || session == NULL) {
        g_media_compressed_error = "plain SOFT streaming open failed";
        goto fail;
    }
    vol = -1;
    muted = -1;
    if (pm_get_volume(session, &vol) != PMEDIA_OK || vol != PMEDIA_VOLUME_MAX ||
        pm_get_muted(session, &muted) != PMEDIA_OK || muted != 0 ||
        pm_set_volume(session, -1) != PMEDIA_ERROR_ARGUMENT ||
        pm_set_volume(session, PMEDIA_VOLUME_MAX + 1) != PMEDIA_ERROR_ARGUMENT ||
        pm_set_volume(NULL, 0) != PMEDIA_ERROR_ARGUMENT ||
        pm_get_volume(session, NULL) != PMEDIA_ERROR_ARGUMENT ||
        pm_get_muted(session, NULL) != PMEDIA_ERROR_ARGUMENT ||
        pm_get_playback_clock_us(session, NULL) != PMEDIA_ERROR_ARGUMENT ||
        pm_get_playback_clock_us(session, &clk1) != PMEDIA_ERROR_UNSUPPORTED ||
        pm_set_volume(session, 16384) != PMEDIA_OK ||
        pm_get_volume(session, &vol) != PMEDIA_OK || vol != 16384 ||
        pm_set_muted(session, 1) != PMEDIA_OK ||
        pm_get_muted(session, &muted) != PMEDIA_OK || muted != 1) {
        g_media_compressed_error = "volume/mute/clock parameter contract failed";
        goto fail;
    }
    pm_close(session);
    session = NULL;
    if (progress != NULL) progress("ABI 1.5 guards and volume/mute getters OK");

    /* 2. Real multi-buffered WaveOut S16LE playback (muted so test is silent)
     *    combined with PMEDIA_OPEN_STREAMING_IO on a 0.6s 44.1kHz stereo WAV. */
    vwav.pos = 0;
    memset(&sink, 0, sizeof(sink));
    sink.audio_hash = 2166136261UL;
    opts.backend = PMEDIA_BACKEND_AUTO;
    opts.flags = PMEDIA_OPEN_STREAMING_IO | PMEDIA_OPEN_AUDIO_WAVEOUT;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_OK || session == NULL) {
        g_media_compressed_error = "STREAMING_IO | AUDIO_WAVEOUT open failed";
        goto fail;
    }
    if (pm_set_muted(session, 1) != PMEDIA_OK || pm_set_volume(session, 0) != PMEDIA_OK) {
        g_media_compressed_error = "mute/zero volume before WaveOut playback failed";
        goto fail;
    }
    /* Clock is unavailable before first queued audio block. */
    if (pm_get_playback_clock_us(session, &clk1) != PMEDIA_ERROR_UNSUPPORTED) {
        g_media_compressed_error = "playback clock reported before first block";
        goto fail;
    }

    /* Fill the WaveOut driver DMA ring + all 4 WAVEHDR slots and confirm
     * backpressure WOULD_BLOCK. (WinCE wavedev2 drivers can absorb 1-2 initial
     * buffers into their hardware DMA FIFO before holding WHDR_DONE.) */
    wb_seen = 0;
    for (i = 0; i < 32; i++) {
        res = pm_pump(session, 0, 0);
        if (res == PMEDIA_WOULD_BLOCK) { wb_seen++; break; }
        if (res != PMEDIA_OK) {
            g_media_compressed_error = "WaveOut sink initial queue fill failed";
            goto fail;
        }
    }
    if (wb_seen < 1 || sink.audio_blocks < 4) {
        _snprintf(detail, sizeof(detail),
                  "4-slot WaveOut sink did not exercise backpressure (wb=%d blocks=%d res=%d)",
                  wb_seen, sink.audio_blocks, res);
        detail[sizeof(detail) - 1] = '\0';
        g_media_compressed_error = detail;
        goto fail;
    }
    clk1 = -1;
    if (pm_get_playback_clock_us(session, &clk1) != PMEDIA_OK || clk1 < 0) {
        g_media_compressed_error = "initial hardware playback clock query failed";
        goto fail;
    }

    /* Advance up to ~400ms while pumping and verify monotonic hardware clock progress. */
    clk2 = clk1;
    for (i = 0; i < 40; i++) {
        Sleep(10);
        res = pm_pump(session, 0, 0);
        if (res < 0) {
            g_media_compressed_error = "WaveOut sink pump failed during active playback";
            goto fail;
        }
        if (pm_get_playback_clock_us(session, &clk_seek) != PMEDIA_OK || clk_seek < clk2) {
            g_media_compressed_error = "hardware playback clock moved backward";
            goto fail;
        }
        clk2 = clk_seek;
        if (clk2 > clk1 + 40000) break;
    }
    if (clk2 <= clk1) {
        g_media_compressed_error = "hardware playback clock did not advance";
        goto fail;
    }

    /* Pause/resume hardware clock stability check. */
    if (pm_pause(session) != PMEDIA_OK || pm_pump(session, 0, 0) != PMEDIA_OK) {
        g_media_compressed_error = "WaveOut sink pause failed";
        goto fail;
    }
    if (pm_get_playback_clock_us(session, &clk_pause1) != PMEDIA_OK) {
        g_media_compressed_error = "clock query while paused failed";
        goto fail;
    }
    Sleep(45);
    if (pm_get_playback_clock_us(session, &clk_pause2) != PMEDIA_OK ||
        clk_pause2 < clk_pause1 || clk_pause2 > clk_pause1 + 30000) {
        g_media_compressed_error = "hardware clock drifted unexpectedly while paused";
        goto fail;
    }
    if (pm_resume(session) != PMEDIA_OK ||
        pm_set_muted(session, 0) != PMEDIA_OK ||
        pm_set_volume(session, 0) != PMEDIA_OK) {
        g_media_compressed_error = "WaveOut sink resume or volume update failed";
        goto fail;
    }

    /* Non-zero seek to 1850ms resets WaveOut and re-anchors clock near 1850ms. */
    if (pm_seek(session, (pm_position)1850000) != PMEDIA_OK) {
        g_media_compressed_error = "WaveOut sink non-zero seek failed";
        goto fail;
    }
    if (pm_get_playback_clock_us(session, &clk_seek) != PMEDIA_ERROR_UNSUPPORTED) {
        g_media_compressed_error = "clock was not cleared after seek reset";
        goto fail;
    }
    if (pm_pump(session, 0, 0) != PMEDIA_OK ||
        pm_get_playback_clock_us(session, &clk_seek) != PMEDIA_OK ||
        clk_seek < 1840000 || clk_seek > 1900000) {
        g_media_compressed_error = "post-seek hardware clock anchor out of range";
        goto fail;
    }

    /* Drain tail through hardware playback to clean EOF (only after buffers finish). */
    wb_seen = 0;
    res = PMEDIA_OK;
    for (i = 0; i < 400; i++) {
        res = pm_pump(session, 0, 0);
        if (res == PMEDIA_EOF) break;
        if (res == PMEDIA_WOULD_BLOCK) {
            wb_seen++;
            Sleep(10);
            continue;
        }
        if (res != PMEDIA_OK) {
            g_media_compressed_error = "WaveOut sink drain failed before EOF";
            goto fail;
        }
    }
    if (res != PMEDIA_EOF || wb_seen < 1 || sink.eof_events != 1 || sink.error_events != 0) {
        g_media_compressed_error = "WaveOut sink did not drain cleanly to single EOF";
        goto fail;
    }
    if (pm_stop(session) != PMEDIA_OK ||
        pm_get_playback_clock_us(session, &clk1) != PMEDIA_ERROR_STATE) {
        g_media_compressed_error = "stopped session clock state guard failed";
        goto fail;
    }
    if (pm_close(session) != PMEDIA_OK) {
        g_media_compressed_error = "WaveOut sink close failed";
        goto fail;
    }
    session = NULL;
    if (progress != NULL) progress("streaming WAV WaveOut sink + clock + pause + seek + drain OK");

    /* 3. Repeated independent open/play/close cycles (zero waveOutClose deadlock/leak). */
    for (rep = 0; rep < 3; rep++) {
        vwav.pos = 0;
        memset(&sink, 0, sizeof(sink));
        if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_OK || session == NULL) {
            g_media_compressed_error = "repeated WaveOut sink open failed";
            goto fail;
        }
        pm_set_muted(session, 1);
        for (i = 0; i < 3; i++) {
            res = pm_pump(session, 0, 0);
            if (res < 0) {
                g_media_compressed_error = "repeated WaveOut sink pump failed";
                goto fail;
            }
        }
        if (pm_close(session) != PMEDIA_OK) {
            g_media_compressed_error = "repeated WaveOut sink close failed";
            goto fail;
        }
        session = NULL;
    }
    if (progress != NULL) progress("repeated WaveOut sink open/close cycles OK");

    /* 4. Compressed FFmpeg MP3 streaming + WaveOut sink when FFmpeg is compiled in. */
    file_buf = media_compressed_load(L"mp3-mono.mp3", &file_bytes);
    if (file_buf != NULL && file_bytes > 0) {
        media_throttled_buf_source tsrc;
        memset(&tsrc, 0, sizeof(tsrc));
        tsrc.data = file_buf;
        tsrc.bytes = file_bytes;
        memset(&src_cb, 0, sizeof(src_cb));
        src_cb.size = sizeof(src_cb);
        src_cb.context = &tsrc;
        src_cb.read = media_throttled_read;
        src_cb.seek = media_throttled_seek;
        src_cb.tell = media_throttled_tell;
        src_cb.size_callback = media_throttled_size;

        memset(&sink, 0, sizeof(sink));
        opts.backend = PMEDIA_BACKEND_AUTO;
        opts.flags = PMEDIA_OPEN_STREAMING_IO | PMEDIA_OPEN_AUDIO_WAVEOUT;
        res = pm_open(&src_cb, &opts, &out_cb, &session);
        if (res == PMEDIA_OK && session != NULL) {
            pm_set_muted(session, 1);
            for (i = 0; i < 400; i++) {
                res = pm_pump(session, 0, 0);
                if (res == PMEDIA_EOF) break;
                if (res == PMEDIA_WOULD_BLOCK) { Sleep(10); continue; }
                if (res != PMEDIA_OK) {
                    g_media_compressed_error = "MP3 WaveOut sink pump failed";
                    goto fail;
                }
            }
            if (res != PMEDIA_EOF || sink.audio_blocks < 1 || sink.eof_events != 1) {
                g_media_compressed_error = "MP3 WaveOut sink did not complete cleanly";
                goto fail;
            }
            pm_close(session);
            session = NULL;
            if (progress != NULL) progress("FFmpeg MP3 streaming WaveOut sink OK");
        } else if (res != PMEDIA_ERROR_UNSUPPORTED) {
            g_media_compressed_error = "MP3 WaveOut sink open returned unexpected error";
            goto fail;
        }
        free(file_buf);
        file_buf = NULL;
    }

    g_media_compressed_error = "Media ABI 1.5 generic WaveOut S16LE sink, hardware clock and volume contract passed";
    if (progress != NULL) progress(g_media_compressed_error);
    return TRUE;

fail:
    _snprintf(phase, sizeof(phase), "media1404 failure: %s (err=%s)",
              g_media_compressed_error == NULL ? "unknown" : g_media_compressed_error,
              session == NULL ? "no session" : pm_last_error(session));
    phase[sizeof(phase) - 1] = '\0';
    if (progress != NULL) progress(phase);
    if (session != NULL) pm_close(session);
    if (file_buf != NULL) free(file_buf);
    return FALSE;
}

static int media1405_clamp8(int v)
{
    int s = v >> 8;
    if (s < 0) return 0;
    if (s > 255) return 255;
    return s;
}

static void media1405_ref_rgb565(unsigned short *dst, int dst_stride,
                                 const unsigned char *y_plane, int y_stride,
                                 const unsigned char *u_plane, int u_stride,
                                 const unsigned char *v_plane, int v_stride,
                                 int w, int h, int full_range)
{
    int y, x;
    for (y = 0; y < h; y += 2) {
        const unsigned char *y0 = y_plane + y * y_stride;
        const unsigned char *y1 = (y + 1 < h) ? (y0 + y_stride) : NULL;
        const unsigned char *up = u_plane + (y >> 1) * u_stride;
        const unsigned char *vp = v_plane + (y >> 1) * v_stride;
        unsigned short *d0 = dst + y * dst_stride;
        unsigned short *d1 = (y1 != NULL) ? (d0 + dst_stride) : NULL;
        for (x = 0; x < w; x += 2) {
            int d = (int)up[x >> 1] - 128;
            int e = (int)vp[x >> 1] - 128;
            int r_off = full_range ? (359 * e) : (409 * e);
            int g_off = full_range ? (-88 * d - 183 * e) : (-100 * d - 208 * e);
            int b_off = full_range ? (454 * d) : (516 * d);
            int yv, r, g, b;

            yv = full_range ? (((int)y0[x] << 8) + 128) : (298 * ((int)y0[x] - 16) + 128);
            r = media1405_clamp8(yv + r_off);
            g = media1405_clamp8(yv + g_off);
            b = media1405_clamp8(yv + b_off);
            d0[x] = (unsigned short)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
            if (x + 1 < w) {
                yv = full_range ? (((int)y0[x + 1] << 8) + 128) : (298 * ((int)y0[x + 1] - 16) + 128);
                r = media1405_clamp8(yv + r_off);
                g = media1405_clamp8(yv + g_off);
                b = media1405_clamp8(yv + b_off);
                d0[x + 1] = (unsigned short)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
            }
            if (y1 != NULL) {
                yv = full_range ? (((int)y1[x] << 8) + 128) : (298 * ((int)y1[x] - 16) + 128);
                r = media1405_clamp8(yv + r_off);
                g = media1405_clamp8(yv + g_off);
                b = media1405_clamp8(yv + b_off);
                d1[x] = (unsigned short)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
                if (x + 1 < w) {
                    yv = full_range ? (((int)y1[x + 1] << 8) + 128) : (298 * ((int)y1[x + 1] - 16) + 128);
                    r = media1405_clamp8(yv + r_off);
                    g = media1405_clamp8(yv + g_off);
                    b = media1405_clamp8(yv + b_off);
                    d1[x + 1] = (unsigned short)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
                }
            }
        }
    }
}

typedef struct media1405_video_sink {
    int video_frames;
    int audio_blocks;
    int eof_events;
    int error_events;
    int rgb565_convert_ok;
    unsigned long rgb565_hash;
    pm_position last_video_pts;
    unsigned short *rgb565_buf;
    int rgb565_cap;
} media1405_video_sink;

static int media1405_on_video(void *opaque, const pm_video_frame *frame)
{
    media1405_video_sink *s;
    s = (media1405_video_sink *)opaque;
    if (s == NULL || frame == NULL) return -1;
    s->video_frames++;
    s->last_video_pts = frame->pts_us;
    if (s->rgb565_buf != NULL && frame->width * frame->height <= s->rgb565_cap) {
        if (pm_convert_video_rgb565(frame, s->rgb565_buf, frame->width) == PMEDIA_OK) {
            int i;
            unsigned long h;
            h = 2166136261UL;
            for (i = 0; i < frame->width * frame->height; i += 7) {
                h ^= (unsigned long)s->rgb565_buf[i];
                h *= 16777619UL;
            }
            s->rgb565_hash = h;
            s->rgb565_convert_ok++;
        }
    }
    return PMEDIA_OK;
}

static int media1405_on_audio(void *opaque, const pm_audio_block *block)
{
    media1405_video_sink *s;
    s = (media1405_video_sink *)opaque;
    if (s == NULL || block == NULL) return -1;
    s->audio_blocks++;
    return PMEDIA_OK;
}

static void media1405_on_event(void *opaque, int event, int value)
{
    media1405_video_sink *s;
    (void)value;
    s = (media1405_video_sink *)opaque;
    if (s == NULL) return;
    if (event == PMEDIA_EVENT_EOF) s->eof_events++;
    else if (event == PMEDIA_EVENT_ERROR) s->error_events++;
}

BOOL test1405_media_rgb565_and_av_sync_contract(void (*progress)(const char *))
{
    unsigned char *y_buf;
    unsigned char *u_buf;
    unsigned char *v_buf;
    unsigned short *dst_ref;
    unsigned short *dst_base;
    unsigned short *dst_accel;
    unsigned short *vid_rgb;
    unsigned char *file_buf;
    int file_bytes;
    pm_video_frame frame;
    pm_sync_stats stats;
    media_virtual_wav_source vwav;
    pm_source_callbacks src_cb;
    pm_output_callbacks out_cb;
    pm_open_options opts;
    media1405_video_sink vsink;
    pm_session session;
    int fr;
    int i;
    int res;
    int wb_seen;
    char phase[256];

    y_buf = NULL;
    u_buf = NULL;
    v_buf = NULL;
    dst_ref = NULL;
    dst_base = NULL;
    dst_accel = NULL;
    vid_rgb = NULL;
    file_buf = NULL;
    session = NULL;

    g_media_compressed_error = "ABI 1.6 version check";
    if (pm_abi_version() != 0x00010006UL) {
        g_media_compressed_error = "pm_abi_version != 0x00010006UL";
        goto fail;
    }

    /* 1. pm_convert_video_rgb565 argument guards & bit-exact limited/full + P4 A/B. */
    y_buf = (unsigned char *)malloc(256);
    u_buf = (unsigned char *)malloc(128);
    v_buf = (unsigned char *)malloc(128);
    dst_ref = (unsigned short *)malloc(256 * sizeof(unsigned short));
    dst_base = (unsigned short *)malloc(256 * sizeof(unsigned short));
    dst_accel = (unsigned short *)malloc(256 * sizeof(unsigned short));
    if (y_buf == NULL || u_buf == NULL || v_buf == NULL ||
        dst_ref == NULL || dst_base == NULL || dst_accel == NULL) {
        g_media_compressed_error = "OOM allocating RGB565 test buffers";
        goto fail;
    }
    for (i = 0; i < 256; i++) y_buf[i] = (unsigned char)((i * 37 + 13) & 0xFF);
    for (i = 0; i < 128; i++) {
        u_buf[i] = (unsigned char)((i * 71 + 29) & 0xFF);
        v_buf[i] = (unsigned char)((i * 113 + 7) & 0xFF);
    }

    memset(&frame, 0, sizeof(frame));
    frame.size = sizeof(frame);
    frame.format = PMEDIA_PIXEL_I420;
    frame.width = 7;
    frame.height = 5;
    frame.stride[0] = 11;
    frame.stride[1] = 6;
    frame.stride[2] = 7;
    frame.plane[0] = y_buf;
    frame.plane[1] = u_buf;
    frame.plane[2] = v_buf;

    if (pm_convert_video_rgb565(NULL, dst_base, 13) != PMEDIA_ERROR_ARGUMENT ||
        pm_convert_video_rgb565(&frame, NULL, 13) != PMEDIA_ERROR_ARGUMENT ||
        pm_convert_video_rgb565(&frame, dst_base, 6) != PMEDIA_ERROR_ARGUMENT) {
        g_media_compressed_error = "pm_convert_video_rgb565 arg guard failed";
        goto fail;
    }
    frame.format = 99;
    if (pm_convert_video_rgb565(&frame, dst_base, 13) != PMEDIA_ERROR_UNSUPPORTED) {
        g_media_compressed_error = "pm_convert_video_rgb565 format guard failed";
        goto fail;
    }
    frame.format = PMEDIA_PIXEL_I420;
    frame.stride[1] = 3; /* < (7+1)/2 == 4 */
    if (pm_convert_video_rgb565(&frame, dst_base, 13) != PMEDIA_ERROR_ARGUMENT) {
        g_media_compressed_error = "pm_convert_video_rgb565 chroma stride guard failed";
        goto fail;
    }
    frame.stride[1] = 6;

    /* Odd 7x5 with non-tight strides + canary outside [0..width-1] + P4 A/B. */
    for (fr = 0; fr <= 1; fr++) {
        frame.flags = fr ? PMEDIA_FRAME_FULL_RANGE : 0UL;
        for (i = 0; i < 256; i++) {
            dst_ref[i] = 0x5AA5U;
            dst_base[i] = 0x5AA5U;
            dst_accel[i] = 0x5AA5U;
        }
        media1405_ref_rgb565(dst_ref, 13, y_buf, 11, u_buf, 6, v_buf, 7, 7, 5, fr);

        PositronAccel_SelectMode(POSITRON_ACCEL_MODE_NONE);
        if (pm_convert_video_rgb565(&frame, dst_base, 13) != PMEDIA_OK) {
            PositronAccel_SelectMode(POSITRON_ACCEL_MODE_AUTO);
            g_media_compressed_error = "pm_convert_video_rgb565 baseline failed";
            goto fail;
        }
        PositronAccel_SelectMode(POSITRON_ACCEL_MODE_AUTO);
        if (pm_convert_video_rgb565(&frame, dst_accel, 13) != PMEDIA_OK) {
            g_media_compressed_error = "pm_convert_video_rgb565 accel failed";
            goto fail;
        }
        if (memcmp(dst_ref, dst_base, 256 * sizeof(unsigned short)) != 0 ||
            memcmp(dst_ref, dst_accel, 256 * sizeof(unsigned short)) != 0) {
            g_media_compressed_error = "pm_convert_video_rgb565 odd 7x5 bit-exact mismatch";
            goto fail;
        }
    }

    /* Even 16x8 full sweep limited & full range. */
    frame.width = 16;
    frame.height = 8;
    frame.stride[0] = 16;
    frame.stride[1] = 8;
    frame.stride[2] = 8;
    for (fr = 0; fr <= 1; fr++) {
        frame.flags = fr ? PMEDIA_FRAME_FULL_RANGE : 0UL;
        memset(dst_ref, 0xCC, 256 * sizeof(unsigned short));
        memset(dst_accel, 0xCC, 256 * sizeof(unsigned short));
        media1405_ref_rgb565(dst_ref, 16, y_buf, 16, u_buf, 8, v_buf, 8, 16, 8, fr);
        if (pm_convert_video_rgb565(&frame, dst_accel, 16) != PMEDIA_OK ||
            memcmp(dst_ref, dst_accel, 128 * sizeof(unsigned short)) != 0) {
            g_media_compressed_error = "pm_convert_video_rgb565 16x8 bit-exact mismatch";
            goto fail;
        }
    }
    if (progress != NULL) progress("pm_convert_video_rgb565 guards + odd/even limited/full + P4 A/B OK");

    /* 2. PMEDIA_OPEN_SYNC_AV flag guards & pm_get_sync_stats on WAV + WaveOut. */
    media_virtual_wav_init(&vwav, (pm_position)(44100 * 4 * 5 / 10), 44100, 2);
    memset(&src_cb, 0, sizeof(src_cb));
    src_cb.size = sizeof(src_cb);
    src_cb.context = &vwav;
    src_cb.read = media_virtual_wav_read;
    src_cb.seek = media_virtual_wav_seek;
    src_cb.tell = media_virtual_wav_tell;
    src_cb.size_callback = media_virtual_wav_size;

    memset(&vsink, 0, sizeof(vsink));
    memset(&out_cb, 0, sizeof(out_cb));
    out_cb.size = sizeof(out_cb);
    out_cb.context = &vsink;
    out_cb.video = media1405_on_video;
    out_cb.audio = media1405_on_audio;
    out_cb.event = media1405_on_event;

    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.backend = PMEDIA_BACKEND_SOFT;
    opts.flags = PMEDIA_OPEN_SYNC_AV | PMEDIA_OPEN_SCHEDULE_VIDEO;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_ERROR_ARGUMENT || session != NULL) {
        g_media_compressed_error = "pm_open accepted SYNC_AV | SCHEDULE_VIDEO";
        goto fail;
    }
    opts.flags = PMEDIA_OPEN_SYNC_AV | PMEDIA_OPEN_SCHEDULE_AUDIO;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_ERROR_ARGUMENT || session != NULL) {
        g_media_compressed_error = "pm_open accepted SYNC_AV | SCHEDULE_AUDIO";
        goto fail;
    }
    opts.flags = PMEDIA_OPEN_SYNC_AV | PMEDIA_OPEN_SCHEDULE_AV;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_ERROR_ARGUMENT || session != NULL) {
        g_media_compressed_error = "pm_open accepted SYNC_AV | SCHEDULE_AV";
        goto fail;
    }
    opts.backend = PMEDIA_BACKEND_NATIVE;
    opts.flags = PMEDIA_OPEN_SYNC_AV;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_ERROR_UNSUPPORTED || session != NULL) {
        g_media_compressed_error = "pm_open accepted NATIVE + SYNC_AV";
        goto fail;
    }

    /* pm_get_sync_stats rejects non-SYNC_AV sessions. */
    vwav.pos = 0;
    opts.backend = PMEDIA_BACKEND_SOFT;
    opts.flags = PMEDIA_OPEN_STREAMING_IO;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_OK || session == NULL) {
        g_media_compressed_error = "non-SYNC_AV open failed";
        goto fail;
    }
    memset(&stats, 0, sizeof(stats));
    stats.size = sizeof(stats);
    if (pm_get_sync_stats(NULL, &stats) != PMEDIA_ERROR_ARGUMENT ||
        pm_get_sync_stats(session, NULL) != PMEDIA_ERROR_ARGUMENT ||
        pm_get_sync_stats(session, &stats) != PMEDIA_ERROR_UNSUPPORTED) {
        g_media_compressed_error = "pm_get_sync_stats non-SYNC_AV guard failed";
        goto fail;
    }
    stats.size = 4;
    if (pm_get_sync_stats(session, &stats) != PMEDIA_ERROR_ARGUMENT) {
        g_media_compressed_error = "pm_get_sync_stats size guard failed";
        goto fail;
    }
    pm_close(session);
    session = NULL;

    /* WAV + STREAMING_IO | AUDIO_WAVEOUT | SYNC_AV muted clock & seek reset. */
    vwav.pos = 0;
    memset(&vsink, 0, sizeof(vsink));
    opts.backend = PMEDIA_BACKEND_AUTO;
    opts.flags = PMEDIA_OPEN_STREAMING_IO | PMEDIA_OPEN_AUDIO_WAVEOUT | PMEDIA_OPEN_SYNC_AV;
    if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_OK || session == NULL) {
        g_media_compressed_error = "WAV SYNC_AV | AUDIO_WAVEOUT open failed";
        goto fail;
    }
    pm_set_muted(session, 1);
    if (pm_pump(session, -1, 0) != PMEDIA_ERROR_ARGUMENT) {
        g_media_compressed_error = "SYNC_AV accepted negative clock_us";
        goto fail;
    }
    if (pm_pump(session, 10000, 0) != PMEDIA_OK ||
        pm_pump(session, 5000, 0) != PMEDIA_ERROR_ARGUMENT) {
        g_media_compressed_error = "SYNC_AV accepted backward clock_us";
        goto fail;
    }
    for (i = 0; i < 6; i++) {
        res = pm_pump(session, 10000 + (pm_position)i * 10000, 0);
        if (res < 0) {
            g_media_compressed_error = "WAV SYNC_AV pump failed";
            goto fail;
        }
    }
    Sleep(35);
    memset(&stats, 0, sizeof(stats));
    stats.size = sizeof(stats);
    if (pm_get_sync_stats(session, &stats) != PMEDIA_OK ||
        stats.master_clock_us <= 0 || stats.suggested_wait_ms != 0) {
        g_media_compressed_error = "WAV SYNC_AV master clock stats failed";
        goto fail;
    }
    if (pm_seek(session, 200000) != PMEDIA_OK) {
        g_media_compressed_error = "WAV SYNC_AV seek failed";
        goto fail;
    }
    memset(&stats, 0, sizeof(stats));
    stats.size = sizeof(stats);
    if (pm_get_sync_stats(session, &stats) != PMEDIA_OK ||
        stats.master_clock_us != 0 || stats.last_video_pts_us != -1) {
        g_media_compressed_error = "WAV SYNC_AV post-seek stats did not reset";
        goto fail;
    }
    pm_close(session);
    session = NULL;
    if (progress != NULL) progress("SYNC_AV guards + WAV audio-master stats OK");

    /* 3. FFmpeg MP4 (baseline-aac.mp4: 3 video frames @ 0/200/400ms + 29 AAC)
     *    tests early hold, on-time presentation, RGB565 conversion of real
     *    H.264 I420 frame, Tier 1/Tier 2 late-frame dropping, seek re-anchor,
     *    and muted Audio-Master WaveOut playback when FFmpeg is compiled in. */
    file_buf = media_compressed_load(L"baseline-aac.mp4", &file_bytes);
    if (file_buf != NULL && file_bytes > 0) {
        media_throttled_buf_source tsrc;
        unsigned long prev_dropped;
        unsigned long prev_presented;

        memset(&tsrc, 0, sizeof(tsrc));
        tsrc.data = file_buf;
        tsrc.bytes = file_bytes;
        memset(&src_cb, 0, sizeof(src_cb));
        src_cb.size = sizeof(src_cb);
        src_cb.context = &tsrc;
        src_cb.read = media_throttled_read;
        src_cb.seek = media_throttled_seek;
        src_cb.tell = media_throttled_tell;
        src_cb.size_callback = media_throttled_size;

        vid_rgb = (unsigned short *)malloc(320 * 240 * sizeof(unsigned short));
        if (vid_rgb == NULL) {
            g_media_compressed_error = "OOM allocating 320x240 RGB565 buffer";
            goto fail;
        }
        memset(&vsink, 0, sizeof(vsink));
        vsink.rgb565_buf = vid_rgb;
        vsink.rgb565_cap = 320 * 240;

        opts.backend = PMEDIA_BACKEND_SOFT;
        opts.flags = PMEDIA_OPEN_STREAMING_IO | PMEDIA_OPEN_SYNC_AV;
        res = pm_open(&src_cb, &opts, &out_cb, &session);
        if (res == PMEDIA_OK && session != NULL) {
            /* 3a. Pump at clock=0 until frame 0 is presented (and RGB565 converted). */
            for (i = 0; i < 64 && vsink.video_frames < 1; i++) {
                res = pm_pump(session, 0, 0);
                if (res < 0) {
                    g_media_compressed_error = "MP4 SYNC_AV frame 0 pump failed";
                    goto fail;
                }
            }
            if (vsink.video_frames != 1 || vsink.rgb565_convert_ok != 1 ||
                vsink.last_video_pts != 0) {
                g_media_compressed_error = "MP4 SYNC_AV frame 0 presentation/RGB565 failed";
                goto fail;
            }

            /* 3b. Pump at clock=50ms: frame 1 (pts=200ms, diff=+150ms > +15ms) must HOLD. */
            wb_seen = 0;
            for (i = 0; i < 64; i++) {
                res = pm_pump(session, 50000, 0);
                if (res == PMEDIA_WOULD_BLOCK) { wb_seen++; break; }
                if (res < 0) {
                    g_media_compressed_error = "MP4 SYNC_AV early hold pump failed";
                    goto fail;
                }
            }
            memset(&stats, 0, sizeof(stats));
            stats.size = sizeof(stats);
            if (wb_seen < 1 || vsink.video_frames != 1 ||
                pm_get_sync_stats(session, &stats) != PMEDIA_OK ||
                stats.frames_presented != 1 ||
                stats.suggested_wait_ms < 1 || stats.suggested_wait_ms > 50) {
                g_media_compressed_error = "MP4 SYNC_AV early frame was not held with suggested_wait_ms";
                goto fail;
            }

            /* 3c. Advance clock to 195ms (diff=+5ms <= +15ms): frame 1 presents on time! */
            for (i = 0; i < 16 && vsink.video_frames < 2; i++) {
                res = pm_pump(session, 195000, 0);
                if (res < 0) {
                    g_media_compressed_error = "MP4 SYNC_AV on-time frame 1 pump failed";
                    goto fail;
                }
            }
            if (vsink.video_frames != 2 || vsink.last_video_pts != 200000) {
                g_media_compressed_error = "MP4 SYNC_AV frame 1 did not present at 195ms";
                goto fail;
            }

            /* 3d. Seek to 0, present frame 0, then jump clock to 300ms -> frame 1
             *     (pts=200ms, diff=-100ms in [-250ms, -40ms)) MUST render-drop! */
            if (pm_seek(session, 0) != PMEDIA_OK) {
                g_media_compressed_error = "MP4 SYNC_AV seek(0) failed";
                goto fail;
            }
            memset(&stats, 0, sizeof(stats));
            stats.size = sizeof(stats);
            if (pm_get_sync_stats(session, &stats) != PMEDIA_OK ||
                stats.suggested_wait_ms != 0 || stats.last_video_pts_us != -1) {
                g_media_compressed_error = "MP4 SYNC_AV post-seek stats did not reset";
                goto fail;
            }
            prev_presented = stats.frames_presented;
            prev_dropped = stats.frames_dropped_render;
            vsink.video_frames = 0;
            for (i = 0; i < 64 && vsink.video_frames < 1; i++) {
                res = pm_pump(session, 0, 0);
                if (res < 0) {
                    g_media_compressed_error = "MP4 SYNC_AV post-seek frame 0 failed";
                    goto fail;
                }
            }
            if (vsink.video_frames != 1) {
                g_media_compressed_error = "MP4 SYNC_AV post-seek frame 0 not presented";
                goto fail;
            }
            /* Jump clock to 300ms -> frame 1 (200ms) drops, frame 2 (400ms) holds! */
            wb_seen = 0;
            for (i = 0; i < 64; i++) {
                res = pm_pump(session, 300000, 0);
                if (res == PMEDIA_WOULD_BLOCK) { wb_seen++; break; }
                if (res < 0) {
                    g_media_compressed_error = "MP4 SYNC_AV Tier 1 drop pump failed";
                    goto fail;
                }
            }
            memset(&stats, 0, sizeof(stats));
            stats.size = sizeof(stats);
            if (pm_get_sync_stats(session, &stats) != PMEDIA_OK ||
                stats.frames_dropped_render < prev_dropped + 1 ||
                stats.frames_presented != prev_presented + 1 ||
                vsink.video_frames != 1) {
                g_media_compressed_error = "MP4 SYNC_AV Tier 1 late frame was not render-dropped";
                goto fail;
            }

            /* Advance clock to 400ms -> frame 2 (400ms) presents cleanly! */
            for (i = 0; i < 64 && vsink.video_frames < 2; i++) {
                res = pm_pump(session, 400000, 0);
                if (res < 0) {
                    g_media_compressed_error = "MP4 SYNC_AV recovery frame 2 failed";
                    goto fail;
                }
            }
            if (vsink.video_frames != 2 || vsink.last_video_pts != 400000) {
                g_media_compressed_error = "MP4 SYNC_AV did not recover on frame 2";
                goto fail;
            }

            /* 3e. Seek to 0, jump clock to 900ms -> Tier 2 severe late (<-250ms) drops & EOF. */
            if (pm_seek(session, 0) != PMEDIA_OK) {
                g_media_compressed_error = "MP4 SYNC_AV Tier 2 seek(0) failed";
                goto fail;
            }
            vsink.video_frames = 0;
            for (i = 0; i < 64 && vsink.video_frames < 1; i++) {
                res = pm_pump(session, 0, 0);
                if (res < 0) {
                    g_media_compressed_error = "MP4 SYNC_AV Tier 2 frame 0 failed";
                    goto fail;
                }
            }
            res = PMEDIA_OK;
            for (i = 0; i < 200; i++) {
                res = pm_pump(session, 900000, 0);
                if (res == PMEDIA_EOF) break;
                if (res < 0) {
                    g_media_compressed_error = "MP4 SYNC_AV Tier 2 severe late failed";
                    goto fail;
                }
            }
            if (res != PMEDIA_EOF || vsink.video_frames != 1) {
                g_media_compressed_error = "MP4 SYNC_AV Tier 2 did not drop late frames to EOF";
                goto fail;
            }
            pm_close(session);
            session = NULL;
            if (progress != NULL) progress("FFmpeg MP4 SYNC_AV early-hold + Tier1/Tier2 drop + RGB565 OK");

            /* 3f. Real Audio-Master WaveOut + SYNC_AV muted playback on baseline-aac.mp4. */
            tsrc.pos = 0;
            memset(&vsink, 0, sizeof(vsink));
            vsink.rgb565_buf = vid_rgb;
            vsink.rgb565_cap = 320 * 240;
            opts.backend = PMEDIA_BACKEND_AUTO;
            opts.flags = PMEDIA_OPEN_STREAMING_IO | PMEDIA_OPEN_AUDIO_WAVEOUT | PMEDIA_OPEN_SYNC_AV;
            if (pm_open(&src_cb, &opts, &out_cb, &session) != PMEDIA_OK || session == NULL) {
                g_media_compressed_error = "MP4 Audio-Master WaveOut + SYNC_AV open failed";
                goto fail;
            }
            pm_set_muted(session, 1);
            res = PMEDIA_OK;
            for (i = 0; i < 400; i++) {
                res = pm_pump(session, 0, 0);
                if (res == PMEDIA_EOF) break;
                if (res == PMEDIA_WOULD_BLOCK) { Sleep(10); continue; }
                if (res < 0) {
                    g_media_compressed_error = "MP4 Audio-Master WaveOut + SYNC_AV pump failed";
                    goto fail;
                }
            }
            memset(&stats, 0, sizeof(stats));
            stats.size = sizeof(stats);
            if (res != PMEDIA_EOF || vsink.eof_events != 1 || vsink.error_events != 0 ||
                vsink.video_frames < 1 || vsink.audio_blocks < 1 ||
                pm_get_sync_stats(session, &stats) != PMEDIA_OK ||
                stats.frames_presented < 1) {
                g_media_compressed_error = "MP4 Audio-Master WaveOut + SYNC_AV completion failed";
                goto fail;
            }
            pm_close(session);
            session = NULL;
            if (progress != NULL) progress("FFmpeg MP4 Audio-Master WaveOut + SYNC_AV muted playback OK");
        } else if (res != PMEDIA_ERROR_UNSUPPORTED) {
            g_media_compressed_error = "MP4 SYNC_AV open returned unexpected error";
            goto fail;
        }
        free(vid_rgb);
        vid_rgb = NULL;
        free(file_buf);
        file_buf = NULL;
    }

    free(y_buf); free(u_buf); free(v_buf);
    free(dst_ref); free(dst_base); free(dst_accel);
    g_media_compressed_error = "Media ABI 1.6 RGB565 conversion, P4 accel A/B, and A/V sync contract passed";
    if (progress != NULL) progress(g_media_compressed_error);
    return TRUE;

fail:
    _snprintf(phase, sizeof(phase), "media1405 failure: %s (err=%s)",
              g_media_compressed_error == NULL ? "unknown" : g_media_compressed_error,
              session == NULL ? "no session" : pm_last_error(session));
    phase[sizeof(phase) - 1] = '\0';
    if (progress != NULL) progress(phase);
    if (session != NULL) pm_close(session);
    if (vid_rgb != NULL) free(vid_rgb);
    if (file_buf != NULL) free(file_buf);
    if (y_buf != NULL) free(y_buf);
    if (u_buf != NULL) free(u_buf);
    if (v_buf != NULL) free(v_buf);
    if (dst_ref != NULL) free(dst_ref);
    if (dst_base != NULL) free(dst_base);
    if (dst_accel != NULL) free(dst_accel);
    return FALSE;
}
