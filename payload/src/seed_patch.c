/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ps5apple - on-console patch builder (C port of tools/build_patch.py)
 *
 * Takes the stock, unmodified Apple Music (PS5 01.000.035) launcher.js and
 * Metrics.js as read from the installed title, plus the owner's own
 * media-user-token from /data/ps5apple/seed.json, and produces the patched
 * copies the watcher stages into its overlay. The output is byte-for-byte
 * what tools/build_patch.py emits for the same (orig, mut, uuid, storefront).
 *
 * No Apple code is carried here: the anchor strings are short minified
 * signatures used only to locate each edit in the owner's own files.
 *
 * SECRET HYGIENE: the mut, the uuid, and every other seed.json value are
 * never passed to the logger. Only lengths, counts, and status are logged.
 * Scratch buffers that held the mut are wiped before they are released.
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

/*
 * MAKEFILE CHANGES needed to link this into ps5apple.elf (payload/Makefile):
 *
 *   -SRCS        := src/ps5apple.c src/sha256.c
 *   +SRCS        := src/ps5apple.c src/sha256.c src/seed_patch.c
 *
 *   -$(ELF): $(SRCS) src/sha256.h
 *   +$(ELF): $(SRCS) src/sha256.h src/seed_patch.h
 *
 * Nothing else: no new libraries (LDLIBS unchanged), no new CFLAGS. Do NOT
 * add -DSP_TESTING to the ELF build; that flag exists only for the host test
 * (payload/tests/test_seed_patch.c) and compiles in a hook that relaxes the
 * stock-launcher sha gate.
 *
 * Integration notes for ps5apple.c:
 *   - call sp_set_logger(vlog) once at startup (vlog appends its own newline
 *     and timestamp; sp_log passes a single preformatted "%s").
 *   - sp_build_launcher keeps a ~5 KiB scratch buffer on the stack; fine for
 *     the main poll thread, keep it off any tiny-stack thread.
 *   - Metrics.js grows by one byte (13380 -> 13381), which matches the
 *     existing METRICS_SIZE in ps5apple.c.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "seed_patch.h"
#include "sha256.h"

/* ---- the supported build (Apple Music PS5 01.000.035) ------------------ */

const char SP_LAUNCHER_ORIG_SHA[65] =
    "bcc6c3efe9ac5e983a2f6b93774860243064ad8939fc5fac99c484ed4911cf60";

/* Minified signatures used only to locate edits. Identical to the constants
 * of the same names in tools/build_patch.py. */
#define FLIP_FIND    "supportsFirstPartyAuth(){return!1}"
#define FLIP_REPL    "supportsFirstPartyAuth(){return!0}"
#define SEED_ANCHOR  "const t=e.get(We.d.AMSKIT_LOCAL_STORAGE_VERSION_KEY,null,null);"
#define ISSUB_FIND   "isSubscribed(){return this.subscriptionStatus===He.Enabled}"
#define ISSUB_REPL   "isSubscribed(){return!0}"
#define METRICS_FIND "if(e&&e.disabled)return"
#define METRICS_REPL "if(!e||e.disabled)return"
/* auth-warmup-retry: re-send the hand-off at 1.5/4/9s (additive, offset > flip) */
#define AUTHRETRY_FIND "ne.C.onTokenUpdated((()=>(0,re.h)(e.cookies,e.iTunes.getBagValue(\"countryCode\"),e.musicSubscription)))}async setupAccountLinking"
#define AUTHRETRY_REPL "ne.C.onTokenUpdated((()=>(0,re.h)(e.cookies,e.iTunes.getBagValue(\"countryCode\"),e.musicSubscription)));for(const _t of[1500,4000,9000])setTimeout((()=>{try{(0,re.h)(e.cookies,e.iTunes.getBagValue(\"countryCode\"),e.musicSubscription)}catch(_){}}),_t)}async setupAccountLinking"
/* unconditional music-user-token header (length-neutral: 28 -> 28 bytes) */
#define MUTHDR_FIND  "else c[\"music-user-token\"]=a"
#define MUTHDR_REPL  "a&&(c[\"music-user-token\"]=a)"
#define DIAG_MARKER  "ps5diag"

#define DEFAULT_STOREFRONT "143441-1,29"
#define DEFAULT_USER_ID    "UserId_1"

