/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ps5apple - HOST test for payload/src/seed_patch.c (not built for the PS5)
 *
 * Copyright (C) 2026 voidfnc
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version. See <https://www.gnu.org/licenses/>.
 *
 * ---------------------------------------------------------------------------
 * BUILD + RUN (Linux / WSL), from payload/:
 *
 *   cc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -DSP_TESTING -Isrc \
 *      -o /tmp/test_seed_patch tests/test_seed_patch.c src/seed_patch.c src/sha256.c
 *   /tmp/test_seed_patch            # regression tests; exit 0 = all passed
 *   /tmp/test_seed_patch -v         # same, echoing seed_patch's log lines
 *
 * (cc = gcc or clang. -DSP_TESTING compiles in the hook that lets a synthetic
 * buffer pass the pinned-sha gate; the ELF build never defines it.)
 *
 * CROSS-CHECK AGAINST tools/build_patch.py (byte-compare C vs Python):
 *
 *   # 1. synthetic input (no dump needed):
 *   mkdir -p /tmp/spx && /tmp/test_seed_patch --emit /tmp/spx
 *   python3 -I tests/crosscheck.py --dir /tmp/spx --synthetic
 *
 *   # 2. YOUR real stock dump (production sha gate, nothing relaxed):
 *   mkdir -p /tmp/spr && /tmp/test_seed_patch --real \
 *       ../dumps/applemusic-frontend-01.000.035/app/launcher.js \
 *       ../dumps/applemusic-frontend-01.000.035/app/Metrics.js /tmp/spr
 *   python3 -I tests/crosscheck.py --dir /tmp/spr
 *
 * Both modes write launcher.orig.js, Metrics.orig.js, launcher.c.js,
 * Metrics.c.js, mut.txt, uuid.txt, storefront.txt into the directory;
 * crosscheck.py runs build_patch.build_launcher/build_metrics on the .orig
 * files with the same mut/uuid/storefront and byte-compares with the .c files.
 * The mut used is the fixed FAKE token below, never a real one. In mode 2 the
 * directory holds copies of the proprietary dump: keep it outside the repo.
 *
 * The EXPECT_* digests below were produced by this test's first run and are
 * the values the Python tool also produces for the same synthetic input (see
 * the cross-check). If an anchor, the seed block, or the synthetic generator
 * is changed on purpose, re-run, re-cross-check, and update them.
 * ---------------------------------------------------------------------------
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "seed_patch.h"
#include "sha256.h"

/* ---- locked-in regression values --------------------------------------- */

#define EXPECT_SYNTH_ORIG_SHA   "fd36bacb952efcb8738a96b5d8495c04d400533275eca5d1a723891aa1e08d02"
#define EXPECT_LAUNCHER_SHA     "a4dd23b71b00ec4400b4a848dfa73d811656d1e1a7a1f069eb2fa7e57372eeed"
#define EXPECT_LAUNCHER_ALT_SHA "3852f03fad74ec1dae8a0d7ba68c5afeb7b5673f8837bbd4ad467f4a2841bf98"
#define EXPECT_METRICS_SHA      "214a0be5ff3aeca2d2eb3c9cc316dd9cab829a4323e7ab3a6014e625b5f8c908"
#define EXPECT_UUID             "3dfb1795-7517-8775-bf24-65b46219a06e"

/* A FAKE token: right alphabet and rough length, not a real credential. */
#define TEST_MUT \
  "AtEsTfAkEtOkEn0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ" \
  "+/0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ+/0123456789" \
  "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ=="
#define TEST_STOREFRONT_ALT "143444-2,29"
#define TEST_USERID_ALT     "Owner_42"

/* Same anchors as seed_patch.c / build_patch.py, at the offsets they have in
 * the real 01.000.035 launcher.js. */
