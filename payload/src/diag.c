/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ps5apple - diagnostic report builder + fail-closed self-check.
 *
 * See diag.h for the privacy invariant. The report is built from a struct of
 * numbers/enums/our-own-hashes (diag_facts_t), then re-scanned by a self-check
 * that refuses (writes a stub) if anything secret could have slipped in. The
 * token is never used to BUILD the report; it is read only by the self-check,
 * to prove its own absence, into a buffer wiped before return.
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

#include "diag.h"
#include "seed_patch.h"
#include "sha256.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* ---- wipe (not elided) ------------------------------------------------- */
static void
d_wipe(void *p, size_t n) {
  volatile uint8_t *v = (volatile uint8_t *)p;
  while (n--) {
    *v++ = 0;
  }
}

/* ---- bounded append ---------------------------------------------------- */
/* All return 0 on success, -1 if it would overflow `cap` (leaving *n intact
 * enough that the caller aborts the build). */
static int
d_raw(char *b, size_t cap, size_t *n, const char *s, size_t l) {
  if (*n > cap || l > cap - *n) {
    return -1;
  }
  memcpy(b + *n, s, l);
  *n += l;
  return 0;
}

static int
d_puts(char *b, size_t cap, size_t *n, const char *s) {
  return d_raw(b, cap, n, s, strlen(s));
}

/* Append a sanitized string value: only [A-Za-z0-9 ._:+,-] survive, others
 * become '?', capped at `maxlen`. Used for enum/version/fstype fields so an
 * unexpected value can neither break the grammar nor smuggle bytes. */
static int
d_safe(char *b, size_t cap, size_t *n, const char *s, size_t maxlen) {
  if (!s) {
    return d_puts(b, cap, n, "none");
  }
  size_t emitted = 0;
  for (size_t i = 0; s[i] && emitted < maxlen; i++) {
    unsigned char c = (unsigned char)s[i];
    char o;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') ||
        c == ' ' || c == '.' || c == '_' || c == ':' || c == '+' ||
        c == ',' || c == '-') {
      o = (char)c;
    } else {
      o = '?';
    }
    if (*n >= cap) {
      return -1;
    }
    b[(*n)++] = o;
    emitted++;
  }
  return 0;
}

/* A key=value line with a sanitized string value. */
static int
d_kv_str(char *b, size_t cap, size_t *n, const char *key, const char *val) {
  if (d_puts(b, cap, n, key) || d_puts(b, cap, n, "=") ||
      d_safe(b, cap, n, val, 64) || d_puts(b, cap, n, "\n")) {
    return -1;
  }
  return 0;
}

static int
d_kv_ll(char *b, size_t cap, size_t *n, const char *key, long long v) {
  char line[64];
  int l = snprintf(line, sizeof line, "%s=%lld\n", key, v);
  if (l <= 0 || (size_t)l >= sizeof line) {
    return -1;
  }
  return d_raw(b, cap, n, line, (size_t)l);
}

static int
d_kv_zu(char *b, size_t cap, size_t *n, const char *key, size_t v) {
  char line[64];
  int l = snprintf(line, sizeof line, "%s=%zu\n", key, v);
  if (l <= 0 || (size_t)l >= sizeof line) {
    return -1;
  }
  return d_raw(b, cap, n, line, (size_t)l);
}

/* octal value (for file modes); emits -1 as decimal when unknown */
static int
d_kv_oct(char *b, size_t cap, size_t *n, const char *key, int v) {
  char line[64];
  int l = (v >= 0) ? snprintf(line, sizeof line, "%s=%o\n", key, (unsigned)v)
                   : snprintf(line, sizeof line, "%s=-1\n", key);
  if (l <= 0 || (size_t)l >= sizeof line) {
    return -1;
  }
  return d_raw(b, cap, n, line, (size_t)l);
}

/* A 64-hex sha value, validated: emits the hash only if it is exactly 64 lower
 * or upper hex digits, else "invalid". Guarantees no non-hex rides in on this
 * field. */
static int
is_hex_str(const char *s, size_t want) {
  if (!s) {
    return 0;
  }
  size_t i = 0;
  for (; s[i]; i++) {
    char c = s[i];
    int ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
             (c >= 'A' && c <= 'F');
    if (!ok) {
      return 0;
    }
  }
  return i == want;
}

