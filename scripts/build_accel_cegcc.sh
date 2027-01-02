#!/usr/bin/env sh
# scripts/build_accel_cegcc.sh - Build ARMv6 and ARMv7-A Positron accel plugins via CeGCC.
# Enforces -mno-unaligned-access, -mword-relocations, -mfpu=vfpv3-d16 (d0-d15 only),
# CE 5.00 subsystem, 0 external imports, and WM 6.1/6.5 PE header normalization.
set -eu

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT_REL="$REPO_ROOT/positron_accel/bin/Release"
OUT_DBG="$REPO_ROOT/positron_accel/bin/Debug"
mkdir -p "$OUT_REL" "$OUT_DBG"

PATH="/opt/cegcc/bin:/opt/mingw32ce/bin:$PATH"
export PATH

CC=""
for cand in arm-mingw32ce-gcc arm-wince-mingw32ce-gcc; do
    if command -v "$cand" >/dev/null 2>&1; then
        CC="$cand"
        break
    fi
done

if [ -z "$CC" ]; then
    echo "ERROR: CeGCC (arm-mingw32ce-gcc / arm-wince-mingw32ce-gcc) not found in PATH." >&2
    exit 2
fi

OBJ_FF_IDCT="/tmp/pacc_ff_simple_idct_v6_$$.o"
OBJ_FF_IDCTDSP="/tmp/pacc_ff_idctdsp_v6_$$.o"
OBJ_FF_MPA="/tmp/pacc_ff_mpadsp_v6_$$.o"
OBJ_FF_VFP="/tmp/pacc_ff_float_dsp_vfp_$$.o"
OBJ_V6_C="/tmp/pacc_armv6_c_$$.o"
OBJ_V6_YUV="/tmp/pacc_armv6_yuv_$$.o"
OBJ_V6VFP_C="/tmp/pacc_armv6_vfp_c_$$.o"
OBJ_V7_C="/tmp/pacc_armv7_c_$$.o"
OBJ_V7_ASM="/tmp/pacc_armv7_neon_$$.o"
OBJ_V7_FF_NEON="/tmp/pacc_armv7_ff_neon_$$.o"
trap 'rm -f "$OBJ_FF_IDCT" "$OBJ_FF_IDCTDSP" "$OBJ_FF_MPA" "$OBJ_FF_VFP" "$OBJ_V6_C" "$OBJ_V6_YUV" "$OBJ_V6VFP_C" "$OBJ_V7_C" "$OBJ_V7_ASM" "$OBJ_V7_FF_NEON"' EXIT

echo "Assembling official FFmpeg 3.4.14 ARMv6 integer & VFPv2 DSP sources ..."
FF_ASM_INC="-I$REPO_ROOT/positron_accel/cegcc/ff_asm_config -I$REPO_ROOT/third_party/ffmpeg-3.4.14"
"$CC" -march=armv6 -mfloat-abi=soft $FF_ASM_INC -c "$REPO_ROOT/third_party/ffmpeg-3.4.14/libavcodec/arm/simple_idct_armv6.S" -o "$OBJ_FF_IDCT"
"$CC" -march=armv6 -mfloat-abi=soft $FF_ASM_INC -c "$REPO_ROOT/third_party/ffmpeg-3.4.14/libavcodec/arm/idctdsp_armv6.S" -o "$OBJ_FF_IDCTDSP"
"$CC" -march=armv6 -mfloat-abi=soft $FF_ASM_INC -c "$REPO_ROOT/third_party/ffmpeg-3.4.14/libavcodec/arm/mpegaudiodsp_fixed_armv6.S" -o "$OBJ_FF_MPA"
"$CC" -march=armv6 -mfpu=vfp -mfloat-abi=softfp -DHAVE_VFP=1 $FF_ASM_INC -c "$REPO_ROOT/third_party/ffmpeg-3.4.14/libavutil/arm/float_dsp_vfp.S" -o "$OBJ_FF_VFP"
"$CC" -march=armv6 -mfloat-abi=soft -c "$REPO_ROOT/positron_accel/cegcc/accel_armv6_yuv.S" -o "$OBJ_V6_YUV"

echo "Building positron_accel_armv6.dll using $CC ..."
"$CC" \
    -march=armv6 -mfloat-abi=soft -mno-unaligned-access -mword-relocations \
    -fno-math-errno -fno-zero-initialized-in-bss -fno-common -fno-builtin \
    -O3 -Wall -Wextra -Wno-unused-function -DNDEBUG -D_WIN32_WCE=0x500 -DUNDER_CE \
    -I"$REPO_ROOT/compat" -I"$REPO_ROOT/positron_accel/common" \
    -c "$REPO_ROOT/positron_accel/cegcc/accel_armv6.c" \
    -o "$OBJ_V6_C"

