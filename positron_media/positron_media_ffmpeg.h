#ifndef POSITRON_MEDIA_FFMPEG_H
#define POSITRON_MEDIA_FFMPEG_H

#include "positron_media.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pmedia_ffmpeg pmedia_ffmpeg;

/* Returns 1 when an audio-master hardware clock is active and anchored,
 * writing the media-timeline clock in microseconds to *out_clock_us;
 * returns 0 to fall back to the caller-supplied monotonic clock. */
typedef int (*pmedia_ffmpeg_master_clock_fn)(void *opaque,
                                             pm_position *out_clock_us);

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
                       int error_text_bytes);

int pmedia_ffmpeg_probe(const unsigned char *input,
                        int input_bytes,
                        pm_stream_info *out_info,
                        pm_capabilities *out_capabilities,
                        char *error_text,
                        int error_text_bytes);

int pmedia_ffmpeg_open_streaming(const pm_source_callbacks *source,
                                 const pm_output_callbacks *output,
                                 int max_video_width,
                                 int max_video_height,
                                 pmedia_ffmpeg **out_context,
                                 pm_stream_info *out_info,
                                 pm_capabilities *out_capabilities,
                                 char *error_text,
                                 int error_text_bytes);

int pmedia_ffmpeg_probe_streaming(const pm_source_callbacks *source,
                                  pm_stream_info *out_info,
                                  pm_capabilities *out_capabilities,
                                  char *error_text,
                                  int error_text_bytes);

void pmedia_ffmpeg_close(pmedia_ffmpeg *context);

int pmedia_ffmpeg_schedule_video(pmedia_ffmpeg *context);
int pmedia_ffmpeg_schedule_audio(pmedia_ffmpeg *context);
int pmedia_ffmpeg_schedule_av(pmedia_ffmpeg *context);
int pmedia_ffmpeg_enable_sync_av(pmedia_ffmpeg *context,
                                 pmedia_ffmpeg_master_clock_fn clock_fn,
                                 void *clock_opaque);
int pmedia_ffmpeg_get_sync_stats(const pmedia_ffmpeg *context,
                                 pm_sync_stats *out_stats);
const char *pmedia_ffmpeg_clock_error(pmedia_ffmpeg *context);
int pmedia_ffmpeg_pump(pmedia_ffmpeg *context,
                       pm_position clock_us,
                       int budget_us);
int pmedia_ffmpeg_seek(pmedia_ffmpeg *context, pm_position position_us);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_MEDIA_FFMPEG_H */
