/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ps5apple - on-console patch builder (C port of tools/build_patch.py)
 *
 * Copyright (C) 2026 voidfnc
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * Credits:
 *   - spotless by abhi245y: the sandbox overlay payload technique and the
 *     patch approach this is modeled on.
 *   - ps5-payload-dev SDK (github.com/ps5-payload-dev): toolchain, FreeBSD
 *     headers, and kernel helpers.
 */

#ifndef PS5APPLE_SEED_PATCH_H
#define PS5APPLE_SEED_PATCH_H

#include <stddef.h>
#include <stdint.h>

// Shared constants (also mirrored in ps5apple.c's config section after integration)
#define SP_LAUNCHER_ORIG_SIZE 1268865
#define SP_METRICS_ORIG_SIZE  13380
#define SP_FLIP_OFFSET        17530
#define SP_PATCH_BYTE         0x30
extern const char SP_LAUNCHER_ORIG_SHA[65];  // the 64-hex string + NUL

// Builds a patched copy of launcher.js from the stock `orig` buffer.
// On success writes a newly malloc'd buffer into *out and its size into *out_sz
// (caller frees). On failure returns a negative value and logs via sp_log (which
// the integrator wires to vlog() in ps5apple.c via sp_set_logger).
//
// Enforces (mirrors build_patch.py exactly):
//   - orig_sz == SP_LAUNCHER_ORIG_SIZE
//   - sha256(orig) == SP_LAUNCHER_ORIG_SHA (hex compare, case-insensitive)
//   - orig[SP_FLIP_OFFSET] == 0x31
//   - orig does not contain the literal "ps5diag" (sanity vs. double-patch)
//   - mut contains no '"' and no '\\'
//   - the four anchor strings each occur exactly once before splicing
//
// uuid: 36-char UUIDv4-style string (xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx). The
// integrator can derive a deterministic one from sha256(mut) via sp_make_uuid.
//
// storefront and user_id are optional; pass NULL for defaults ("143441-1,29"
// and "UserId_1" respectively).
//
// The returned buffer contains the mut: treat it as secret (write it only to
// the overlay, never log it).
int sp_build_launcher(
    const uint8_t *orig, size_t orig_sz,
    const char *mut, const char *uuid,
    const char *storefront, const char *user_id,
    uint8_t **out, size_t *out_sz);

// Builds a patched copy of Metrics.js. Enforces:
//   - orig_sz == SP_METRICS_ORIG_SIZE
//   - the metrics anchor occurs exactly once
int sp_build_metrics(
    const uint8_t *orig, size_t orig_sz,
    uint8_t **out, size_t *out_sz);

// Loads seed.json from `path`. Writes fields into the supplied buffers (must be
// sized to hold at least SP_MUT_MAX+1, SP_STOREFRONT_MAX+1, SP_USERID_MAX+1,
// SP_CAPTURED_AT_MAX+1 respectively). Returns 0 on success.
//
// "mut" is required. A missing or empty "storefront" / "userId" yields the
// defaults ("143441-1,29" / "UserId_1"); a missing "capturedAt" yields "".
// On failure every output buffer is set to the empty string.
#define SP_MUT_MAX          3000
#define SP_STOREFRONT_MAX   32
#define SP_USERID_MAX       64
#define SP_CAPTURED_AT_MAX  32
int sp_load_seed(const char *path,
    char *mut_out, char *storefront_out,
    char *user_id_out, char *captured_at_out);

// Deterministically derives a 36-char UUID string (fits in 37 bytes incl NUL)
// from the mut (sha256(mut) formatted as a UUIDv4-shape string).
int sp_make_uuid(const char *mut, char out[37]);

// Read-only anchor probe for the diagnostic report. Runs the same exactly-once
// anchor counts sp_build_* enforce, but computes nothing secret, allocates
// nothing, mutates nothing, and emits only COUNTS and OFFSETS of our own anchor
// strings -- never any byte of the caller's buffers. Safe to run against an
// UNKNOWN build (a different Apple Music version) to learn which anchors moved,
// which is exactly the datum a per-version registry needs. Pass metrics=NULL to
// probe only the launcher. Every field is 0 if its buffer is NULL/too small.
typedef struct sp_probe {
  // app/launcher.js
  size_t flip_count,          flip_off;           // supportsFirstPartyAuth false-form
  size_t flip_patched_count;                       // already-patched true-form
  size_t seed_anchor_count,   seed_anchor_off;     // AMSKit storage-version anchor
  size_t issub_count,         issub_off;           // isSubscribed find-form
  size_t issub_patched_count;                       // isSubscribed patched-form
  size_t diag_marker_count;                         // "ps5diag" (double-patch guard)
  // app/Metrics.js
  size_t metrics_count,       metrics_off;         // null-guard find-form
  size_t metrics_patched_count;                     // null-guard patched-form
} sp_probe_t;

// Fill *out with anchor counts/offsets. Read-only; never logs or returns bytes.
void sp_probe(const uint8_t *launcher, size_t launcher_sz,
              const uint8_t *metrics, size_t metrics_sz, sp_probe_t *out);

// Install a logger (printf-style). If never called, logs go to stderr.
// IMPORTANT: ps5apple.c will wire this to its vlog(); callers MUST NOT pass the
// mut or any other secret through here.
typedef void (*sp_logger_t)(const char *fmt, ...);
void sp_set_logger(sp_logger_t logger);

#ifdef SP_TESTING
// HOST TESTS ONLY (compiled in only with -DSP_TESTING; never in the ELF).
// Replaces the pinned stock-launcher digest so a synthetic buffer can pass the
// sha gate. Pass NULL to restore SP_LAUNCHER_ORIG_SHA.
void sp_test_override_orig_sha(const char *hex64);
#endif

#endif /* PS5APPLE_SEED_PATCH_H */