#define FLIP_FIND    "supportsFirstPartyAuth(){return!1}"
#define SEED_ANCHOR  "const t=e.get(We.d.AMSKIT_LOCAL_STORAGE_VERSION_KEY,null,null);"
#define ISSUB_FIND   "isSubscribed(){return this.subscriptionStatus===He.Enabled}"
#define METRICS_FIND "if(e&&e.disabled)return"
#define AUTHRETRY_FIND "ne.C.onTokenUpdated((()=>(0,re.h)(e.cookies,e.iTunes.getBagValue(\"countryCode\"),e.musicSubscription)))}async setupAccountLinking"
#define MUTHDR_FIND  "else c[\"music-user-token\"]=a"
#define FLIP_AT      17498
#define SEED_AT      82288
#define ISSUB_AT     86684
#define METRICS_AT   4096
/* Past ISSUB_AT and clear of the prefix-untouched check [flip,seed) and the
 * mutation offsets (200000/300000/400000/500000); non-overlapping. */
#define MUTHDR_AT    120000
#define AUTHRETRY_AT 150000

/* ---- harness ------------------------------------------------------------ */

static int g_fail = 0;
static int g_checks = 0;
static int g_verbose = 0;
static char g_log[65536];
static size_t g_log_len = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
      g_fail++; \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
  } while (0)