/*
 * The account-seed block, followed by the anchor it is spliced in front of.
 * This is build_patch.py's `seed` expression (lines 101-115) with the three
 * Python concatenations (acct_id, mut, storefront) turned into %s, in the
 * same order, and the two hardcoded "UserId_1" literals turned into %s so the
 * seed.json userId can be honoured (the default reproduces the Python text
 * exactly). There is no other '%' in the text, so no escaping is involved.
 *
 * Argument order: uuid, mut, storefront, user_id, user_id.
 */
#define SEED_FMT \
  "try{" \
  "var __id=\"%s\",__mut=\"%s\",__sf=\"%s\";" \
  "var __n=new Date().toISOString(),__f=new Date(Date.now()+315360000000).toISOString();" \
  "var __acct=[{identifier:__id,identity:{accountId:\"%s\",username:\"%s\"}," \
  "storefront:{storefront:__sf},properties:{firstName:\"\",lastName:\"\",username:\"\",signedIn:true,activationOrder:0}}];" \
  "var __jar={version:\"tough-cookie@2.5.0\",storeType:\"MemoryCookieStore\",rejectPublicSuffixes:true,cookies:[" \
  "{key:\"media-user-token\",value:__mut,expires:__f,domain:\"apple.com\",path:\"/\",secure:true,httpOnly:false,hostOnly:false,creation:__n,lastAccessed:__n}]};" \
  "e.set(\"account.previousAccounts.5\",__acct,null);" \
  "e.set(\"ActiveAccount\",__id,null);" \
  "e.set(\"cookies.\"+__id,__jar,null);" \
  "e.set(\"music.gdpr.deviceObject\",{consentDate:Date.now(),version:7,dsPersonId:\"\"},null);" \
  "e.set(We.d.AMSKIT_LOCAL_STORAGE_VERSION_KEY,2,null);" \
  "}catch(_){}" \
  SEED_ANCHOR

/* Worst case: the fixed text (< 1 KiB) + mut + storefront + 2x user id + uuid. */
#define SEED_BUF_SIZE \
  (1024 + SP_MUT_MAX + SP_STOREFRONT_MAX + 2 * SP_USERID_MAX + 36 + 1)

#define SEED_FILE_MAX 8192   /* seed.json is a few hundred bytes + the mut */

/* ---- logging ----------------------------------------------------------- */

static sp_logger_t g_logger = NULL;

void
sp_set_logger(sp_logger_t logger) {
  g_logger = logger;
}

#if defined(__GNUC__) || defined(__clang__)
static void sp_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#endif

/* NEVER pass a seed.json value (mut, uuid, storefront, userId, capturedAt)
 * to this function. Lengths and status only. */
static void
sp_log(const char *fmt, ...) {
  char line[256];
  va_list ap;

  va_start(ap, fmt);
  int n = vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  if (n < 0) {
    return;
  }
  if (g_logger) {
    g_logger("%s", line);
  } else {
    fprintf(stderr, "seed_patch: %s\n", line);
  }
}

/* ---- small helpers ----------------------------------------------------- */

/* memset that the optimizer may not drop (for buffers that held the mut). */
static void
sp_wipe(void *p, size_t n) {
  volatile uint8_t *v = (volatile uint8_t *)p;
  while (n--) {
    *v++ = 0;
  }
}

static void
sp_wipe_free(uint8_t *p, size_t n) {
  if (p) {
    sp_wipe(p, n);
    free(p);
  }
}

/* First occurrence of needle in hay, or NULL. */
static const uint8_t *
sp_find(const uint8_t *hay, size_t hay_len, const char *needle, size_t nlen) {
  if (nlen == 0 || hay_len < nlen) {
    return NULL;
  }
  const uint8_t *p = hay;
  const uint8_t *last = hay + (hay_len - nlen);
  while (p <= last) {
    p = memchr(p, (unsigned char)needle[0], (size_t)(last - p) + 1);
    if (!p) {
      return NULL;
    }
    if (memcmp(p, needle, nlen) == 0) {
      return p;
    }
    p++;
  }
  return NULL;
}

/* Non-overlapping occurrence count (the semantics of Python's bytes.count).
 * If first_off is non-NULL it receives the offset of the first match. */
