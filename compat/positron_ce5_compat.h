/*
 * positron_ce5_compat.h - Windows CE 5.0 / WM 5.0 runtime compatibility helpers
 *
 * Eliminates static imports of COREDLL.dll ordinals introduced in CE 5.1/5.2
 * (such as MulDiv, ordinal 1877) so ARMV4I binaries built with the WM6 SDK
 * load and run cleanly on pure Windows CE 5.0, Windows Mobile 5.0, and WM 6.x.
 *
 * Strictly C89 and C++98 compatible.
 */
#ifndef POSITRON_CE5_COMPAT_H
#define POSITRON_CE5_COMPAT_H

#ifdef _WIN32_WCE

#include <windows.h>

static __inline int positron_ce5_muldiv(int n, int num, int den)
{
    __int64 prod;
    __int64 d;
    __int64 q;

    if (den == 0) {
        return -1;
    }
    prod = (__int64) n * (__int64) num;
    d = (__int64) den;
    if (d < 0) {
        prod = -prod;
        d = -d;
    }
    if (prod >= 0) {
        q = (prod + (d / 2)) / d;
    } else {
        q = (prod - (d / 2)) / d;
    }
    if (q > (__int64) 2147483647L || q < (__int64) (-2147483647L - 1L)) {
        return -1;
    }
    return (int) q;
}

#ifdef MulDiv
#undef MulDiv
#endif
#define MulDiv(n, num, den) positron_ce5_muldiv((n), (num), (den))

#endif /* _WIN32_WCE */

#endif /* POSITRON_CE5_COMPAT_H */