/* Captures everything seed_patch logs so the test can prove no secret leaks. */
static void
test_logger(const char *fmt, ...) {
  char line[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  size_t l = strlen(line);
  if (g_log_len + l + 2 < sizeof g_log) {
    memcpy(g_log + g_log_len, line, l);
    g_log_len += l;
    g_log[g_log_len++] = '\n';
    g_log[g_log_len] = '\0';
  }
  if (g_verbose) {
    fprintf(stderr, "  log: %s\n", line);
  }
}

static void
sha_hex(const void *p, size_t n, char out[65]) {
  static const char hexd[] = "0123456789abcdef";
  amp_sha256_ctx ctx;
  uint8_t d[32];
  amp_sha256_init(&ctx);
  amp_sha256_update(&ctx, p, n);
  amp_sha256_final(&ctx, d);
  for (int i = 0; i < 32; i++) {
    out[i * 2] = hexd[d[i] >> 4];
    out[i * 2 + 1] = hexd[d[i] & 15];
  }
  out[64] = '\0';
}

/* Deterministic filler from an alphabet that cannot spell any anchor or
 * "ps5diag" (no 's', 'p', '5', '&', 'c' ...). */
static void
fill(uint8_t *buf, size_t n, uint32_t seed) {
  static const char alpha[] = "abdefghj;{}()=,.\n";
  uint32_t x = seed;
  for (size_t i = 0; i < n; i++) {
    x = x * 1103515245u + 12345u;
    buf[i] = (uint8_t)alpha[(x >> 16) % (sizeof alpha - 1)];
  }
}

static uint8_t *
make_synth_launcher(void) {
  uint8_t *b = malloc(SP_LAUNCHER_ORIG_SIZE);
  if (!b) abort();
  fill(b, SP_LAUNCHER_ORIG_SIZE, 0x5eed0001u);
  memcpy(b + FLIP_AT, FLIP_FIND, sizeof FLIP_FIND - 1);
  memcpy(b + SEED_AT, SEED_ANCHOR, sizeof SEED_ANCHOR - 1);
  memcpy(b + ISSUB_AT, ISSUB_FIND, sizeof ISSUB_FIND - 1);
  memcpy(b + MUTHDR_AT, MUTHDR_FIND, sizeof MUTHDR_FIND - 1);
  memcpy(b + AUTHRETRY_AT, AUTHRETRY_FIND, sizeof AUTHRETRY_FIND - 1);
  return b;
}

static uint8_t *
make_synth_metrics(void) {
  uint8_t *b = malloc(SP_METRICS_ORIG_SIZE);
  if (!b) abort();
  fill(b, SP_METRICS_ORIG_SIZE, 0x5eed0002u);
  memcpy(b + METRICS_AT, METRICS_FIND, sizeof METRICS_FIND - 1);
  return b;
}

static int
write_file(const char *dir, const char *name, const void *p, size_t n) {
  char path[1024];
  snprintf(path, sizeof path, "%s/%s", dir, name);
  FILE *f = fopen(path, "wb");
  if (!f) {
    perror(path);
    return -1;
  }
  size_t w = fwrite(p, 1, n, f);
  if (fclose(f) != 0 || w != n) {
    perror(path);
    return -1;
  }
  return 0;
}

static uint8_t *
read_file(const char *path, size_t *n) {
  FILE *f = fopen(path, "rb");
  if (!f) {
    perror(path);
    return NULL;
  }
  size_t cap = 4u << 20, len = 0;
  uint8_t *b = malloc(cap);
  if (!b) abort();
  len = fread(b, 1, cap, f);
  fclose(f);
  *n = len;
  return b;
}

/* ---- tests -------------------------------------------------------------- */

static void
test_uuid(void) {
  char u1[37], u2[37], u3[37];
  CHECK(sp_make_uuid(TEST_MUT, u1) == 0);
  CHECK(sp_make_uuid(TEST_MUT, u2) == 0);
  CHECK(strcmp(u1, u2) == 0);
  CHECK(strlen(u1) == 36);
  CHECK(u1[8] == '-' && u1[13] == '-' && u1[18] == '-' && u1[23] == '-');
  CHECK(sp_make_uuid(TEST_MUT "x", u3) == 0);
  CHECK(strcmp(u1, u3) != 0);
  CHECK(sp_make_uuid("", u3) != 0);
  CHECK(sp_make_uuid(NULL, u3) != 0);
  printf("uuid(TEST_MUT)          = %s\n", u1);
  CHECK(strcmp(u1, EXPECT_UUID) == 0);
}

static void
test_launcher(void) {
  uint8_t *orig = make_synth_launcher();
  char orig_sha[65], hex[65], uuid[37];
  uint8_t *out = NULL;
  size_t out_sz = 0;

  sha_hex(orig, SP_LAUNCHER_ORIG_SIZE, orig_sha);
  printf("synthetic orig sha256   = %s\n", orig_sha);
  CHECK(strcmp(orig_sha, EXPECT_SYNTH_ORIG_SHA) == 0);
  CHECK(sp_make_uuid(TEST_MUT, uuid) == 0);

  /* production gate: a synthetic buffer must be refused */
  sp_test_override_orig_sha(NULL);
  CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE, TEST_MUT, uuid,
                          NULL, NULL, &out, &out_sz) < 0);
  CHECK(out == NULL && out_sz == 0);

  /* uppercase hex must be accepted (case-insensitive compare) */
  char upper[65];
  for (int i = 0; i < 65; i++) {
    char ch = orig_sha[i];
    upper[i] = (ch >= 'a' && ch <= 'f') ? (char)(ch - 32) : ch;
  }
  sp_test_override_orig_sha(upper);

  /* -- the regression build: defaults for storefront / user id -- */
  CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE, TEST_MUT, uuid,
                          NULL, NULL, &out, &out_sz) == 0);
  CHECK(out != NULL);
  if (out) {
    sha_hex(out, out_sz, hex);
    printf("patched launcher sha256 = %s (size %zu)\n", hex, out_sz);
    CHECK(strcmp(hex, EXPECT_LAUNCHER_SHA) == 0);
    CHECK(out[SP_FLIP_OFFSET] == SP_PATCH_BYTE);
    /* prefix up to the seed anchor is untouched except the flip byte */
    CHECK(memcmp(out, orig, SP_FLIP_OFFSET) == 0);
    CHECK(memcmp(out + SP_FLIP_OFFSET + 1, orig + SP_FLIP_OFFSET + 1,
                 SEED_AT - SP_FLIP_OFFSET - 1) == 0);
    CHECK(memcmp(out + SEED_AT, "try{var __id=\"", 14) == 0);
    /* tail is byte-identical */
    CHECK(memcmp(out + out_sz - 4096, orig + SP_LAUNCHER_ORIG_SIZE - 4096,
                 4096) == 0);
    /* explicit defaults == NULL defaults */
    uint8_t *out2 = NULL;
    size_t out2_sz = 0;
    CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE, TEST_MUT, uuid,
                            "143441-1,29", "UserId_1", &out2, &out2_sz) == 0);
    CHECK(out2 && out2_sz == out_sz && memcmp(out, out2, out_sz) == 0);
    free(out2);
    free(out);
    out = NULL;
  }

  /* -- non-default storefront + user id -- */
  CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE, TEST_MUT, uuid,
                          TEST_STOREFRONT_ALT, TEST_USERID_ALT,
                          &out, &out_sz) == 0);
  if (out) {
    sha_hex(out, out_sz, hex);
    printf("patched (alt) sha256    = %s (size %zu)\n", hex, out_sz);
    CHECK(strcmp(hex, EXPECT_LAUNCHER_ALT_SHA) == 0);
    free(out);
    out = NULL;
  }

  /* -- rejections -- */
  CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE - 1, TEST_MUT, uuid,
                          NULL, NULL, &out, &out_sz) < 0);
  CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE, "ab\"cd", uuid,
                          NULL, NULL, &out, &out_sz) < 0);
  CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE, "ab\\cd", uuid,
                          NULL, NULL, &out, &out_sz) < 0);
  CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE, "", uuid,
                          NULL, NULL, &out, &out_sz) < 0);
  CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE, TEST_MUT, "not-a-uuid",
                          NULL, NULL, &out, &out_sz) < 0);
  CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE, TEST_MUT, uuid,
                          "1\";alert(1);\"", NULL, &out, &out_sz) < 0);
  CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE, TEST_MUT, uuid,
                          NULL, "a\\b", &out, &out_sz) < 0);
  CHECK(out == NULL);
  {
    char *big = malloc(SP_MUT_MAX + 2);
    if (!big) abort();
    memset(big, 'A', SP_MUT_MAX + 1);
    big[SP_MUT_MAX + 1] = '\0';
    CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE, big, uuid,
                            NULL, NULL, &out, &out_sz) < 0);
    big[SP_MUT_MAX] = '\0';   /* exactly the max must fit the seed buffer */
    CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE, big, uuid,
                            "12345678901234567890123456789012",
                            "1234567890123456789012345678901234567890"
                            "123456789012345678901234",
                            &out, &out_sz) == 0);
    free(out);
    out = NULL;
    free(big);
  }

  /* mutated inputs: each needs its own sha override to reach the check */
  struct {
    const char *what;
    size_t at;
    const char *bytes;
  } muts[] = {
    { "already flipped",        SP_FLIP_OFFSET, "0" },
    { "diag marker present",    200000, "ps5diag" },
    { "seed anchor twice",      300000, SEED_ANCHOR },
    { "issub anchor twice",     400000, ISSUB_FIND },
    { "flip anchor twice",      500000, FLIP_FIND },
    { "seed anchor missing",    SEED_AT, "XXXX" },
    { "issub anchor missing",   ISSUB_AT, "XXXX" },
  };
  for (size_t i = 0; i < sizeof muts / sizeof muts[0]; i++) {
    uint8_t *m = make_synth_launcher();
    char msha[65];
    memcpy(m + muts[i].at, muts[i].bytes, strlen(muts[i].bytes));
    sha_hex(m, SP_LAUNCHER_ORIG_SIZE, msha);
    sp_test_override_orig_sha(msha);
    int r = sp_build_launcher(m, SP_LAUNCHER_ORIG_SIZE, TEST_MUT, uuid,
                              NULL, NULL, &out, &out_sz);
    if (r >= 0) {
      fprintf(stderr, "  (case: %s)\n", muts[i].what);
    }
    CHECK(r < 0);
    CHECK(out == NULL);
    free(m);
  }
  /* flip anchor present but not at SP_FLIP_OFFSET */
  {
    uint8_t *m = make_synth_launcher();
    char msha[65];
    memcpy(m + FLIP_AT, "abdefghjabdefghjabdefghjabdefghjab", 34);
    memcpy(m + FLIP_AT + 100, FLIP_FIND, sizeof FLIP_FIND - 1);
    m[SP_FLIP_OFFSET] = 0x31;
    sha_hex(m, SP_LAUNCHER_ORIG_SIZE, msha);
    sp_test_override_orig_sha(msha);
    CHECK(sp_build_launcher(m, SP_LAUNCHER_ORIG_SIZE, TEST_MUT, uuid,
                            NULL, NULL, &out, &out_sz) < 0);
    free(m);
  }

  sp_test_override_orig_sha(NULL);
  free(orig);
}