static size_t
sp_count(const uint8_t *hay, size_t hay_len, const char *needle, size_t nlen,
         size_t *first_off) {
  size_t count = 0;
  size_t pos = 0;

  while (pos <= hay_len) {
    const uint8_t *m = sp_find(hay + pos, hay_len - pos, needle, nlen);
    if (!m) {
      break;
    }
    if (count == 0 && first_off) {
      *first_off = (size_t)(m - hay);
    }
    count++;
    pos = (size_t)(m - hay) + nlen;
  }
  return count;
}

/* Read-only diagnostic probe: count our anchor strings in the installed files.
 * Emits only counts/offsets of OUR OWN strings; never copies or returns a byte
 * of the caller's buffers, never allocates, never mutates. See sp_probe_t. */
void
sp_probe(const uint8_t *launcher, size_t launcher_sz,
         const uint8_t *metrics, size_t metrics_sz, sp_probe_t *out) {
  if (!out) {
    return;
  }
  memset(out, 0, sizeof *out);

  if (launcher && launcher_sz) {
    out->flip_count = sp_count(launcher, launcher_sz, FLIP_FIND,
                               sizeof FLIP_FIND - 1, &out->flip_off);
    out->flip_patched_count = sp_count(launcher, launcher_sz, FLIP_REPL,
                                       sizeof FLIP_REPL - 1, NULL);
    out->seed_anchor_count = sp_count(launcher, launcher_sz, SEED_ANCHOR,
                                      sizeof SEED_ANCHOR - 1,
                                      &out->seed_anchor_off);
    out->issub_count = sp_count(launcher, launcher_sz, ISSUB_FIND,
                                sizeof ISSUB_FIND - 1, &out->issub_off);
    out->issub_patched_count = sp_count(launcher, launcher_sz, ISSUB_REPL,
                                        sizeof ISSUB_REPL - 1, NULL);
    out->diag_marker_count = sp_count(launcher, launcher_sz, DIAG_MARKER,
                                      sizeof DIAG_MARKER - 1, NULL);
  }
  if (metrics && metrics_sz) {
    out->metrics_count = sp_count(metrics, metrics_sz, METRICS_FIND,
                                  sizeof METRICS_FIND - 1, &out->metrics_off);
    out->metrics_patched_count = sp_count(metrics, metrics_sz, METRICS_REPL,
                                          sizeof METRICS_REPL - 1, NULL);
  }
}

/*
 * Python: `if data.count(find) != 1: die(...)` then
 *         `data.replace(find, repl, 1)`.
 * Builds [prefix][repl][suffix] into a new malloc'd buffer. `what` is a fixed
 * label for diagnostics (never caller data).
 */
static int
sp_replace_once(const uint8_t *in, size_t in_sz,
                const char *find, size_t find_len,
                const char *repl, size_t repl_len,
                const char *what,
                uint8_t **out, size_t *out_sz) {
  size_t off = 0;
  size_t n = sp_count(in, in_sz, find, find_len, &off);

  if (n != 1) {
    sp_log("%s anchor matched %zu times, expected exactly 1 "
           "(unsupported build or already patched)", what, n);
    return -1;
  }

  size_t new_sz = in_sz - find_len + repl_len;
  uint8_t *buf = malloc(new_sz ? new_sz : 1);
  if (!buf) {
    sp_log("%s: out of memory (%zu bytes)", what, new_sz);
    return -1;
  }
  memcpy(buf, in, off);
  memcpy(buf + off, repl, repl_len);
  memcpy(buf + off + repl_len, in + off + find_len, in_sz - off - find_len);

  *out = buf;
  *out_sz = new_sz;
  return 0;
}

static void
sp_sha256_hex(const void *data, size_t len, char out_hex[65]) {
  static const char hexd[] = "0123456789abcdef";
  amp_sha256_ctx ctx;
  uint8_t digest[32];

  amp_sha256_init(&ctx);
  amp_sha256_update(&ctx, data, len);
  amp_sha256_final(&ctx, digest);
  for (int i = 0; i < 32; i++) {
    out_hex[i * 2] = hexd[digest[i] >> 4];
    out_hex[i * 2 + 1] = hexd[digest[i] & 0x0f];
  }
  out_hex[64] = '\0';
  sp_wipe(&ctx, sizeof ctx);
}

