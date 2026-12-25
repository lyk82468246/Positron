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

echo "Building positron_accel_armv6.dll using $CC ..."
"$CC" \
    -march=armv6 -mfloat-abi=soft -mno-unaligned-access -mword-relocations \
    -fno-math-errno -fno-zero-initialized-in-bss -fno-common -fno-builtin \
    -O3 -Wall -Wextra -Wno-unused-function -DNDEBUG -D_WIN32_WCE=0x500 -DUNDER_CE \
    -I"$REPO_ROOT/compat" -I"$REPO_ROOT/positron_accel/common" \
    -shared -nostdlib -Wl,--entry=DllMain \
    -Wl,-T,"$REPO_ROOT/positron_accel/cegcc/wince_dll.ld" \
    "$REPO_ROOT/positron_accel/cegcc/accel_armv6.c" \
    "$REPO_ROOT/positron_accel/cegcc/accel_armv6.def" \
    -o "$OUT_REL/positron_accel_armv6.dll" \
    -lgcc -Wl,--subsystem,wince:5.00 -Wl,--strip-all

python3 "$REPO_ROOT/scripts/fix_cegcc_pe.py" "$OUT_REL/positron_accel_armv6.dll"
cp -f "$OUT_REL/positron_accel_armv6.dll" "$OUT_DBG/positron_accel_armv6.dll"

echo "Building positron_accel_armv7.dll using $CC ..."
"$CC" \
    -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=softfp -mno-unaligned-access -mword-relocations \
    -fno-math-errno -fno-zero-initialized-in-bss -fno-common -fno-builtin \
    -O3 -Wall -Wextra -Wno-unused-function -DNDEBUG -D_WIN32_WCE=0x500 -DUNDER_CE \
    -I"$REPO_ROOT/compat" -I"$REPO_ROOT/positron_accel/common" \
    -shared -nostdlib -Wl,--entry=DllMain \
    -Wl,-T,"$REPO_ROOT/positron_accel/cegcc/wince_dll.ld" \
    "$REPO_ROOT/positron_accel/cegcc/accel_armv7.c" \
    "$REPO_ROOT/positron_accel/cegcc/accel_armv7.def" \
    -o "$OUT_REL/positron_accel_armv7.dll" \
    -lgcc -Wl,--subsystem,wince:5.00 -Wl,--strip-all

python3 "$REPO_ROOT/scripts/fix_cegcc_pe.py" "$OUT_REL/positron_accel_armv7.dll"
cp -f "$OUT_REL/positron_accel_armv7.dll" "$OUT_DBG/positron_accel_armv7.dll"

echo "CeGCC ARMv6 & ARMv7 accel plugins built successfully."