static void
test_metrics(void) {
  uint8_t *orig = make_synth_metrics();
  uint8_t *out = NULL;
  size_t out_sz = 0;
  char hex[65];

  CHECK(sp_build_metrics(orig, SP_METRICS_ORIG_SIZE, &out, &out_sz) == 0);
  if (out) {
    CHECK(out_sz == SP_METRICS_ORIG_SIZE + 1);
    CHECK(memcmp(out + METRICS_AT, "if(!e||e.disabled)return", 24) == 0);
    sha_hex(out, out_sz, hex);
    printf("patched Metrics sha256  = %s (size %zu)\n", hex, out_sz);
    CHECK(strcmp(hex, EXPECT_METRICS_SHA) == 0);
    /* a patched file must not patch again (size gate) */
    uint8_t *again = NULL;
    size_t again_sz = 0;
    CHECK(sp_build_metrics(out, out_sz, &again, &again_sz) < 0);
    CHECK(again == NULL);
    free(out);
    out = NULL;
  }
  CHECK(sp_build_metrics(orig, SP_METRICS_ORIG_SIZE - 1, &out, &out_sz) < 0);
  memcpy(orig + 9000, METRICS_FIND, sizeof METRICS_FIND - 1);   /* twice */
  CHECK(sp_build_metrics(orig, SP_METRICS_ORIG_SIZE, &out, &out_sz) < 0);
  memcpy(orig + 9000, "XX", 2);
  memcpy(orig + METRICS_AT, "XX", 2);                           /* zero */
  CHECK(sp_build_metrics(orig, SP_METRICS_ORIG_SIZE, &out, &out_sz) < 0);
  CHECK(out == NULL);
  free(orig);
}