static int
sp_hex_equal_nocase(const char *a, const char *b) {
  for (;; a++, b++) {
    char ca = *a, cb = *b;
    if (ca >= 'A' && ca <= 'F') ca = (char)(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'F') cb = (char)(cb - 'A' + 'a');
    if (ca != cb) {
      return 0;
    }
    if (ca == '\0') {
      return 1;
    }
  }
}

static int
sp_is_hex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

/* xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx */
static int
sp_uuid_shape_ok(const char *u) {
  if (strlen(u) != 36) {
    return 0;
  }
  for (int i = 0; i < 36; i++) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (u[i] != '-') return 0;
    } else if (!sp_is_hex(u[i])) {
      return 0;
    }
  }
  return 1;
}

static int
sp_has_quote_or_backslash(const char *s) {
  return strchr(s, '"') != NULL || strchr(s, '\\') != NULL;
}

/* ---- pinned-sha gate (with a host-test-only override) ------------------ */

#ifdef SP_TESTING
static const char *g_test_orig_sha = NULL;

void
sp_test_override_orig_sha(const char *hex64) {
  g_test_orig_sha = hex64;
}
#endif

static const char *
sp_expected_orig_sha(void) {
#ifdef SP_TESTING
  if (g_test_orig_sha) {
    return g_test_orig_sha;
  }
#endif
  return SP_LAUNCHER_ORIG_SHA;
}

/* ---- launcher.js -------------------------------------------------------- */

