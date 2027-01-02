# Positron FFmpeg 3.4.14 pin

This directory is the FFmpeg 3.4.14 release source snapshot used by the
ARMV4I software-decoder backend. The upstream sources are unchanged; the
three small source edits (two for VS2008 C89 conversion and one adding
optional P4 DSP acceleration hooks) are recorded as patches under
`positron_patches/`.

- Source archive: `https://ffmpeg.org/releases/ffmpeg-3.4.14.tar.gz`
- SHA-256: `61E255E824341E62FBC83365D84EB754FA558F53985D28AD610D13AEEE895D5A`
- Release tag: `n3.4.14`
- License files: `LICENSE.md`, `COPYING.GPLv2`, `COPYING.LGPLv2.1` and the
  other upstream `COPYING.*` files in this directory.

The WM6 build uses a generated and reviewed 255-object source subset rather
than compiling the FFmpeg command-line tools or the whole source tree. The
subset is `libavcodec`, `libavformat` and `libavutil` with a custom memory AVIO
only: no network protocols, no muxers, no encoder registration, no filters,
no multi-threading, and no ARMv5/ARMv6/VFP/NEON code compiled into the
static archive itself; optional runtime DSP hooks (`positron_ff_*_init`)
allow `positron_media.dll` to mount verified P4 acceleration plugin kernels
when available while retaining 100% pure ARMV4I C89 fallback.
The enabled decoder/demuxer contract is H.264, MPEG-4 Part 2, MPEG-1/2 Video,
MJPEG, H.263, fixed-point integer AAC-LC (`aac_fixed`), MP2/MP3, AMR-NB/WB, PCM and IMA ADPCM in AVI, MP4/MOV,
MPEG-PS, MPEG-TS, FLV, WAV and selected raw streams. AV1, HEVC and VP9 are
not compiled into the contract.

The normal VS2008 project links the fixed ARMV4I archive
`positron_ffmpeg_armv4i.lib`; its SHA-256 is
`b35312c6d05ff41563d7858b0a3ef2a323334117dd13a1491711a18688d9d013`.
The archive is intentionally checked in even though the repository-wide
`*.lib` ignore rule covers ordinary build outputs. It was produced offline
with the VideoLAN `c99-to-c89` 1.0.3 tools (package SHA-256
`5a060722777fe66253add5ee07316a48de1d22d7f73268ad10e4452ce2d7d556`),
the fixed source archive above, the three recorded patches and the WM6
compatibility headers in `compat/`. Formal project builds never download
these inputs.

To regenerate the archive on a machine with VS2008, the WM6 SDK and the
matching `c99conv.exe`, set `C99CONV` to that executable and
`PMEDIA_REBUILD_FFMPEG=1`, then use `scripts\build.bat Debug rebuild`.
The Media project's prebuild event invokes `scripts\build_ffmpeg_armv4i.bat`;
do not run a separate compiler path outside the solution. Unset the rebuild
flag before ordinary builds, which only link the pinned archive. The script uses
`positron_sources.txt`, copies the source into ignored `tmp/` build space,
applies the recorded patches there, and leaves the rebuilt archive at this
path. It never edits the vendored source tree and does not download tools.
Each regeneration uses a new diagnostic directory and preserves previous runs.

`compat/positron_ffmpeg.h` declares the CE runtime bridge at every converted
call site, including float/double/64-bit-returning math and time functions.
The old CE headers do not declare these functions merely because a `HAVE_*`
flag is set. Implicit int returns or default float argument promotion corrupt
the ARM calling convention; regeneration enables C4013 at level 1 and treats
it as an error. The bridge implementation remains private to Media.

The public capability probe is backed by the linked decoder set, not by a
desktop FFmpeg installation. The FFmpeg wrapper supports both the legacy
bounded memory copy (16 MiB) and ABI 1.4+ on-demand streaming AVIO
(`PMEDIA_OPEN_STREAMING_IO`, 32 KiB AVIO + 64 KiB sliding window), emits only
I420 video (plus `pm_convert_video_rgb565`) and interleaved S16LE audio
synchronously, and enforces the public 640x480/default two-channel limits. H.264 profiles
outside Baseline/Main, non-8-bit/non-4:2:0 video and unsupported sample
layouts fail closed at open or decode time.

The private SPS/PPS validation uses this exact FFmpeg snapshot's internal
parser with an allocated AVCodecContext: its `logctx` argument is not a
logging-only nullable pointer. All sequence parameter sets in extradata are
checked before opening a decoder; frame output retains the same guards for
raw streams and mid-stream changes. The custom AVIO seek callback handles
AVSEEK_SIZE as a flag, and cleanup releases the current AVIO buffer before
the 3.4 context, which does not own that allocation.