static char g_tmpdir[512];

static const char *
seed_file(const char *content, size_t len) {
  static char path[600];
  snprintf(path, sizeof path, "%s/seed.json", g_tmpdir);
  FILE *f = fopen(path, "wb");
  if (!f) {
    perror(path);
    exit(2);
  }
  fwrite(content, 1, len, f);
  fclose(f);
  return path;
}

static int
load(const char *json, char *mut, char *sf, char *uid, char *cap) {
  return sp_load_seed(seed_file(json, strlen(json)), mut, sf, uid, cap);
}

static void
test_seed(void) {
  char mut[SP_MUT_MAX + 1], sf[SP_STOREFRONT_MAX + 1];
  char uid[SP_USERID_MAX + 1], cap[SP_CAPTURED_AT_MAX + 1];

  /* canonical (the exact shape the capture ELF writes) */
  CHECK(load("{\"schema\":1,\"mut\":\"" TEST_MUT "\",\"userId\":\"" TEST_USERID_ALT
             "\",\"storefront\":\"" TEST_STOREFRONT_ALT "\","
             "\"capturedAt\":\"2026-11-30T21:00:00Z\","
             "\"expiresAt\":\"2027-05-29T21:00:00Z\","
             "\"source\":\"music.apple.com\"}\n",
             mut, sf, uid, cap) == 0);
  CHECK(strcmp(mut, TEST_MUT) == 0);
  CHECK(strcmp(sf, TEST_STOREFRONT_ALT) == 0);
  CHECK(strcmp(uid, TEST_USERID_ALT) == 0);
  CHECK(strcmp(cap, "2026-11-30T21:00:00Z") == 0);

  /* other key order, whitespace, unknown scalar keys, escaped slash */
  CHECK(load(" {\n  \"source\" : \"https:\\/\\/music.apple.com\",\n"
             "  \"extra\" : true, \"n\" : -12.5e3, \"z\" : null,\n"
             "  \"capturedAt\" : \"2026-12-01T00:00:00Z\",\n"
             "  \"mut\" : \"abc\\u0041def\" ,\n  \"schema\" : 1\n}\n",
             mut, sf, uid, cap) == 0);
  CHECK(strcmp(mut, "abcAdef") == 0);
  CHECK(strcmp(sf, "143441-1,29") == 0);
  CHECK(strcmp(uid, "UserId_1") == 0);
  CHECK(strcmp(cap, "2026-12-01T00:00:00Z") == 0);

  /* mut only -> defaults; empty optional strings -> defaults */
  CHECK(load("{\"mut\":\"tok\"}", mut, sf, uid, cap) == 0);
  CHECK(strcmp(mut, "tok") == 0 && strcmp(sf, "143441-1,29") == 0 &&
        strcmp(uid, "UserId_1") == 0 && cap[0] == '\0');
  CHECK(load("{\"mut\":\"tok\",\"storefront\":\"\",\"userId\":\"\"}",
             mut, sf, uid, cap) == 0);
  CHECK(strcmp(sf, "143441-1,29") == 0 && strcmp(uid, "UserId_1") == 0);

  /* a mut of exactly SP_MUT_MAX is accepted; one more is not */
  {
    size_t n = SP_MUT_MAX + 1;
    char *j = malloc(n + 32);
    if (!j) abort();
    strcpy(j, "{\"mut\":\"");
    memset(j + 8, 'A', n);
    strcpy(j + 8 + n, "\"}");
    CHECK(load(j, mut, sf, uid, cap) != 0);
    CHECK(mut[0] == '\0');
    strcpy(j + 8 + n - 1, "\"}");
    CHECK(load(j, mut, sf, uid, cap) == 0);
    CHECK(strlen(mut) == SP_MUT_MAX);
    free(j);
  }

  /* malformed / rejected */
  static const char *const bad[] = {
    "",
    "   ",
    "{",
    "[\"mut\"]",
    "{\"mut\":\"abc\"",
    "{\"mut\":\"abc",
    "{\"mut\":\"abc\",}",
    "{\"mut\" \"abc\"}",
    "{mut:\"abc\"}",
    "{\"schema\":1}",
    "{\"mut\":\"\"}",
    "{\"mut\":123}",
    "{\"mut\":null}",
    "{\"mut\":\"a\\\"b\"}",              /* decodes to a"b   */
    "{\"mut\":\"a\\\\b\"}",              /* decodes to a\b   */
    "{\"mut\":\"a\\u0022b\"}",           /* decodes to a"b   */
    "{\"mut\":\"a\\u005cb\"}",           /* decodes to a\b   */
    "{\"mut\":\"a b\"}",
    "{\"mut\":\"a\\nb\"}",
    "{\"mut\":\"a\\u00e9b\"}",
    "{\"mut\":\"a\\qb\"}",
    "{\"mut\":\"abc\"} trailing",
    "{\"mut\":\"abc\"}{\"mut\":\"abc\"}",
    "{\"schema\":2,\"mut\":\"abc\"}",
    "{\"schema\":\"1\",\"mut\":\"abc\"}",
    "{\"schema\":1,\"schema\":1,\"mut\":\"abc\"}",
    "{\"mut\":\"abc\",\"mut\":\"abc\"}",
    "{\"mut\":{\"a\":1}}",
    "{\"mut\":\"abc\",\"x\":[1,2]}",
    "{\"mut\":\"abc\",\"x\":{}}",
    "{\"mut\":\"abc\",\"storefront\":\"1\\\"2\"}",
    "{\"mut\":\"abc\",\"userId\":\"a\\\\b\"}",
    "{\"mut\":\"abc\",\"storefront\":"
      "\"123456789012345678901234567890123\"}",        /* 33 > max 32 */
    "{\"mut\":\"abc\",\"capturedAt\":"
      "\"2026-11-30T21:00:00.000000000+00:00\"}",      /* 35 > max 32 */
  };
  for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    strcpy(mut, "stale");
    int r = load(bad[i], mut, sf, uid, cap);
    if (r == 0) {
      fprintf(stderr, "  (accepted bad seed #%zu: %s)\n", i, bad[i]);
    }
    CHECK(r != 0);
    CHECK(mut[0] == '\0' && sf[0] == '\0' && uid[0] == '\0' && cap[0] == '\0');
  }

  /* embedded NUL and oversized file */
  {
    const char nul[] = "{\"mut\":\"ab\0cd\"}";
    CHECK(sp_load_seed(seed_file(nul, sizeof nul - 1), mut, sf, uid, cap) != 0);
    size_t n = 9000;
    char *big = malloc(n);
    if (!big) abort();
    memset(big, ' ', n);
    memcpy(big, "{\"mut\":\"abc\"}", 13);
    CHECK(sp_load_seed(seed_file(big, n), mut, sf, uid, cap) != 0);
    free(big);
  }

  /* missing file */
  {
    char path[600];
    snprintf(path, sizeof path, "%s/does-not-exist.json", g_tmpdir);
    CHECK(sp_load_seed(path, mut, sf, uid, cap) != 0);
  }
}

