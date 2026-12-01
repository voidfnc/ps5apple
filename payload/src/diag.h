/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ps5apple - diagnostic report builder (privacy-scrubbed, fail-closed).
 *
 * When patching fails -- above all when the installed Apple Music build is not
 * the one we patch (the hash gate) -- the watcher composes a short, plain-text
 * diagnostic the owner can paste into a GitHub issue so we can add support for
 * their firmware / app version. The single most useful datum is the unknown
 * launcher.js SHA-256 + size + per-anchor probe results (sp_probe_t): that is
 * exactly what a per-version signature registry needs.
 *
 * HARD INVARIANT: the report NEVER contains the owner's media-user-token, any
 * value derived from it (the account UUID or the autorestart marker key, both
 * sha256(mut)), an Apple ID / account id / storefront value, a console serial,
 * a LAN IP (by default), or any byte of launcher.js / Metrics.js. It is built
 * from a struct of numbers, enums and our-own hashes only -- the token buffer
 * is never in scope here -- and then a fail-closed self-check re-scans the
 * finished text and REFUSES (writes only a stub) if anything token-shaped,
 * high-entropy, or identity-like slipped in. See diag.c for the rule set.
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
 */

#ifndef PS5APPLE_DIAG_H
#define PS5APPLE_DIAG_H

#include <stddef.h>
#include "seed_patch.h"   /* sp_probe_t */

/* Hard cap on the report size; the self-check rejects anything larger. */
#define DIAG_MAX 8192

/* Facts gathered by the watcher. By construction this struct holds no secret:
 * only counts, sizes, enums and our-own SHA-256 hashes. Pointers are to short
 * static/stack strings owned by the caller for the duration of diag_build. */
typedef struct diag_facts {
  /* what failed */
  const char *reason;        /* enum: "hash_gate","seed_parse","stage_io","metrics","manual","unknown" */
  const char *failure_code;  /* short stable enum, e.g. "E_SHA_UNKNOWN" */

  /* who we are / what we expect */
  const char *payload_version;          /* e.g. "0.1.0" */
  const char *title_id;                 /* "PPSA03622" */
  const char *expected_launcher_sha256; /* 64-hex of the supported build */
  long long   expected_launcher_size;
  long long   expected_metrics_size;

  /* console / app (best-effort; "unknown" is fine) */
  const char *fw;            /* "12.00" or "unknown" */
  const char *app_version;   /* "01.000.035" or "unknown" */

  /* installed launcher.js */
  int         launcher_present;
  const char *launcher_src;       /* enum: "live","harvested","none","na" */
  char        launcher_sha[65];   /* lowercase hex, or "" */
  long long   launcher_size;      /* -1 if unknown */
  int         launcher_flip_byte; /* 0..255, or -1 if not read */
  int         launcher_diag_marker;

  /* installed Metrics.js */
  int         metrics_present;
  char        metrics_sha[65];
  long long   metrics_size;

  /* read-only anchor probe (sp_probe) */
  int         have_probe;
  sp_probe_t  probe;

  /* seed state -- flags only, never the value */
  int         seed_present;
  int         seed_parse_ok;
  int         seed_mode;              /* octal perms, e.g. 0600; -1 if unknown */
  int         seed_len_bucket;        /* 0:none 1:1-127 2:128-255 3:256-511 4:512+ */
  int         seed_default_storefront;
  int         seed_default_userid;
  int         seed_expired;           /* -1 unknown, 0 no, 1 yes */

  /* overlay / mount */
  int         overlay_staged;
  const char *app0_fstype;   /* "nullfs"/"pfs"/"unknown" */
  int         app0_is_ours;
  int         stacked;

  int         include_lan;   /* 0 (default): the self-check forbids any IPv4 */
} diag_facts_t;

/*
 * Build the report into `out` (cap should be >= DIAG_MAX). Formats from `f`,
 * then runs the fail-closed self-check.
 *
 * secret_seed_path (may be NULL) is read ONLY by the self-check, into a local
 * buffer that is wiped before return, to confirm the token / its UUID / its
 * marker key are ABSENT from the output. The report content itself is never
 * built from the seed.
 *
 * Returns the report length (>0) on success. On any self-check failure it
 * overwrites `out` with a tiny stub ("...selfcheck=fail rule=Rn...") and
 * returns a negative value; the caller writes the stub rather than nothing so
 * a scrubber bug is visible instead of silent.
 */
int diag_build(const diag_facts_t *f, const char *secret_seed_path,
               char *out, size_t cap);

#endif /* PS5APPLE_DIAG_H */