static int
d_kv_sha(char *b, size_t cap, size_t *n, const char *key, const char *hex) {
  if (d_puts(b, cap, n, key) || d_puts(b, cap, n, "=")) {
    return -1;
  }
  if (is_hex_str(hex, 64)) {
    if (d_raw(b, cap, n, hex, 64)) {
      return -1;
    }
  } else if (d_puts(b, cap, n, (hex && hex[0]) ? "invalid" : "none")) {
    return -1;
  }
  return d_puts(b, cap, n, "\n");
}

static const char *
bucket_name(int b) {
  switch (b) {
  case 0:  return "none";
  case 1:  return "1-127";
  case 2:  return "128-255";
  case 3:  return "256-511";
  case 4:  return "512+";
  default: return "unknown";
  }
}

/* ---- self-check -------------------------------------------------------- */

static int
is_b64c(unsigned char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') ||
         c == '+' || c == '/' || c == '=' || c == '_' || c == '-';
}

static int
is_hexc(unsigned char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

/* case-insensitive equality of a length-n run to a NUL-terminated known hash */
static int
run_is_known_hash(const char *run, size_t rlen, const char *known) {
  if (!known || strlen(known) != rlen) {
    return 0;
  }
  for (size_t i = 0; i < rlen; i++) {
    char a = run[i], k = known[i];
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    if (k >= 'A' && k <= 'Z') k = (char)(k - 'A' + 'a');
    if (a != k) {
      return 0;
    }
  }
  return 1;
}

/* IPv4 dotted-quad present anywhere? (d{1,3}.d{1,3}.d{1,3}.d{1,3}) */
static int
has_ipv4(const char *b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    size_t p = i, groups = 0;
    while (groups < 4) {
      size_t d = 0;
      while (p < n && b[p] >= '0' && b[p] <= '9' && d < 3) { p++; d++; }
      if (d == 0) {
        break;
      }
      groups++;
      if (groups == 4) {
        return 1;
      }
      if (p < n && b[p] == '.') {
        p++;
      } else {
        break;
      }
    }
  }
  return 0;
}

/* Scan the finished report. Returns 0 if clean, or the failing rule number
 * (1,2,3,4,6,7). `known1/2/3` are our-own hashes that long opaque runs are
 * allowed to be. secret_seed_path (optional) is read here, and only here, to
 * prove the token and its derivatives are absent; the copy is wiped. */