/* End-to-end: seed.json -> uuid -> launcher, as the watcher will chain it. */
static void
test_pipeline(void) {
  char mut[SP_MUT_MAX + 1], sf[SP_STOREFRONT_MAX + 1];
  char uid[SP_USERID_MAX + 1], cap[SP_CAPTURED_AT_MAX + 1];
  char uuid[37], orig_sha[65], hex[65];
  uint8_t *orig = make_synth_launcher();
  uint8_t *out = NULL;
  size_t out_sz = 0;

  sha_hex(orig, SP_LAUNCHER_ORIG_SIZE, orig_sha);
  sp_test_override_orig_sha(orig_sha);
  CHECK(load("{\"schema\":1,\"mut\":\"" TEST_MUT "\"}", mut, sf, uid, cap) == 0);
  CHECK(sp_make_uuid(mut, uuid) == 0);
  CHECK(sp_build_launcher(orig, SP_LAUNCHER_ORIG_SIZE, mut, uuid, sf, uid,
                          &out, &out_sz) == 0);
  if (out) {
    sha_hex(out, out_sz, hex);
    CHECK(strcmp(hex, EXPECT_LAUNCHER_SHA) == 0);
    free(out);
  }
  sp_test_override_orig_sha(NULL);
  free(orig);
}

/* Nothing seed_patch logged may contain a seed.json value. */
static void
test_no_secret_in_logs(void) {
  char uuid[37];
  sp_make_uuid(TEST_MUT, uuid);
  CHECK(g_log_len > 0);
  CHECK(strstr(g_log, TEST_MUT) == NULL);
  CHECK(strstr(g_log, "AtEsTfAkEtOkEn") == NULL);
  CHECK(strstr(g_log, uuid) == NULL);
  CHECK(strstr(g_log, TEST_STOREFRONT_ALT) == NULL);
  CHECK(strstr(g_log, TEST_USERID_ALT) == NULL);
  CHECK(strstr(g_log, "2026-11-30T21") == NULL);
}

