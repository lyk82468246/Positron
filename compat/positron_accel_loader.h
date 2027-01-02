/*
 * compat/positron_accel_loader.h - Runtime ARM/x86 multi-ISA plugin loader.
 *
 * Uses Win32 SEH (__try / __except) to verify target ISA instructions before
 * activating any plugin DLL, immediately calling FreeLibrary on failure to
 * preserve WinCE 5.x 32 MiB Slot-0 address space.
 *
 * Strictly C89 compatible. Zero cross-DLL dependencies.
 */
#ifndef POSITRON_ACCEL_LOADER_H
#define POSITRON_ACCEL_LOADER_H

#include "positron_accel_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum PositronAccelMode {
    POSITRON_ACCEL_MODE_AUTO      = 0,
    POSITRON_ACCEL_MODE_NONE      = 1,
    POSITRON_ACCEL_MODE_ARMV7     = 2,
    POSITRON_ACCEL_MODE_ARMV6     = 3,
    POSITRON_ACCEL_MODE_ARMV5TE   = 4,
    POSITRON_ACCEL_MODE_ARMV6_VFP = 5,
    POSITRON_ACCEL_MODE_VFPV2     = 5,
    POSITRON_ACCEL_MODE_X86       = 6
} PositronAccelMode;

typedef struct PositronAccelStatus {
    unsigned int os_reported_mask;
    unsigned int seh_verified_mask;
    unsigned int active_features;
    int plugin_loaded;
    char backend_name[64];
    char loaded_dll[64];
    char last_reason[64];
    char probe_log[160];
} PositronAccelStatus;

/* Initialize once (idempotent) using Auto discovery or already-resident DLL. */
void PositronAccel_Init(void);

/* Explicit mode selection (e.g. from CLI --accel=... or test_host).
 * Returns 1 if requested mode succeeded (always 1 for AUTO/NONE), 0 if a
 * specific plugin failed to load or failed SEH/self-test. */
int PositronAccel_SelectMode(PositronAccelMode mode);

/* Parse mode name ("auto", "none", "armv7", "armv6_vfp", "armv6", "armv5te", "vfpv2", "x86").
 * Returns 1 on match, 0 on unknown string. */
int PositronAccel_ParseMode(const char *name, PositronAccelMode *out_mode);

/* Direct path probe (useful for test_host negative SEH / Slot-0 verification).
 * Returns 1 if loaded & verified, 0 on failure (DLL already unloaded). */
int PositronAccel_TryLoadPath(const unsigned short *wide_path);

/* Release active plugin handle (if owned) and revert to built-in baseline. */
void PositronAccel_Shutdown(void);

/* Returns pointer to active vtable (all NULL entries when on built-in baseline).
 * Safe to call from any hot path after lazy one-time initialization. */
const PositronAccelVTable *PositronAccel_GetVTable(void);

/* Returns non-zero if any module in this process has disabled acceleration
 * via PositronAccel_SelectMode(POSITRON_ACCEL_MODE_NONE). */
int PositronAccel_IsProcessDisabled(void);

/* Copy current diagnostic status (for positron://about#system and test_host). */
void PositronAccel_GetStatus(PositronAccelStatus *out_status);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_ACCEL_LOADER_H */