int
sp_build_launcher(const uint8_t *orig, size_t orig_sz,
                  const char *mut, const char *uuid,
                  const char *storefront, const char *user_id,
                  uint8_t **out, size_t *out_sz) {
  char hex[65];
  char seed[SEED_BUF_SIZE];
  uint8_t *s1 = NULL, *s2 = NULL, *s3 = NULL, *s4 = NULL, *s5 = NULL;
  size_t s1_sz = 0, s2_sz = 0, s3_sz = 0, s4_sz = 0, s5_sz = 0;
  int seed_len = 0;
  int rc = -1;

  if (out) *out = NULL;
  if (out_sz) *out_sz = 0;
  if (!orig || !mut || !uuid || !out || !out_sz) {
    sp_log("launcher: bad arguments");
    return -1;
  }
  if (!storefront) storefront = DEFAULT_STOREFRONT;
  if (!user_id) user_id = DEFAULT_USER_ID;

  /* -- preconditions, in build_patch.py's order (lines 80-89) -- */
  if (orig_sz != SP_LAUNCHER_ORIG_SIZE) {
    sp_log("launcher: %zu bytes, expected %d (unsupported build)",
           orig_sz, SP_LAUNCHER_ORIG_SIZE);
    return -1;
  }
  sp_sha256_hex(orig, orig_sz, hex);
  if (!sp_hex_equal_nocase(hex, sp_expected_orig_sha())) {
    sp_log("launcher: sha256 does not match the supported 01.000.035 build");
    return -1;
  }
  if (orig[SP_FLIP_OFFSET] != 0x31) {
    sp_log("launcher: flip byte is 0x%02x, not 0x31 "
           "(wrong build or already patched)", orig[SP_FLIP_OFFSET]);
    return -1;
  }
  if (sp_find(orig, orig_sz, DIAG_MARKER, sizeof DIAG_MARKER - 1)) {
    sp_log("launcher: already contains injected markers; need a clean copy");
    return -1;
  }
  if (sp_has_quote_or_backslash(mut)) {
    sp_log("launcher: token contains a character that cannot be embedded safely");
    return -1;
  }

  /* -- checks the Python tool leaves to its CLI / cannot hit -- */
  size_t mut_len = strlen(mut);
  if (mut_len == 0 || mut_len > SP_MUT_MAX) {
    sp_log("launcher: token length %zu out of range (1..%d)",
           mut_len, SP_MUT_MAX);
    return -1;
  }
  if (!sp_uuid_shape_ok(uuid)) {
    sp_log("launcher: account id is not a 36-char uuid-shaped string");
    return -1;
  }
  /* storefront / user_id are spliced into JS string literals exactly like
   * the mut, so they get the same embedding rule. */
  if (strlen(storefront) > SP_STOREFRONT_MAX ||
      sp_has_quote_or_backslash(storefront)) {
    sp_log("launcher: storefront rejected (len=%zu, max %d, no quote/backslash)",
           strlen(storefront), SP_STOREFRONT_MAX);
    return -1;
  }
  if (strlen(user_id) == 0 || strlen(user_id) > SP_USERID_MAX ||
      sp_has_quote_or_backslash(user_id)) {
    sp_log("launcher: user id rejected (len=%zu, max %d, no quote/backslash)",
           strlen(user_id), SP_USERID_MAX);
    return -1;
  }

  /* -- 1. first-party flip (Python lines 93-96) --
   * Python asserts count >= 1 and replaces the first match; this port
   * requires exactly one. Same result for the sha-pinned stock file. */
  if (sp_replace_once(orig, orig_sz,
                      FLIP_FIND, sizeof FLIP_FIND - 1,
                      FLIP_REPL, sizeof FLIP_REPL - 1,
                      "first-party-auth", &s1, &s1_sz) != 0) {
    goto done;
  }
  if (s1_sz <= SP_FLIP_OFFSET || s1[SP_FLIP_OFFSET] != SP_PATCH_BYTE) {
    sp_log("launcher: flip did not land at the expected offset");
    goto done;
  }

  /* -- 2. account seed, spliced in front of SEED_ANCHOR (lines 99-116) -- */
  seed_len = snprintf(seed, sizeof seed, SEED_FMT,
                      uuid, mut, storefront, user_id, user_id);
  if (seed_len < 0 || (size_t)seed_len >= sizeof seed) {
    sp_log("launcher: seed block does not fit (%d bytes, buffer %zu)",
           seed_len, sizeof seed);
    goto done;
  }
  if (sp_replace_once(s1, s1_sz,
                      SEED_ANCHOR, sizeof SEED_ANCHOR - 1,
                      seed, (size_t)seed_len,
                      "account-seed", &s2, &s2_sz) != 0) {
    goto done;
  }

  /* -- 3. subscription gate (lines 119-121); counted on the seeded buffer,
   *       as the Python does -- */
  if (sp_replace_once(s2, s2_sz,
                      ISSUB_FIND, sizeof ISSUB_FIND - 1,
                      ISSUB_REPL, sizeof ISSUB_REPL - 1,
                      "subscription-gate", &s3, &s3_sz) != 0) {
    goto done;
  }

  /* -- 4. auth warm-up retry: re-send the first-party Authenticate hand-off at
   *       1.5/4/9s after music-service init so the first play does not race the
   *       one-shot native hand-off (build_patch.py step 4) -- */
  if (sp_replace_once(s3, s3_sz,
                      AUTHRETRY_FIND, sizeof AUTHRETRY_FIND - 1,
                      AUTHRETRY_REPL, sizeof AUTHRETRY_REPL - 1,
                      "auth-warmup-retry", &s4, &s4_sz) != 0) {
    goto done;
  }

  /* -- 5. unconditional music-user-token header (build_patch.py step 5) -- */
  if (sp_replace_once(s4, s4_sz,
                      MUTHDR_FIND, sizeof MUTHDR_FIND - 1,
                      MUTHDR_REPL, sizeof MUTHDR_REPL - 1,
                      "mut-header", &s5, &s5_sz) != 0) {
    goto done;
  }

  sp_log("launcher: patched ok (in=%zu out=%zu seed_block=%zu token_len=%zu)",
         orig_sz, s5_sz, (size_t)seed_len - (sizeof SEED_ANCHOR - 1), mut_len);
  *out = s5;
  *out_sz = s5_sz;
  s5 = NULL;
  rc = 0;

done:
  sp_wipe(seed, sizeof seed);
  free(s1);                 /* flip only: no secret in it */
  sp_wipe_free(s2, s2_sz);  /* carries the seed block */
  sp_wipe_free(s3, s3_sz);
  sp_wipe_free(s4, s4_sz);  /* carries the seed block too */
  sp_wipe_free(s5, s5_sz);
  return rc;
}

/* ---- Metrics.js --------------------------------------------------------- */