static int
diag_selfcheck(const char *b, size_t n, const char *secret_seed_path,
               const char *known1, const char *known2, const char *known3) {
  /* R7: charset + size */
  if (n > DIAG_MAX) {
    return 7;
  }
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)b[i];
    if (c != '\n' && (c < 0x20 || c > 0x7e)) {
      return 7;
    }
  }

  /* R1: every non-empty line is "[section]" or "key=value" with a lowercase
   * key charset. */
  {
    size_t i = 0;
    while (i < n) {
      size_t s = i;
      while (i < n && b[i] != '\n') {
        i++;
      }
      size_t len = i - s;
      if (i < n) {
        i++; /* skip '\n' */
      }
      if (len == 0) {
        continue;
      }
      if (b[s] == '[') {
        if (b[s + len - 1] != ']') {
          return 1;
        }
        for (size_t k = s + 1; k < s + len - 1; k++) {
          char c = b[k];
          if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                c == '_' || c == '.')) {
            return 1;
          }
        }
      } else {
        size_t eq = s;
        while (eq < s + len && b[eq] != '=') {
          eq++;
        }
        if (eq == s || eq == s + len) {
          return 1; /* no key, or no '=' */
        }
        for (size_t k = s; k < eq; k++) {
          char c = b[k];
          if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                c == '_' || c == '.')) {
            return 1;
          }
        }
      }
    }
  }

  /* R2+R4: within each "key=value" line, the VALUE must not contain a maximal
   * base64-class run of length >= 32 unless it is one of our own known hashes.
   * Section headers and keys are ours (R1-constrained), so only value regions
   * are scanned -- otherwise "key=<hash>" would read as one mixed run. Scanning
   * from the first '=' keeps any '=' padding inside a leaked token's run, so a
   * token cannot evade the check by containing '='. */
  {
    size_t i = 0;
    while (i < n) {
      size_t s = i;
      while (i < n && b[i] != '\n') {
        i++;
      }
      size_t line_end = i;      /* exclusive */
      if (i < n) {
        i++;                    /* consume newline */
      }
      if (line_end == s || b[s] == '[') {
        continue;               /* blank or section header */
      }
      size_t eq = s;
      while (eq < line_end && b[eq] != '=') {
        eq++;
      }
      if (eq >= line_end) {
        continue;               /* no value (R1 already rejects this shape) */
      }
      size_t v = eq + 1;
      while (v < line_end) {
        if (!is_b64c((unsigned char)b[v])) {
          v++;
          continue;
        }
        size_t rs = v;
        while (v < line_end && is_b64c((unsigned char)b[v])) {
          v++;
        }
        size_t rlen = v - rs;
        if (rlen >= 32) {
          int all_hex = 1;
          for (size_t k = rs; k < rs + rlen; k++) {
            if (!is_hexc((unsigned char)b[k])) { all_hex = 0; break; }
          }
          int ok = all_hex &&
                   (run_is_known_hash(b + rs, rlen, known1) ||
                    run_is_known_hash(b + rs, rlen, known2) ||
                    run_is_known_hash(b + rs, rlen, known3));
          if (!ok) {
            return all_hex ? 2 : 4;
          }
        }
      }
    }
  }

  /* R6: identity markers. */
  if (memchr(b, '@', n) != NULL) {
    return 6;
  }
  {
    static const char *bad[] = { "/user/", "/mnt/sandbox", "media-user-token" };
    for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
      size_t bl = strlen(bad[k]);
      if (bl <= n) {
        for (size_t i = 0; i + bl <= n; i++) {
          if (memcmp(b + i, bad[k], bl) == 0) {
            return 6;
          }
        }
      }
    }
  }
  if (has_ipv4(b, n)) {
    return 6;
  }

  /* R3: the token and its derivatives must be absent. Read the seed only here;
   * wipe every copy. */
  if (secret_seed_path) {
    char mut[SP_MUT_MAX + 1];
    char sf[SP_STOREFRONT_MAX + 1];
    char uid[SP_USERID_MAX + 1];
    char ca[SP_CAPTURED_AT_MAX + 1];
    int rc = sp_load_seed(secret_seed_path, mut, sf, uid, ca);
    int rule = 0;
    if (rc == 0 && mut[0]) {
      size_t ml = strlen(mut);
      /* raw token, whole */
      if (ml >= 8 && ml <= n) {
        for (size_t i = 0; i + ml <= n; i++) {
          if (memcmp(b + i, mut, ml) == 0) { rule = 3; break; }
        }
      }
      /* raw token, any 16-char window (catches a partial/truncated token) */
      if (!rule && ml >= 16 && n >= 16) {
        for (size_t w = 0; !rule && w + 16 <= ml; w++) {
          for (size_t i = 0; i + 16 <= n; i++) {
            if (memcmp(b + i, mut + w, 16) == 0) { rule = 3; break; }
          }
        }
      }
      if (!rule) {
        /* sha256(mut) full + first-16 marker key */
        amp_sha256_ctx c;
        uint8_t dig[32];
        char hx[65];
        amp_sha256_init(&c);
        amp_sha256_update(&c, mut, strlen(mut));
        amp_sha256_final(&c, dig);
        for (int i = 0; i < 32; i++) {
          static const char H[] = "0123456789abcdef";
          hx[i * 2] = H[dig[i] >> 4];
          hx[i * 2 + 1] = H[dig[i] & 15];
        }
        hx[64] = '\0';
        /* full 64-hex */
        for (size_t i = 0; i + 64 <= n; i++) {
          if (memcmp(b + i, hx, 64) == 0) { rule = 3; break; }
        }
        /* first-16 marker (the autorestart.done key) */
        if (!rule) {
          for (size_t i = 0; i + 16 <= n; i++) {
            if (memcmp(b + i, hx, 16) == 0) { rule = 3; break; }
          }
        }
        d_wipe(&c, sizeof c);
        d_wipe(dig, sizeof dig);
        d_wipe(hx, sizeof hx);
      }
      if (!rule) {
        /* account UUID = sp_make_uuid(mut) */
        char uuid[37];
        if (sp_make_uuid(mut, uuid) == 0) {
          size_t ul = strlen(uuid);
          if (ul && ul <= n) {
            for (size_t i = 0; i + ul <= n; i++) {
              if (memcmp(b + i, uuid, ul) == 0) { rule = 3; break; }
            }
          }
        }
        d_wipe(uuid, sizeof uuid);
      }
    }
    d_wipe(mut, sizeof mut);
    d_wipe(sf, sizeof sf);
    d_wipe(uid, sizeof uid);
    d_wipe(ca, sizeof ca);
    if (rule) {
      return rule;
    }
  }

  return 0;
}

/* ---- build ------------------------------------------------------------- */