"$CC" \
    -march=armv6 -mfloat-abi=soft \
    -shared -nostdlib -Wl,--entry=DllMain \
    -Wl,-T,"$REPO_ROOT/positron_accel/cegcc/wince_dll.ld" \
    "$OBJ_V6_C" "$OBJ_V6_YUV" "$OBJ_FF_IDCT" "$OBJ_FF_IDCTDSP" "$OBJ_FF_MPA" \
    "$REPO_ROOT/positron_accel/cegcc/accel_armv6.def" \
    -o "$OUT_REL/positron_accel_armv6.dll" \
    -lgcc -Wl,--subsystem,wince:5.00 -Wl,--strip-all

python3 "$REPO_ROOT/scripts/fix_cegcc_pe.py" "$OUT_REL/positron_accel_armv6.dll"
cp -f "$OUT_REL/positron_accel_armv6.dll" "$OUT_DBG/positron_accel_armv6.dll"

echo "Building positron_accel_armv6_vfp.dll using $CC (ARMv6 SIMD + VFPv2/VFP11 d0-d15 only) ..."
"$CC" \
    -march=armv6 -mfpu=vfp -mfloat-abi=softfp -mno-unaligned-access -mword-relocations \
    -fno-math-errno -fno-zero-initialized-in-bss -fno-common -fno-builtin \
    -O3 -Wall -Wextra -Wno-unused-function -DNDEBUG -D_WIN32_WCE=0x500 -DUNDER_CE \
    -I"$REPO_ROOT/compat" -I"$REPO_ROOT/positron_accel/common" \
    -c "$REPO_ROOT/positron_accel/cegcc/accel_armv6_vfp.c" \
    -o "$OBJ_V6VFP_C"

"$CC" \
    -march=armv6 -mfpu=vfp -mfloat-abi=softfp \
    -shared -nostdlib -Wl,--entry=DllMain \
    -Wl,-T,"$REPO_ROOT/positron_accel/cegcc/wince_dll.ld" \
    "$OBJ_V6VFP_C" "$OBJ_V6_YUV" "$OBJ_FF_IDCT" "$OBJ_FF_IDCTDSP" "$OBJ_FF_MPA" "$OBJ_FF_VFP" \
    "$REPO_ROOT/positron_accel/cegcc/accel_armv6_vfp.def" \
    -o "$OUT_REL/positron_accel_armv6_vfp.dll" \
    -lgcc -Wl,--subsystem,wince:5.00 -Wl,--strip-all

python3 "$REPO_ROOT/scripts/fix_cegcc_pe.py" "$OUT_REL/positron_accel_armv6_vfp.dll"
cp -f "$OUT_REL/positron_accel_armv6_vfp.dll" "$OUT_DBG/positron_accel_armv6_vfp.dll"

echo "Building positron_accel_armv7.dll using $CC (C: vfpv3-d16, ASM: FFmpeg ARMv6 + neon d0-d15 only) ..."
"$CC" \
    -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=softfp -mno-unaligned-access -mword-relocations \
    -fno-math-errno -fno-zero-initialized-in-bss -fno-common -fno-builtin \
    -O3 -Wall -Wextra -Wno-unused-function -DNDEBUG -D_WIN32_WCE=0x500 -DUNDER_CE \
    -I"$REPO_ROOT/compat" -I"$REPO_ROOT/positron_accel/common" \
    -c "$REPO_ROOT/positron_accel/cegcc/accel_armv7.c" \
    -o "$OBJ_V7_C"

"$CC" \
    -march=armv7-a -mfpu=neon -mfloat-abi=softfp \
    -c "$REPO_ROOT/positron_accel/cegcc/accel_armv7_neon_d16.S" \
    -o "$OBJ_V7_ASM"

"$CC" \
    -march=armv7-a -mfpu=neon -mfloat-abi=softfp \
    -c "$REPO_ROOT/positron_accel/cegcc/accel_armv7_ffmpeg_neon_d16.S" \
    -o "$OBJ_V7_FF_NEON"

"$CC" \
    -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=softfp \
    -shared -nostdlib -Wl,--entry=DllMain \
    -Wl,-T,"$REPO_ROOT/positron_accel/cegcc/wince_dll.ld" \
    "$OBJ_V7_C" "$OBJ_V7_ASM" "$OBJ_V7_FF_NEON" "$OBJ_V6_YUV" "$OBJ_FF_IDCT" "$OBJ_FF_IDCTDSP" "$OBJ_FF_MPA" \
    "$REPO_ROOT/positron_accel/cegcc/accel_armv7.def" \
    -o "$OUT_REL/positron_accel_armv7.dll" \
    -lgcc -Wl,--subsystem,wince:5.00 -Wl,--strip-all

OBJDUMP="${CC%gcc}objdump"
if ! command -v "$OBJDUMP" >/dev/null 2>&1; then
    echo "ERROR: $OBJDUMP not found for disassembly audit!" >&2
    exit 3