int
sp_build_metrics(const uint8_t *orig, size_t orig_sz,
                 uint8_t **out, size_t *out_sz) {
  if (out) *out = NULL;
  if (out_sz) *out_sz = 0;
  if (!orig || !out || !out_sz) {
    sp_log("metrics: bad arguments");
    return -1;
  }
  if (orig_sz != SP_METRICS_ORIG_SIZE) {
    sp_log("metrics: %zu bytes, expected %d (unsupported build)",
           orig_sz, SP_METRICS_ORIG_SIZE);
    return -1;
  }
  if (sp_replace_once(orig, orig_sz,
                      METRICS_FIND, sizeof METRICS_FIND - 1,
                      METRICS_REPL, sizeof METRICS_REPL - 1,
                      "metrics-guard", out, out_sz) != 0) {
    return -1;
  }
  sp_log("metrics: patched ok (in=%zu out=%zu)", orig_sz, *out_sz);
  return 0;
}

/* ---- uuid --------------------------------------------------------------- */

int
sp_make_uuid(const char *mut, char out[37]) {
  char hex[65];

  if (!out) {
    return -1;
  }
  out[0] = '\0';
  if (!mut || mut[0] == '\0') {
    sp_log("uuid: empty token");
    return -1;
  }
  sp_sha256_hex(mut, strlen(mut), hex);

  /* first 32 hex chars as 8-4-4-4-12 */
  int o = 0;
  for (int i = 0; i < 32; i++) {
    if (i == 8 || i == 12 || i == 16 || i == 20) {
      out[o++] = '-';
    }
    out[o++] = hex[i];
  }
  out[o] = '\0';
  sp_wipe(hex, sizeof hex);
  return 0;
}

/* ---- seed.json ---------------------------------------------------------- */
/*
 * Strict reader for the one flat object the capture ELF writes:
 *
 *   {"schema":1,"mut":"...","userId":"...","storefront":"...",
 *    "capturedAt":"...","expiresAt":"...","source":"music.apple.com"}
 *
 * Any key order. Values may be strings, numbers, or true/false/null; nested
 * objects and arrays are rejected. Unknown keys are skipped. This is not a
 * general JSON parser and is not meant to become one.
 */

typedef struct {
  const char *p;
  const char *end;
} sp_cur;

static void
sp_skip_ws(sp_cur *c) {
  while (c->p < c->end &&
         (*c->p == ' ' || *c->p == '\t' || *c->p == '\n' || *c->p == '\r')) {
    c->p++;
  }
}

static int
sp_hexval(char ch) {
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
  if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
  return -1;
}

/*
 * Parses a JSON string at c->p (which must be on the opening quote), decoding
 * escapes. If dst is non-NULL the decoded bytes are stored NUL-terminated
 * (cap includes the NUL). Returns 0 ok, -1 malformed, -2 too long for dst.
 * Raw control characters and non-ASCII \u escapes are rejected.
 */
static int
sp_parse_string(sp_cur *c, char *dst, size_t cap) {
  size_t n = 0;
  int too_long = 0;

  if (c->p >= c->end || *c->p != '"') {
    return -1;
  }
  c->p++;
  for (;;) {
    if (c->p >= c->end) {
      return -1;
    }
    unsigned char ch = (unsigned char)*c->p++;
    if (ch == '"') {
      break;
    }
    if (ch < 0x20) {
      return -1;
    }
    if (ch == '\\') {
      if (c->p >= c->end) {
        return -1;
      }
      char e = *c->p++;
      switch (e) {
      case '"':  ch = '"';  break;
      case '\\': ch = '\\'; break;
      case '/':  ch = '/';  break;
      case 'b':  ch = '\b'; break;
      case 'f':  ch = '\f'; break;
      case 'n':  ch = '\n'; break;
      case 'r':  ch = '\r'; break;
      case 't':  ch = '\t'; break;
      case 'u': {
        if (c->end - c->p < 4) {
          return -1;
        }
        int v = 0;
        for (int i = 0; i < 4; i++) {
          int h = sp_hexval(c->p[i]);
          if (h < 0) {
            return -1;
          }
          v = (v << 4) | h;
        }
        c->p += 4;
        if (v == 0 || v > 0x7f) {
          return -1;
        }
        ch = (unsigned char)v;
        break;
      }
      default:
        return -1;
      }
    }
    if (dst) {
      if (n + 1 < cap) {
        dst[n++] = (char)ch;
      } else {
        too_long = 1;
      }
    }
  }
  if (dst && cap) {
    dst[n] = '\0';
  }
  return too_long ? -2 : 0;
}

