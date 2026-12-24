# libwebp 1.4.0 (Decoder-Only Subset)

上游：[webmproject/libwebp](https://github.com/webmproject/libwebp)，版本 `1.4.0`（官方发布归档 `libwebp-1.4.0.tar.gz`，SHA-256 `61f873ec69e3be1b99535634340d5bde750b2e4447caa1db9f61be3fd49ab1e5`）。BSD-3-Clause 许可证原文见 [COPYING](COPYING)，专利授权见 [PATENTS](PATENTS)。

本目录仅保留静态解码所需的 `src/webp/`、`src/dec/`、`src/dsp/`（纯 C，不含 SSE/NEON/MIPS/MSA 与编码器）及 `src/utils/` 解码辅助文件；构建期不下载依赖。

本地定制仅限：
- 新增 `src/webp/config.h`（配合 `HAVE_CONFIG_H` 关闭全部 SIMD 与多线程，确保 VS2008 Win32 与 WM6/CE5 ARMV4I 纯 C89 可移植编译，不导出任何 `WebP*` 符号）。
- `src/webp/types.h` 在 `_WIN32_WCE` 下补充 `uintptr_t`/`intptr_t`（WinCE SDK `<stddef.h>` 未提供）。
- `src/utils/utils.c` 在定义 `POSITRON_WEBP_LARGE_ALLOC` 时将 `WebPSafeMalloc`/`WebPSafeCalloc`/`WebPSafeFree` 路由到 `pimage_large_alloc`/`pimage_large_calloc`/`pimage_large_free`，避免 WinCE 32 MiB Slot 0 被大 WebP 解码缓冲耗尽。

消费者仅通过 `positron_image.dll` 公开 ABI（`PImage_CreateBitmapFromMemory` / `PImage_BitmapInfoFromMemory`）间接使用 WebP 解码，不直接链接或依赖本目录布局。
