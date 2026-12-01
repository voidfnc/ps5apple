/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ps5apple - host test for the diagnostic report builder + self-check.
 *
 * Proves the fail-closed guarantee: a clean report builds and is token-free,
 * and a report that WOULD carry a secret (a planted canary in a field, a fake
 * hash, or the on-disk token/its derivatives) is REFUSED (stub, negative rc).
 *
 * Build + run on the host (not the ELF):
 *   cc -std=gnu11 -O2 -g -Wall -Wextra -fsanitize=address,undefined \
 *      -I../src -o /tmp/test_diag \
 *      test_diag.c ../src/diag.c ../src/seed_patch.c ../src/sha256.c
 *   /tmp/test_diag
 * Expect: "all diag checks passed".
 *
 * Copyright (C) 2026 voidfnc
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, either version 3 of the License, or (at your option)
 * any later version. See <https://www.gnu.org/licenses/>.
 */

#include "diag.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* a >=32-char base64-class string that is NOT one of our hashes (triggers R4) */
#define CANARY_LONG "CANARYtokenABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
/* a short (<32) token to exercise the R3 on-disk seed scan */
#define CANARY_SHORT "sEcReTtok9"
/* valid-looking known hashes so the clean report passes R2 */
#define SHA_A "bcc6c3efe9ac5e983a2f6b93774860243064ad8939fc5fac99c484ed4911cf60"
#define SHA_B "029f5dd0d9ef5ed86ed0ac35cc43d557ec70c32c92c124f48c19eb205a19f6de"

static int fails = 0;
#define CHECK(c) do { if (!(c)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int
contains(const char *hay, size_t n, const char *needle) {
  size_t m = strlen(needle);
  if (m == 0 || n < m) {
    return 0;
  }
  for (size_t i = 0; i + m <= n; i++) {
    if (memcmp(hay + i, needle, m) == 0) {
      return 1;
    }
  }
  return 0;
}

static void
base_facts(diag_facts_t *f) {
  memset(f, 0, sizeof *f);
  f->reason = "hash_gate";
  f->failure_code = "E_SHA_UNKNOWN";
  f->payload_version = "0.1.0";
  f->title_id = "PPSA03622";
  f->expected_launcher_sha256 = SHA_A;
  f->expected_launcher_size = 1268865;
  f->expected_metrics_size = 13380;
  f->fw = "12.00";
  f->app_version = "01.000.035";
  f->launcher_present = 1;
  f->launcher_src = "live";
  snprintf(f->launcher_sha, sizeof f->launcher_sha, "%s", SHA_A);
  f->launcher_size = 1300000;
  f->launcher_flip_byte = 49;
  f->launcher_diag_marker = 0;
  f->metrics_present = 1;
  snprintf(f->metrics_sha, sizeof f->metrics_sha, "%s", SHA_B);
  f->metrics_size = 13380;
  f->have_probe = 1;
  f->probe.flip_count = 0;        /* unknown build: anchor moved */
  f->probe.seed_anchor_count = 1;
  f->probe.seed_anchor_off = 640112;
  f->probe.issub_count = 1;
  f->probe.issub_off = 712345;
  f->probe.metrics_count = 1;
  f->seed_present = 1;
  f->seed_parse_ok = 1;
  f->seed_mode = 0600;
  f->seed_len_bucket = 3;
  f->seed_default_storefront = 1;
  f->seed_default_userid = 1;
  f->seed_expired = 0;
  f->overlay_staged = 0;
  f->app0_fstype = "nullfs";
  f->app0_is_ours = 0;
  f->stacked = 0;
}

static const char *
write_seed(const char *mut) {
  static char path[] = "/tmp/ps5apple_test_seed.json";
  FILE *fp = fopen(path, "w");
  if (!fp) {
    return NULL;
  }
  fprintf(fp, "{\"schema\":1,\"mut\":\"%s\",\"storefront\":\"143441-1,29\","
              "\"userId\":\"UserId_1\"}\n", mut);
  fclose(fp);
  return path;
}