/* Consumes a number / true / false / null. If num_out is non-NULL and the
 * value is a plain non-negative integer, stores it; otherwise stores -1. */
static int
sp_parse_scalar(sp_cur *c, long *num_out) {
  const char *s = c->p;
  if (num_out) {
    *num_out = -1;
  }
  if (c->p >= c->end) {
    return -1;
  }
  if (*c->p == '-' || (*c->p >= '0' && *c->p <= '9')) {
    int plain = (*c->p != '-');
    long v = 0;
    while (c->p < c->end &&
           ((*c->p >= '0' && *c->p <= '9') || *c->p == '-' || *c->p == '+' ||
            *c->p == '.' || *c->p == 'e' || *c->p == 'E')) {
      if (*c->p >= '0' && *c->p <= '9') {
        if (v < 100000000L) {
          v = v * 10 + (*c->p - '0');
        }
      } else {
        plain = 0;
      }
      c->p++;
    }
    if (num_out && plain) {
      *num_out = v;
    }
    return 0;
  }
  static const char *const lits[] = { "true", "false", "null" };
  for (size_t i = 0; i < sizeof lits / sizeof lits[0]; i++) {
    size_t l = strlen(lits[i]);
    if ((size_t)(c->end - s) >= l && memcmp(s, lits[i], l) == 0) {
      c->p += l;
      return 0;
    }
  }
  return -1;
}

/* Printable ASCII without space, quote, or backslash: what may be embedded
 * in a JS string literal as-is. */
static int
sp_embeddable(const char *s) {
  for (; *s; s++) {
    unsigned char ch = (unsigned char)*s;
    if (ch <= 0x20 || ch >= 0x7f || ch == '"' || ch == '\\') {
      return 0;
    }
  }
  return 1;
}

enum { F_MUT, F_STOREFRONT, F_USERID, F_CAPTURED, F_COUNT };