static int
build_body(const diag_facts_t *f, char *b, size_t cap, size_t *np) {
  size_t n = 0;
  char utc[32] = "unknown";
  time_t now = time(NULL);
  struct tm tmv;

#if defined(_WIN32)
  if (gmtime_s(&tmv, &now) == 0) {
    strftime(utc, sizeof utc, "%Y-%m-%dT%H:%M:%SZ", &tmv);
  }
#else
  if (gmtime_r(&now, &tmv)) {
    strftime(utc, sizeof utc, "%Y-%m-%dT%H:%M:%SZ", &tmv);
  }
#endif

  if (d_puts(b, cap, &n, "[bundle]\n") ||
      d_puts(b, cap, &n, "schema=1\n") ||
      d_kv_str(b, cap, &n, "generated_utc", utc) ||
      d_kv_str(b, cap, &n, "reason", f->reason ? f->reason : "unknown") ||
      d_kv_str(b, cap, &n, "failure_code",
               f->failure_code ? f->failure_code : "none")) {
    return -1;
  }

  if (d_puts(b, cap, &n, "[payload]\n") ||
      d_kv_str(b, cap, &n, "version",
               f->payload_version ? f->payload_version : "unknown") ||
      d_kv_str(b, cap, &n, "title_id", f->title_id ? f->title_id : "unknown") ||
      d_kv_sha(b, cap, &n, "expected_launcher_sha256",
               f->expected_launcher_sha256) ||
      d_kv_ll(b, cap, &n, "expected_launcher_size", f->expected_launcher_size) ||
      d_kv_ll(b, cap, &n, "expected_metrics_size", f->expected_metrics_size)) {
    return -1;
  }

  if (d_puts(b, cap, &n, "[console]\n") ||
      d_kv_str(b, cap, &n, "fw", f->fw ? f->fw : "unknown") ||
      d_kv_str(b, cap, &n, "app_version",
               f->app_version ? f->app_version : "unknown")) {
    return -1;
  }

  if (d_puts(b, cap, &n, "[file.launcher]\n") ||
      d_kv_ll(b, cap, &n, "present", f->launcher_present) ||
      d_kv_str(b, cap, &n, "fingerprint_src",
               f->launcher_src ? f->launcher_src : "na") ||
      d_kv_sha(b, cap, &n, "sha256", f->launcher_sha) ||
      d_kv_ll(b, cap, &n, "size", f->launcher_size) ||
      d_kv_ll(b, cap, &n, "size_delta",
              f->launcher_size >= 0 && f->expected_launcher_size >= 0
                  ? f->launcher_size - f->expected_launcher_size
                  : 0) ||
      d_kv_str(b, cap, &n, "flip_state",
               f->launcher_flip_byte < 0      ? "na"
               : f->launcher_flip_byte == 0x30 ? "patched"
               : f->launcher_flip_byte == 0x31 ? "unpatched"
                                               : "other") ||
      d_kv_ll(b, cap, &n, "diag_marker_count", f->launcher_diag_marker)) {
    return -1;
  }

  if (d_puts(b, cap, &n, "[file.metrics]\n") ||
      d_kv_ll(b, cap, &n, "present", f->metrics_present) ||
      d_kv_sha(b, cap, &n, "sha256", f->metrics_sha) ||
      d_kv_ll(b, cap, &n, "size", f->metrics_size)) {
    return -1;
  }

  if (f->have_probe) {
    const sp_probe_t *p = &f->probe;
    if (d_puts(b, cap, &n, "[anchor.flip]\n") ||
        d_kv_zu(b, cap, &n, "count", p->flip_count) ||
        d_kv_zu(b, cap, &n, "first_offset", p->flip_off) ||
        d_puts(b, cap, &n, "[anchor.flip_patched]\n") ||
        d_kv_zu(b, cap, &n, "count", p->flip_patched_count) ||
        d_puts(b, cap, &n, "[anchor.seed]\n") ||
        d_kv_zu(b, cap, &n, "count", p->seed_anchor_count) ||
        d_kv_zu(b, cap, &n, "first_offset", p->seed_anchor_off) ||
        d_puts(b, cap, &n, "[anchor.issub]\n") ||
        d_kv_zu(b, cap, &n, "count", p->issub_count) ||
        d_kv_zu(b, cap, &n, "first_offset", p->issub_off) ||
        d_puts(b, cap, &n, "[anchor.issub_patched]\n") ||
        d_kv_zu(b, cap, &n, "count", p->issub_patched_count) ||
        d_puts(b, cap, &n, "[anchor.metrics]\n") ||
        d_kv_zu(b, cap, &n, "count", p->metrics_count) ||
        d_kv_zu(b, cap, &n, "first_offset", p->metrics_off) ||
        d_puts(b, cap, &n, "[anchor.metrics_patched]\n") ||
        d_kv_zu(b, cap, &n, "count", p->metrics_patched_count)) {
      return -1;
    }
  }

  if (d_puts(b, cap, &n, "[seed]\n") ||
      d_kv_ll(b, cap, &n, "present", f->seed_present) ||
      d_kv_ll(b, cap, &n, "parse_ok", f->seed_parse_ok) ||
      d_kv_oct(b, cap, &n, "mode_octal", f->seed_mode) ||
      d_kv_str(b, cap, &n, "token_len_bucket", bucket_name(f->seed_len_bucket)) ||
      d_kv_ll(b, cap, &n, "default_storefront", f->seed_default_storefront) ||
      d_kv_ll(b, cap, &n, "default_userid", f->seed_default_userid) ||
      d_kv_ll(b, cap, &n, "expired", f->seed_expired)) {
    return -1;
  }

  if (d_puts(b, cap, &n, "[mount]\n") ||
      d_kv_ll(b, cap, &n, "overlay_staged", f->overlay_staged) ||
      d_kv_str(b, cap, &n, "app0_fstype",
               f->app0_fstype ? f->app0_fstype : "unknown") ||
      d_kv_ll(b, cap, &n, "app0_is_ours", f->app0_is_ours) ||
      d_kv_ll(b, cap, &n, "stacked", f->stacked)) {
    return -1;
  }

  *np = n;
  return 0;
}