int
main(void) {
  char out[DIAG_MAX + 256];
  int rc;

  /* 1. clean report builds, is token-free, has the expected shape */
  {
    diag_facts_t f;
    base_facts(&f);
    rc = diag_build(&f, NULL, out, sizeof out);
    CHECK(rc > 0);
    CHECK(!contains(out, (size_t)(rc > 0 ? rc : 0), CANARY_LONG));
    CHECK(strstr(out, "[anchor.flip]") != NULL);
    CHECK(strstr(out, "schema=1") != NULL);
    CHECK(strstr(out, "fingerprint_src=live") != NULL);
    CHECK(strstr(out, "selfcheck=fail") == NULL);
  }

  /* 2. a long opaque canary in a formatted field -> R4 refuses */
  {
    diag_facts_t f;
    base_facts(&f);
    f.app_version = CANARY_LONG;
    rc = diag_build(&f, NULL, out, sizeof out);
    CHECK(rc < 0);
    CHECK(strstr(out, "selfcheck=fail") != NULL);
    CHECK(!contains(out, strlen(out), CANARY_LONG));
  }

  /* 3. a bogus 64-hex (not one of our known hashes) -> R2 refuses */
  {
    diag_facts_t f;
    base_facts(&f);
    f.app_version = "0123456789abcdef0123456789abcdef"
                    "0123456789abcdef0123456789abcdef";
    rc = diag_build(&f, NULL, out, sizeof out);
    CHECK(rc < 0);
    CHECK(strstr(out, "selfcheck=fail") != NULL);
  }

  /* 4. R3: a short token on disk that also appears in a field -> refuse */
  {
    diag_facts_t f;
    const char *seed = write_seed(CANARY_SHORT);
    CHECK(seed != NULL);
    base_facts(&f);
    f.app_version = CANARY_SHORT;   /* short: R4 won't catch it; R3 must */
    rc = diag_build(&f, seed, out, sizeof out);
    CHECK(rc < 0);
    CHECK(!contains(out, strlen(out), CANARY_SHORT));
    remove(seed);
  }

  /* 5. R3 clean: token on disk, report does NOT contain it -> passes */
  {
    diag_facts_t f;
    const char *seed = write_seed(CANARY_SHORT);
    CHECK(seed != NULL);
    base_facts(&f);
    rc = diag_build(&f, seed, out, sizeof out);
    CHECK(rc > 0);
    CHECK(!contains(out, (size_t)(rc > 0 ? rc : 0), CANARY_SHORT));
    remove(seed);
  }

  /* 6. field sanitizer: '@' and '/' in a string field are scrubbed to '?'
   *    (defense-in-depth, so R6's identity markers can't be reached via a
   *    typed field at all). The report still builds, token-free. */
  {
    diag_facts_t f;
    base_facts(&f);
    f.app0_fstype = "x@y/user/z";
    rc = diag_build(&f, NULL, out, sizeof out);
    CHECK(rc > 0);
    CHECK(!contains(out, (size_t)(rc > 0 ? rc : 0), "@"));
    CHECK(!contains(out, (size_t)(rc > 0 ? rc : 0), "/user/"));
  }

  /* 7. R5 backstop (defense for F2): a launcher SHA reported ALONGSIDE evidence
   *    the file was patched BY US (our find-form GONE + the patched form
   *    present) means a token-bearing patched launcher was fingerprinted.
   *    write_diag_report must never do that; if it ever does, the facts-level
   *    self-check must refuse the whole report. */
  {
    diag_facts_t f;
    base_facts(&f);
    f.probe.flip_count = 0;           /* our find-form was replaced (gone) */
    f.probe.flip_patched_count = 2;   /* ours + the stock natural !0 form */
    rc = diag_build(&f, NULL, out, sizeof out);
    CHECK(rc < 0);
    CHECK(strstr(out, "selfcheck=fail") != NULL);
  }

  /* 8. flip_state is a label, never a raw byte: a stock unpatched launcher
   *    reports flip_state=unpatched and the report builds clean. */
  {
    diag_facts_t f;
    base_facts(&f);
    f.launcher_flip_byte = 0x31;   /* '1' == unpatched */
    rc = diag_build(&f, NULL, out, sizeof out);
    CHECK(rc > 0);
    CHECK(strstr(out, "flip_state=unpatched") != NULL);
    CHECK(strstr(out, "flip_byte=") == NULL);
  }

  /* 9. REGRESSION (hardware find 2026-12-01): the STOCK 01.000.035 bundle
   *    naturally contains ONE supportsFirstPartyAuth(){return!0}, so an
   *    unpatched stock launcher has flip_count=1 AND flip_patched_count=1.
   *    R5 must NOT fire on that (the find-form is still present -> not ours),
   *    so a legitimate hash_gate/stage_io report builds in full, not a stub. */
  {
    diag_facts_t f;
    base_facts(&f);
    f.probe.flip_count = 1;           /* find-form still present: NOT patched */
    f.probe.flip_patched_count = 1;   /* the stock natural !0 form */
    rc = diag_build(&f, NULL, out, sizeof out);
    CHECK(rc > 0);
    CHECK(strstr(out, "selfcheck=fail") == NULL);
    CHECK(strstr(out, "fingerprint_src=live") != NULL);
  }

  if (fails == 0) {
    printf("all diag checks passed\n");
    return 0;
  }
  printf("%d diag check(s) FAILED\n", fails);
  return 1;
}