int
sp_load_seed(const char *path,
             char *mut_out, char *storefront_out,
             char *user_id_out, char *captured_at_out) {
  static const char *const names[F_COUNT] = {
    "mut", "storefront", "userId", "capturedAt"
  };
  static const size_t caps[F_COUNT] = {
    SP_MUT_MAX + 1, SP_STOREFRONT_MAX + 1, SP_USERID_MAX + 1,
    SP_CAPTURED_AT_MAX + 1
  };
  char *dsts[F_COUNT];
  int seen[F_COUNT] = { 0 };
  int seen_schema = 0;
  char *file = NULL;
  size_t file_len = 0;
  int rc = -1;
  int fd = -1;

  if (!path || !mut_out || !storefront_out || !user_id_out ||
      !captured_at_out) {
    sp_log("seed: bad arguments");
    return -1;
  }
  dsts[F_MUT] = mut_out;
  dsts[F_STOREFRONT] = storefront_out;
  dsts[F_USERID] = user_id_out;
  dsts[F_CAPTURED] = captured_at_out;
  for (int i = 0; i < F_COUNT; i++) {
    dsts[i][0] = '\0';
  }

  /* -- read the whole file (bounded) -- */
  file = malloc(SEED_FILE_MAX + 1);
  if (!file) {
    sp_log("seed: out of memory");
    return -1;
  }
  fd = open(path, O_RDONLY);
  if (fd < 0) {
    sp_log("seed: cannot open seed file (errno=%d)", errno);
    goto done;
  }
  for (;;) {
    ssize_t r = read(fd, file + file_len, SEED_FILE_MAX + 1 - file_len);
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      sp_log("seed: read failed (errno=%d)", errno);
      goto done;
    }
    if (r == 0) {
      break;
    }
    file_len += (size_t)r;
    if (file_len > SEED_FILE_MAX) {
      sp_log("seed: file larger than %d bytes", SEED_FILE_MAX);
      goto done;
    }
  }

  /* -- parse one flat object -- */
  sp_cur c = { file, file + file_len };
  sp_skip_ws(&c);
  if (c.p >= c.end || *c.p != '{') {
    sp_log("seed: malformed (no opening brace)");
    goto done;
  }
  c.p++;
  sp_skip_ws(&c);
  if (c.p < c.end && *c.p == '}') {
    c.p++;
  } else {
    for (;;) {
      char key[32];
      int field = -1;
      int is_schema = 0;

      sp_skip_ws(&c);
      if (sp_parse_string(&c, key, sizeof key) != 0) {
        sp_log("seed: malformed (bad key at byte %zu)", (size_t)(c.p - file));
        goto done;
      }
      sp_skip_ws(&c);
      if (c.p >= c.end || *c.p != ':') {
        sp_log("seed: malformed (missing ':' at byte %zu)",
               (size_t)(c.p - file));
        goto done;
      }
      c.p++;
      sp_skip_ws(&c);

      for (int i = 0; i < F_COUNT; i++) {
        if (strcmp(key, names[i]) == 0) {
          field = i;
        }
      }
      is_schema = (strcmp(key, "schema") == 0);

      if (field >= 0) {
        if (seen[field]) {
          sp_log("seed: duplicate field #%d", field);
          goto done;
        }
        seen[field] = 1;
        int r = sp_parse_string(&c, dsts[field], caps[field]);
        if (r == -2) {
          sp_log("seed: field #%d longer than %zu bytes", field,
                 caps[field] - 1);
          goto done;
        }
        if (r != 0) {
          sp_log("seed: malformed (field #%d is not a valid string)", field);
          goto done;
        }
      } else if (c.p < c.end && *c.p == '"') {
        if (sp_parse_string(&c, NULL, 0) != 0) {
          sp_log("seed: malformed (bad string value at byte %zu)",
                 (size_t)(c.p - file));
          goto done;
        }
        if (is_schema) {
          sp_log("seed: schema is not a number");
          goto done;
        }
      } else {
        long v = -1;
        if (sp_parse_scalar(&c, &v) != 0) {
          sp_log("seed: malformed (unsupported value at byte %zu)",
                 (size_t)(c.p - file));
          goto done;
        }
        if (is_schema) {
          if (seen_schema || v != 1) {
            sp_log("seed: unsupported schema (%ld)", v);
            goto done;
          }
          seen_schema = 1;
        }
      }

      sp_skip_ws(&c);
      if (c.p < c.end && *c.p == ',') {
        c.p++;
        continue;
      }
      if (c.p < c.end && *c.p == '}') {
        c.p++;
        break;
      }
      sp_log("seed: malformed (expected ',' or '}' at byte %zu)",
             (size_t)(c.p - file));
      goto done;
    }
  }
  sp_skip_ws(&c);
  if (c.p != c.end) {
    sp_log("seed: malformed (trailing data after the object)");
    goto done;
  }

  /* -- field rules -- */
  if (!seen[F_MUT] || mut_out[0] == '\0') {
    sp_log("seed: required token field is missing or empty");
    goto done;
  }
  if (strchr(mut_out, '"') || strchr(mut_out, '\\')) {
    sp_log("seed: token contains a quote or backslash");
    goto done;
  }
  if (!sp_embeddable(mut_out)) {
    sp_log("seed: token contains a non-printable or space character");
    goto done;
  }
  if (!sp_embeddable(storefront_out) || !sp_embeddable(user_id_out)) {
    sp_log("seed: storefront or user id contains a disallowed character");
    goto done;
  }
  for (const char *s = captured_at_out; *s; s++) {
    unsigned char ch = (unsigned char)*s;
    if (ch < 0x20 || ch >= 0x7f || ch == '"' || ch == '\\') {
      sp_log("seed: capture time contains a disallowed character");
      goto done;
    }
  }
  if (storefront_out[0] == '\0') {
    strcpy(storefront_out, DEFAULT_STOREFRONT);
  }
  if (user_id_out[0] == '\0') {
    strcpy(user_id_out, DEFAULT_USER_ID);
  }

  sp_log("seed: loaded (file=%zu bytes, token_len=%zu, storefront_len=%zu, "
         "user_id_len=%zu, captured_at_len=%zu)",
         file_len, strlen(mut_out), strlen(storefront_out),
         strlen(user_id_out), strlen(captured_at_out));
  rc = 0;

done:
  if (fd >= 0) {
    close(fd);
  }
  if (rc != 0) {
    sp_wipe(mut_out, SP_MUT_MAX + 1);
    storefront_out[0] = '\0';
    user_id_out[0] = '\0';
    captured_at_out[0] = '\0';
  }
  sp_wipe_free((uint8_t *)file, SEED_FILE_MAX + 1);
  return rc;
}