int
diag_build(const diag_facts_t *f, const char *secret_seed_path,
           char *out, size_t cap) {
  char body[DIAG_MAX];
  size_t n = 0;
  int rule;

  if (!f || !out || cap < 128) {
    return -1;
  }

  if (build_body(f, body, sizeof body, &n) != 0) {
    /* overflow while formatting: refuse, stub out */
    goto fail;
  }

  /* footer before self-check so the check sees the whole file */
  {
    char foot[64];
    int l = snprintf(foot, sizeof foot, "[end]\nbytes=%zu\n", n + 0);
    if (l > 0 && (size_t)l < sizeof foot &&
        n + (size_t)l < sizeof body) {
      memcpy(body + n, foot, (size_t)l);
      n += (size_t)l;
    }
  }

  /* R5 (facts-level backstop): a launcher hash together with evidence the file
   * was PATCHED BY US means a token-bearing patched file was fingerprinted --
   * its SHA / size / offsets are token-derived. write_diag_report must never
   * fingerprint a patched file; if it ever does, refuse here.
   *
   * "Patched by us" = our find-form anchor is GONE (count 0) while the patched
   * form is present. The stock 01.000.035 bundle naturally contains one
   * supportsFirstPartyAuth(){return!0}, so flip_patched_count>0 ALONE is not
   * evidence of patching (it is 1 even on an unpatched stock file); only the
   * find-form going to 0 is. Same for isSubscribed. The diag marker, if ever
   * injected, is unambiguous on its own. */
  int r5_flip  = (f->probe.flip_count == 0 && f->probe.flip_patched_count > 0);
  int r5_issub = (f->probe.issub_count == 0 && f->probe.issub_patched_count > 0);
  if (f->launcher_sha[0] && f->have_probe &&
      (r5_flip || r5_issub || f->probe.diag_marker_count)) {
    rule = 5;
    d_wipe(body, sizeof body);
    goto fail_rule;
  }

  rule = diag_selfcheck(body, n, secret_seed_path,
                        f->launcher_sha[0] ? f->launcher_sha : NULL,
                        f->metrics_sha[0] ? f->metrics_sha : NULL,
                        f->expected_launcher_sha256);
  if (rule != 0) {
    d_wipe(body, sizeof body);
    goto fail_rule;
  }

  if (n >= cap) {
    goto fail;
  }
  memcpy(out, body, n);
  out[n] = '\0';
  d_wipe(body, sizeof body);
  return (int)n;

fail:
  rule = 9; /* build/overflow */
fail_rule: {
    char stub[160];
    int l = snprintf(stub, sizeof stub,
        "[bundle]\nschema=1\nreason=%s\nselfcheck=fail rule=R%d\n[end]\n",
        (f->reason && f->reason[0]) ? "redacted" : "redacted", rule);
    if (l <= 0 || (size_t)l >= cap) {
      if (cap > 0) {
        out[0] = '\0';
      }
      return -rule;
    }
    memcpy(out, stub, (size_t)l);
    out[l] = '\0';
    return -rule;
  }
}
