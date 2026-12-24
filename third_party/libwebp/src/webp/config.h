/* Minimal static configuration for pinned libwebp 1.4.0 decoder-only build
 * under VS2008 Win32 and Windows Mobile 6 / CE 5.0 ARMV4I.
 * Deliberately leaves WEBP_HAVE_SSE2, WEBP_HAVE_SSE41, WEBP_HAVE_NEON, and
 * WEBP_USE_THREAD undefined so all targets use pure portable C89 DSP code. */

#ifndef POSITRON_LIBWEBP_CONFIG_H_
#define POSITRON_LIBWEBP_CONFIG_H_

#define HAVE_INTTYPES_H 0
#define HAVE_STDINT_H 0
#define WEBP_USE_THREAD 0
#undef WEBP_USE_THREAD

#endif /* POSITRON_LIBWEBP_CONFIG_H_ */