/* ---- cross-check emitters ----------------------------------------------- */

static int
emit(const char *dir, const uint8_t *l, size_t l_sz,
     const uint8_t *m, size_t m_sz) {
  char uuid[37];
  uint8_t *lo = NULL, *mo = NULL;
  size_t lo_sz = 0, mo_sz = 0;
  int rc = 1;

  if (sp_make_uuid(TEST_MUT, uuid) != 0 ||
      sp_build_launcher(l, l_sz, TEST_MUT, uuid, TEST_STOREFRONT_ALT, NULL,
                        &lo, &lo_sz) != 0 ||
      sp_build_metrics(m, m_sz, &mo, &mo_sz) != 0) {
    fprintf(stderr, "emit: C build failed\n");
    goto done;
  }
  if (write_file(dir, "launcher.orig.js", l, l_sz) ||
      write_file(dir, "Metrics.orig.js", m, m_sz) ||
      write_file(dir, "launcher.c.js", lo, lo_sz) ||
      write_file(dir, "Metrics.c.js", mo, mo_sz) ||
      write_file(dir, "mut.txt", TEST_MUT, strlen(TEST_MUT)) ||
      write_file(dir, "uuid.txt", uuid, 36) ||
      write_file(dir, "storefront.txt", TEST_STOREFRONT_ALT,
                 strlen(TEST_STOREFRONT_ALT))) {
    goto done;
  }
  printf("wrote cross-check set to %s (launcher %zu -> %zu, Metrics %zu -> %zu)\n",
         dir, l_sz, lo_sz, m_sz, mo_sz);
  rc = 0;
done:
  free(lo);
  free(mo);
  return rc;
}

