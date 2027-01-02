/*
 * Minimal FFmpeg assembly config header for compiling unmodified FFmpeg 3.4.14
 * ARMv6 integer .S sources into Positron CeGCC acceleration plugins (PE/COFF).
 */
#ifndef POSITRON_FF_ASM_CONFIG_H
#define POSITRON_FF_ASM_CONFIG_H

#define CONFIG_THUMB 0
#define CONFIG_PIC 0
#define HAVE_AS_FUNC 0
#define HAVE_AS_FPU_DIRECTIVE 1
#define HAVE_AS_OBJECT_ARCH 0
#define HAVE_SECTION_DATA_REL_RO 0
#define HAVE_ARMV5TE 1
#define HAVE_ARMV6 1
#define HAVE_ARMV6T2 0
#define HAVE_ARMV6T2_EXTERNAL 0
#ifndef HAVE_VFP
#define HAVE_VFP 0
#endif
#define HAVE_VFPV3 0
#define HAVE_NEON 0
#define EXTERN_ASM

#endif /* POSITRON_FF_ASM_CONFIG_H */