fi
echo "Auditing unstripped ARMv6, ARMv6+VFP & ARMv7 object disassemblies via $OBJDUMP ..."
DIS_V6="$("$OBJDUMP" -d "$OBJ_V6_C" "$OBJ_V6_YUV" "$OBJ_FF_IDCT" "$OBJ_FF_IDCTDSP" "$OBJ_FF_MPA" | awk -F'\t' 'NF>=3 { print $3 "\t" $4 }' | grep -v '<UNPREDICTABLE>')"
if printf '%s\n' "$DIS_V6" | grep -Eqi '^\s*(setend|vldr|vstr|vld1|vst1|vmul\.|vadd\.|vsub\.|vcvt\.|fmuls|fadds|flds|fsts)\b'; then
    echo "ERROR: FORBIDDEN setend/VFP/NEON instruction detected in ARMv6 objects!" >&2
    exit 3
fi
if ! printf '%s\n' "$DIS_V6" | grep -Eqi '\bsmlsd\b'; then
    echo "ERROR: expected FFmpeg simple_idct_armv6 smlsd instruction in ARMv6 objects!" >&2
    exit 3
fi
DIS_V6VFP="$("$OBJDUMP" -d "$OBJ_V6VFP_C" "$OBJ_V6_YUV" "$OBJ_FF_IDCT" "$OBJ_FF_IDCTDSP" "$OBJ_FF_MPA" "$OBJ_FF_VFP" | awk -F'\t' 'NF>=3 { print $3 "\t" $4 }' | grep -v '<UNPREDICTABLE>')"
if printf '%s\n' "$DIS_V6VFP" | grep -Evi '^\s*b(l|lx|eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le)?\s' | grep -Eqi '\b(d1[6-9]|d2[0-9]|d3[01]|q[89]|q1[0-5]|setend|rbit|vqshrun|vrshrn|vst2|vld1|vst1)\b'; then
    echo "ERROR: FORBIDDEN d16-d31 / q8-q15 / setend / rbit / NEON usage detected in ARMv6+VFP objects!" >&2
    exit 3
fi
if ! printf '%s\n' "$DIS_V6VFP" | grep -Eqi '\b(fmuls|vmul\.f32)\b'; then
    echo "ERROR: expected VFPv2 fmuls/vmul.f32 in ARMv6+VFP objects!" >&2
    exit 3
fi
if ! printf '%s\n' "$DIS_V6VFP" | grep -Eqi '\b(fmrx|vmrs)\b'; then
    echo "ERROR: expected FFmpeg float_dsp_vfp.S fmrx/vmrs FPSCR in ARMv6+VFP objects!" >&2
    exit 3
fi
DIS_V7="$("$OBJDUMP" -d "$OBJ_V7_C" "$OBJ_V7_ASM" "$OBJ_V7_FF_NEON" "$OBJ_V6_YUV" "$OBJ_FF_IDCT" "$OBJ_FF_IDCTDSP" "$OBJ_FF_MPA" | awk -F'\t' 'NF>=3 { print $3 "\t" $4 }' | grep -v '<UNPREDICTABLE>')"
if printf '%s\n' "$DIS_V7" | grep -Evi '^\s*b(l|lx|eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le)?\s' | grep -Eqi '\b(d1[6-9]|d2[0-9]|d3[01]|q[89]|q1[0-5]|setend)\b'; then
    echo "ERROR: FORBIDDEN d16-d31 / q8-q15 / setend usage detected in ARMv7 objects!" >&2
    exit 3
fi
if ! printf '%s\n' "$DIS_V7" | grep -Eqi '\bvqshrun\.s32\b'; then
    echo "ERROR: expected NEON vqshrun.s32 in ARMv7 objects!" >&2
    exit 3
fi
if ! printf '%s\n' "$DIS_V7" | grep -Eqi '\bvrshrn\.i16\b|\bvrshrn\.u16\b'; then
    echo "ERROR: expected FFmpeg H.264 Chroma MC NEON vrshrn in ARMv7 objects!" >&2
    exit 3
fi
if ! printf '%s\n' "$DIS_V7" | grep -Eqi '\bvst2\.16\b'; then
    echo "ERROR: expected NEON vst2.16 in ARMv7 objects!" >&2
    exit 3
fi
echo "CeGCC objdump audit OK: FFmpeg ARMv6 + ARMv6/VFPv2 + NEON q0-q7 verified, ZERO d16-d31/q8-q15/setend."

python3 "$REPO_ROOT/scripts/fix_cegcc_pe.py" "$OUT_REL/positron_accel_armv7.dll"
cp -f "$OUT_REL/positron_accel_armv7.dll" "$OUT_DBG/positron_accel_armv7.dll"

echo "CeGCC ARMv6, ARMv6+VFP & ARMv7 accel plugins built successfully."