int
main(int argc, char **argv) {
  if (argc == 3 && strcmp(argv[1], "--emit") == 0) {
    uint8_t *l = make_synth_launcher();
    uint8_t *m = make_synth_metrics();
    char sha[65];
    sha_hex(l, SP_LAUNCHER_ORIG_SIZE, sha);
    sp_test_override_orig_sha(sha);
    int rc = emit(argv[2], l, SP_LAUNCHER_ORIG_SIZE, m, SP_METRICS_ORIG_SIZE);
    free(l);
    free(m);
    return rc;
  }
  if (argc == 5 && strcmp(argv[1], "--real") == 0) {
    size_t l_sz = 0, m_sz = 0;
    uint8_t *l = read_file(argv[2], &l_sz);
    uint8_t *m = read_file(argv[3], &m_sz);
    int rc = 1;
    if (l && m) {
      rc = emit(argv[4], l, l_sz, m, m_sz);   /* production sha gate */
    }
    free(l);
    free(m);
    return rc;
  }
  if (argc == 2 && strcmp(argv[1], "-v") == 0) {
    g_verbose = 1;
  } else if (argc != 1) {
    fprintf(stderr,
            "usage: %s [-v]\n"
            "       %s --emit OUTDIR\n"
            "       %s --real LAUNCHER_JS METRICS_JS OUTDIR\n",
            argv[0], argv[0], argv[0]);
    return 2;
  }

  const char *tmp = getenv("TMPDIR");
  snprintf(g_tmpdir, sizeof g_tmpdir, "%s/sp_test_XXXXXX", tmp ? tmp : "/tmp");
  if (!mkdtemp(g_tmpdir)) {
    perror("mkdtemp");
    return 2;
  }

  sp_set_logger(test_logger);
  test_uuid();
  test_launcher();
  test_metrics();
  test_seed();
  test_pipeline();
  test_no_secret_in_logs();

  {
    char path[600];
    snprintf(path, sizeof path, "%s/seed.json", g_tmpdir);
    unlink(path);
    rmdir(g_tmpdir);
  }

  if (g_fail) {
    fprintf(stderr, "%d of %d checks FAILED\n", g_fail, g_checks);
    return 1;
  }
  printf("all %d checks passed\n", g_checks);
  return 0;
}
