#ifndef POSITRON_MEDIA_WAVEOUT_H
#define POSITRON_MEDIA_WAVEOUT_H

#include "positron_media.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pmedia_waveout pmedia_waveout;
typedef struct pmedia_waveout_sink pmedia_waveout_sink;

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
                        int error_text_bytes);
void pmedia_waveout_close(pmedia_waveout *context);
int pmedia_waveout_pump(pmedia_waveout *context, int max_frames);
int pmedia_waveout_pause(pmedia_waveout *context);
int pmedia_waveout_resume(pmedia_waveout *context);
int pmedia_waveout_stop(pmedia_waveout *context);
int pmedia_waveout_seek(pmedia_waveout *context, pm_position position_us);
int pmedia_waveout_get_clock_us(pmedia_waveout *context, pm_position *out_clock_us);

/* Generic multi-buffered S16LE WaveOut sink for all software-decoded audio. */
pmedia_waveout_sink *pmedia_waveout_sink_create(void);
void pmedia_waveout_sink_close(pmedia_waveout_sink *sink);
int pmedia_waveout_sink_collect(pmedia_waveout_sink *sink);
int pmedia_waveout_sink_has_free_slot(pmedia_waveout_sink *sink);
int pmedia_waveout_sink_is_busy(pmedia_waveout_sink *sink);
int pmedia_waveout_sink_write(pmedia_waveout_sink *sink,
                              const pm_audio_block *block,
                              int volume,
                              int muted,
                              char *error_text,
                              int error_text_bytes);
int pmedia_waveout_sink_flush(pmedia_waveout_sink *sink,
                              char *error_text,
                              int error_text_bytes);
int pmedia_waveout_sink_pause(pmedia_waveout_sink *sink);
int pmedia_waveout_sink_resume(pmedia_waveout_sink *sink);
int pmedia_waveout_sink_reset(pmedia_waveout_sink *sink);
int pmedia_waveout_sink_stop(pmedia_waveout_sink *sink);
int pmedia_waveout_sink_get_clock_us(pmedia_waveout_sink *sink,
                                     pm_position *out_clock_us);
void pmedia_waveout_scale_s16le(short *dst,
                                const short *src,
                                int total_samples,
                                int volume,
                                int muted);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_MEDIA_WAVEOUT_H */
