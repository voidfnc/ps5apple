/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ps5apple - token setup HTTP server (runs as a thread of the watcher)
 *
 * Phone-first: binds 0.0.0.0:<port> so the owner can open the setup page from
 * a phone on the same network, sign in to music.apple.com there, and submit
 * the session token to the console with a plain HTML form POST (top-level
 * navigation: no fetch, no CORS, no mixed-content block). A 6-char nonce,
 * generated at startup and shown in a toast by the watcher, must accompany
 * every state-changing request.
 *
 * This layer only parses, validates and dispatches. The watcher's on_seed
 * callback owns seed.json and the toast. The token is never logged and never
 * served back; request buffers that held it are wiped before reuse.
 *
 * Test plan (ELF loaded; IP = console address, CODE = code from the toast):
 *  1. curl -i http://IP:19210/         -> 200 HTML, no "{{" left, bookmarklet has IP:19210 + CODE
 *  2. curl -i http://IP:19210/status   -> 200 {"seeded":false,"expiresAt":"","nonce_required":true}
 *  3. curl -i -d "nonce=CODE&mut=$(printf 'A%.0s' $(seq 40))" http://IP:19210/seed -> 303 Location: /success
 *  4. curl -i http://IP:19210/success  -> 200 HTML; /status now seeded:true with expiresAt
 *  5. same POST with nonce=XXXXXX, with mut=bad%22x..., or with a 31-char mut -> 400 HTML each
 *  5b. same good POST with 'Accept: application/json' -> 200 {"ok":true} (no
 *      redirect); a bad code/token with that header -> 400 {"ok":false,"error":...}
 *      (this is the iOS Shortcut path: it POSTs nonce+mut and reads the JSON)
 *  6. curl -i -X DELETE http://IP:19210/seed -> 403; with ?nonce=CODE -> 200 {"ok":true}, seed.json gone
 *  7. curl -i -X OPTIONS http://IP:19210/seed -> 204 + Access-Control-Allow-*; GET /nope -> 404
 *  8. curl -i -H 'Host: evil.example' http://IP:19210/ -> 400; a POST with a 5 KB body -> 413
 *  9. capture.log: one line per request (method path -> code nonce:ok|bad|-), never any token text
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
 *   - ps5-payload-dev SDK (github.com/ps5-payload-dev): toolchain and the
 *     FreeBSD socket headers.
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>

#include <arpa/inet.h>
#include <netinet/in.h>

#include "http_server.h"

/* ---- configuration ---------------------------------------------------- */

#define REQ_MAX         8192    /* whole request: headers + body */
#define BODY_MAX        4096    /* request body (Content-Length) */
#define MUT_MIN         32
#define MUT_MAX         3000
#define MUT_SLACK       64      /* pasted whitespace trimmed before the check */
#define STOREFRONT_MAX  32
#define USERID_MAX      64
#define NONCE_LEN       6
#define HOST_MAX        48      /* "255.255.255.255:65535" fits with room */
#define IO_TIMEOUT_SEC  5       /* per-socket recv/send timeout */
#define LOG_MAX_BYTES   (256 * 1024)  /* capture.log is truncated past this */
#define THREAD_STACK    (256 * 1024)
#define ACCEPT_FAIL_MAX 20      /* consecutive failures before a re-listen */

#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif

/* unambiguous alphabet: no I, L, O, 0, 1 (31 symbols) */
static const char NONCE_ALPHABET[] = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
#define NONCE_ALPHABET_LEN (sizeof(NONCE_ALPHABET) - 1)

/* embedded pages (setup_html.c, success_html.c) */
extern const char   g_setup_html[];
extern const size_t g_setup_html_size;
extern const char   g_success_html[];
extern const size_t g_success_html_size;
extern const char   g_qrcode_js[];      /* embedded QR library (qrcode_js.c) */
extern const size_t g_qrcode_js_size;
extern const char   g_wizard_html[];     /* on-TV setup wizard (wizard_html.c) */
extern const size_t g_wizard_html_size;
extern const char   g_diag_html[];        /* diagnostics page (diag_html.c) */
extern const size_t g_diag_html_size;

/* ---- state (written once in http_server_start, then read-only) -------- */

typedef void (*seed_cb_t)(const char *mut, const char *storefront,
                          const char *user_id);

static int       g_started   = 0;
static int       g_port      = 0;
static int       g_listen_fd = -1;
static seed_cb_t g_on_seed   = NULL;
static char      g_nonce[NONCE_LEN + 1];
static char      g_seed_path[320];
static char      g_log_path[320];
static char      g_diag_path[320];   /* <data_dir>/diag/latest.txt (watcher-written) */

/* ---- small helpers ---------------------------------------------------- */

/* wipe that the optimizer may not drop */
static void
wipe(void *p, size_t n) {
  volatile unsigned char *v = (volatile unsigned char *)p;
  while (n--) {
    *v++ = 0;
  }
}

static void cap_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* capture.log: request metadata only. NEVER pass token text to this. */
static void
cap_log(const char *fmt, ...) {
  char line[512];
  char out[640];
  char stamp[48];
  time_t now = time(NULL);
  struct tm tmv;
  struct stat st;
  va_list ap;

  if (!g_log_path[0]) {
    return;
  }
  if (!localtime_r(&now, &tmv) ||
      strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", &tmv) == 0) {
    snprintf(stamp, sizeof stamp, "(no-time)");
  }
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);

  int n = snprintf(out, sizeof out, "[%s] %s\n", stamp, line);
  if (n <= 0) {
    return;
  }
  if ((size_t)n >= sizeof out) {
    n = (int)sizeof out - 1;
  }
  int fd = open(g_log_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
  if (fd < 0) {
    return;
  }
  /* the port is LAN-reachable: do not let request spam fill the disk */
  if (fstat(fd, &st) == 0 && st.st_size > LOG_MAX_BYTES) {
    if (ftruncate(fd, 0) != 0) {
      /* keep appending; nothing better to do */
    }
  }
  ssize_t w = write(fd, out, (size_t)n);
  (void)w;
  close(fd);
}

static int
send_all(int fd, const void *buf, size_t n) {
  const char *p = (const char *)buf;
  while (n > 0) {
    ssize_t w = send(fd, p, n, SEND_FLAGS);
    if (w < 0 && errno == EINTR) {
      continue;
    }
    if (w <= 0) {
      return -1;
    }
    p += w;
    n -= (size_t)w;
  }
  return 0;
}

static int
hex_val(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/* URL-decode src[0..src_len) into dst (cap includes the NUL). Returns the
 * decoded length, or -1 on malformed input, an embedded NUL, or overflow
 * (dst is wiped on failure). */
static int
urldecode(const char *src, size_t src_len, char *dst, size_t dst_cap) {
  size_t di = 0;
  for (size_t si = 0; si < src_len; si++) {
    int c = (unsigned char)src[si];
    if (di + 1 >= dst_cap) {
      goto bad;
    }
    if (c == '+') {
      c = ' ';
    } else if (c == '%') {
      if (si + 2 >= src_len) {
        goto bad;
      }
      int h = hex_val((unsigned char)src[si + 1]);
      int l = hex_val((unsigned char)src[si + 2]);
      if (h < 0 || l < 0) {
        goto bad;
      }
      c = (h << 4) | l;
      si += 2;
    }
    if (c == 0) {
      goto bad;
    }
    dst[di++] = (char)c;
  }
  dst[di] = '\0';
  return (int)di;
bad:
  wipe(dst, dst_cap);
  return -1;
}

/* strip leading/trailing blanks and line breaks in place; returns new length */
static size_t
trim(char *s) {
  size_t n = strlen(s);
  size_t a = 0;
  while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                   s[n - 1] == '\r' || s[n - 1] == '\n')) {
    n--;
  }
  while (a < n && (s[a] == ' ' || s[a] == '\t' ||
                   s[a] == '\r' || s[a] == '\n')) {
    a++;
  }
  if (a > 0) {
    memmove(s, s + a, n - a);
  }
  s[n - a] = '\0';
  return n - a;
}

/* ---- validation ------------------------------------------------------- */

/* STRICT: length 32..3000, charset [A-Za-z0-9+/=._-]. No quotes, backslashes,
 * whitespace or control bytes can pass: the watcher splices this value into a
 * JS string literal and a JSON document. */
static int
mut_valid(const char *s, size_t n) {
  if (n < MUT_MIN || n > MUT_MAX) {
    return 0;
  }
  for (size_t i = 0; i < n; i++) {
    int c = (unsigned char)s[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9')) {
      continue;
    }
    if (c == '+' || c == '/' || c == '=' || c == '.' || c == '_' ||
        c == '-') {
      continue;
    }
    return 0;
  }
  return 1;
}

/* digits '-' digits ',' digits, each run non-empty, max 32 chars */
static int
storefront_valid(const char *s, size_t n) {
  size_t i = 0, run;
  if (n == 0 || n > STOREFRONT_MAX) {
    return 0;
  }
  for (run = 0; i < n && s[i] >= '0' && s[i] <= '9'; i++) run++;
  if (run == 0 || i >= n || s[i++] != '-') {
    return 0;
  }
  for (run = 0; i < n && s[i] >= '0' && s[i] <= '9'; i++) run++;
  if (run == 0 || i >= n || s[i++] != ',') {
    return 0;
  }
  for (run = 0; i < n && s[i] >= '0' && s[i] <= '9'; i++) run++;
  return run > 0 && i == n;
}

/* [A-Za-z0-9_-]+, max 64 chars */
static int
userid_valid(const char *s, size_t n) {
  if (n == 0 || n > USERID_MAX) {
    return 0;
  }
  for (size_t i = 0; i < n; i++) {
    int c = (unsigned char)s[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_' || c == '-') {
      continue;
    }
    return 0;
  }
  return 1;
}

/* constant-time, case-insensitive compare of a candidate against the nonce */
static int
nonce_matches(const char *s, size_t n) {
  unsigned diff = 0;
  if (!g_nonce[0] || n != NONCE_LEN) {
    return 0;
  }
  for (size_t i = 0; i < NONCE_LEN; i++) {
    int c = (unsigned char)s[i];
    if (c >= 'a' && c <= 'z') {
      c -= 'a' - 'A';
    }
    diff |= (unsigned)(c ^ (unsigned char)g_nonce[i]);
  }
  return diff == 0;
}

/* Host: value we are willing to template into the page and to answer for.
 * Only an IPv4 literal or "localhost", with an optional numeric port. This
 * keeps markup out of the template AND defeats DNS rebinding (a rebound
 * attacker hostname would otherwise be same-origin with the setup page and
 * could read the nonce out of it). */
static int
host_valid(const char *s, size_t n) {
  const char *colon;
  size_t hn;
  if (n == 0 || n >= HOST_MAX) {
    return 0;
  }
  colon = memchr(s, ':', n);
  hn = colon ? (size_t)(colon - s) : n;
  if (colon) {
    size_t pn = n - hn - 1;
    if (pn == 0 || pn > 5) {
      return 0;
    }
    for (size_t i = 0; i < pn; i++) {
      if (colon[1 + i] < '0' || colon[1 + i] > '9') {
        return 0;
      }
    }
  }
  if (hn == 9 && strncasecmp(s, "localhost", 9) == 0) {
    return 1;
  }
  if (hn < 7 || hn > 15 || s[0] == '.' || s[hn - 1] == '.') {
    return 0;
  }
  int dots = 0;
  for (size_t i = 0; i < hn; i++) {
    if (s[i] == '.') {
      dots++;
    } else if (s[i] < '0' || s[i] > '9') {
      return 0;
    }
  }
  return dots == 3;
}

/* ---- nonce ------------------------------------------------------------ */

static uint64_t
splitmix64(uint64_t *s) {
  uint64_t z = (*s += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

/* take bytes into the nonce with rejection sampling (no modulo bias) */
static size_t
nonce_feed(const unsigned char *b, size_t n, size_t have) {
  const unsigned limit = 256 - (256 % NONCE_ALPHABET_LEN);
  for (size_t i = 0; i < n && have < NONCE_LEN; i++) {
    if (b[i] < limit) {
      g_nonce[have++] = NONCE_ALPHABET[b[i] % NONCE_ALPHABET_LEN];
    }
  }
  return have;
}

static void
nonce_generate(void) {
  unsigned char b[32];
  size_t have = 0;

  int fd = open("/dev/urandom", O_RDONLY);
  if (fd >= 0) {
    for (int tries = 0; have < NONCE_LEN && tries < 16; tries++) {
      ssize_t r = read(fd, b, sizeof b);
      if (r <= 0) {
        break;
      }
      have = nonce_feed(b, (size_t)r, have);
    }
    close(fd);
  }
#ifdef HTTP_SERVER_HAVE_ARC4RANDOM
  /* opt-in (-DHTTP_SERVER_HAVE_ARC4RANDOM): only if the SDK libc exports it */
  for (int tries = 0; have < NONCE_LEN && tries < 16; tries++) {
    arc4random_buf(b, sizeof b);
    have = nonce_feed(b, sizeof b, have);
  }
#endif
  if (have < NONCE_LEN) {
    /* last resort, NOT cryptographic: clock ^ pid ^ stack address */
    struct timespec ts = {0, 0};
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t s = (uint64_t)ts.tv_sec ^ ((uint64_t)ts.tv_nsec << 20) ^
                 ((uint64_t)getpid() << 44) ^ (uint64_t)(uintptr_t)&ts;
    while (have < NONCE_LEN) {
      uint64_t x = splitmix64(&s);
      memcpy(b, &x, sizeof x);
      have = nonce_feed(b, sizeof x, have);
    }
    cap_log("warning: /dev/urandom unavailable, nonce from weak fallback");
  }
  g_nonce[NONCE_LEN] = '\0';
  wipe(b, sizeof b);
}

/* ---- responses -------------------------------------------------------- */

static const char *
reason(int code) {
  switch (code) {
  case 200: return "OK";
  case 204: return "No Content";
  case 303: return "See Other";
  case 400: return "Bad Request";
  case 403: return "Forbidden";
  case 404: return "Not Found";
  case 413: return "Payload Too Large";
  default:  return "Error";
  }
}

/* cors: 1 adds Access-Control-Allow-Origin: *. Every response carries it
 * EXCEPT the templated setup page, whose body embeds the nonce: making that
 * body cross-origin readable would hand the CSRF code to any web page. */
static int
send_head(int fd, int code, const char *ctype, size_t clen, int cors,
          const char *extra) {
  char h[768];
  int n = snprintf(h, sizeof h,
      "HTTP/1.1 %d %s\r\n"
      "%s%s%s"
      "Content-Length: %zu\r\n"
      "%s"
      "Cache-Control: no-store\r\n"
      "X-Content-Type-Options: nosniff\r\n"
      "X-Frame-Options: DENY\r\n"
      "Referrer-Policy: no-referrer\r\n"
      "%s"
      "Connection: close\r\n"
      "\r\n",
      code, reason(code),
      ctype ? "Content-Type: " : "", ctype ? ctype : "", ctype ? "\r\n" : "",
      clen,
      cors ? "Access-Control-Allow-Origin: *\r\n" : "",
      extra ? extra : "");
  if (n <= 0 || (size_t)n >= sizeof h) {
    return -1;
  }
  return send_all(fd, h, (size_t)n);
}

static int
send_body(int fd, int code, const char *ctype, const char *body, size_t len) {
  if (send_head(fd, code, ctype, len, 1, NULL) == 0 && len > 0) {
    send_all(fd, body, len);
  }
  return code;
}

static int
send_json(int fd, int code, const char *json) {
  return send_body(fd, code, "application/json", json, strlen(json));
}

/* Small dark-theme HTML page for a failed form submit. title/detail are
 * static strings from this file only: nothing from the request is echoed. */
static int
send_page(int fd, int code, const char *title, const char *detail) {
  char page[1280];
  int n = snprintf(page, sizeof page,
      "<!doctype html>\n<html lang='en'><head><meta charset='utf-8'>"
      "<meta name='viewport' content='width=device-width, initial-scale=1'>"
      "<title>ps5apple - %s</title>"
      "<style>:root{color-scheme:dark}"
      "body{font:17px/1.5 system-ui,-apple-system,sans-serif;background:#111;"
      "color:#e6e6e6;max-width:32rem;margin:3rem auto;padding:0 1.25rem}"
      "h1{color:#ff9a9a;font-size:1.4rem}a{color:#9cc8ff}</style></head>"
      "<body><h1>%s</h1><p>%s</p><p><a href='/'>Back to setup</a></p>"
      "</body></html>\n",
      title, title, detail);
  if (n <= 0 || (size_t)n >= sizeof page) {
    return send_body(fd, code, "text/plain", "error\n", 6);
  }
  return send_body(fd, code, "text/html; charset=utf-8", page, (size_t)n);
}

/* A seed outcome, rendered for whichever client sent it: a JSON object for a
 * programmatic client (an iOS Shortcut sends Accept: application/json), or the
 * dark-theme HTML page for a browser form. err_key is a short stable token
 * ("nonce"/"token"/...) so a Shortcut can tell a bad code from a bad token;
 * title/detail are the human strings for the HTML page. Nothing from the
 * request is echoed in either form. */
static int
seed_fail(int fd, int want_json, int code, const char *err_key,
          const char *title, const char *detail) {
  if (want_json) {
    char j[96];
    int n = snprintf(j, sizeof j, "{\"ok\":false,\"error\":\"%s\"}\n", err_key);
    if (n <= 0 || (size_t)n >= sizeof j) {
      return send_json(fd, code, "{\"ok\":false}\n");
    }
    return send_json(fd, code, j);
  }
  return send_page(fd, code, title, detail);
}

/* Emit `template` with {{PS5_HOST}} -> host and {{NONCE}} -> nonce. One pass
 * over the template, no allocation; literal runs are written straight from
 * the template. fd < 0 only measures. Returns the body length, -1 on a write
 * error. */
static ssize_t
write_templated(int fd, const char *template, size_t template_size,
                const char *host, const char *nonce) {
  static const char PH_HOST[]  = "{{PS5_HOST}}";
  static const char PH_NONCE[] = "{{NONCE}}";
  const size_t host_len = strlen(host);
  const size_t nonce_len = strlen(nonce);
  size_t start = 0;   /* first byte not yet emitted */
  size_t i = 0;
  size_t total = 0;

  while (i < template_size) {
    const char *p = memchr(template + i, '{', template_size - i);
    const char *sub = NULL;
    size_t sub_len = 0, skip = 0;

    if (!p) {
      break;
    }
    i = (size_t)(p - template);
    if (template_size - i >= sizeof PH_HOST - 1 &&
        memcmp(p, PH_HOST, sizeof PH_HOST - 1) == 0) {
      sub = host; sub_len = host_len; skip = sizeof PH_HOST - 1;
    } else if (template_size - i >= sizeof PH_NONCE - 1 &&
               memcmp(p, PH_NONCE, sizeof PH_NONCE - 1) == 0) {
      sub = nonce; sub_len = nonce_len; skip = sizeof PH_NONCE - 1;
    } else {
      i++;
      continue;
    }
    if (fd >= 0 && (send_all(fd, template + start, i - start) != 0 ||
                    send_all(fd, sub, sub_len) != 0)) {
      return -1;
    }
    total += (i - start) + sub_len;
    i += skip;
    start = i;
  }
  if (fd >= 0 && send_all(fd, template + start, template_size - start) != 0) {
    return -1;
  }
  total += template_size - start;
  return (ssize_t)total;
}

/* ---- request parsing -------------------------------------------------- */

/* Value of header `name` (line-anchored, case-insensitive), trimmed; NULL if
 * absent. hdr_end points at the "\r\n\r\n" that ends the header block. */
static const char *
find_header(const char *req, const char *hdr_end, const char *name,
            size_t *vlen) {
  size_t nl = strlen(name);
  const char *line = strstr(req, "\r\n");   /* end of the request line */

  while (line && line < hdr_end) {
    line += 2;
    const char *eol = strstr(line, "\r\n");
    if (!eol || eol > hdr_end) {
      break;
    }
    if ((size_t)(eol - line) > nl && line[nl] == ':' &&
        strncasecmp(line, name, nl) == 0) {
      const char *v = line + nl + 1;
      while (v < eol && (*v == ' ' || *v == '\t')) v++;
      while (eol > v && (eol[-1] == ' ' || eol[-1] == '\t')) eol--;
      *vlen = (size_t)(eol - v);
      return v;
    }
    line = eol;
  }
  return NULL;
}

/* raw value of `key` in a key=value&key=value string; NULL if absent */
static const char *
find_param(const char *s, size_t len, const char *key, size_t *vlen) {
  size_t kl = strlen(key);
  const char *p = s;
  const char *end = s + len;

  while (p < end) {
    const char *amp = memchr(p, '&', (size_t)(end - p));
    if (!amp) {
      amp = end;
    }
    if ((size_t)(amp - p) > kl && p[kl] == '=' && memcmp(p, key, kl) == 0) {
      *vlen = (size_t)(amp - (p + kl + 1));
      return p + kl + 1;
    }
    p = amp + 1;
  }
  return NULL;
}

/* True if the request's Accept header lists application/json. An iOS Shortcut
 * (or any programmatic client) sets this to get a JSON result instead of the
 * browser HTML/redirect flow. Case-insensitive substring; vlen is small. */
static int
accepts_json(const char *req, const char *hdr_end) {
  static const char WANT[] = "application/json";
  size_t vlen = 0;
  const char *v = find_header(req, hdr_end, "Accept", &vlen);
  if (!v) {
    return 0;
  }
  for (size_t i = 0; i + (sizeof WANT - 1) <= vlen; i++) {
    if (strncasecmp(v + i, WANT, sizeof WANT - 1) == 0) {
      return 1;
    }
  }
  return 0;
}

/* field state: 0 absent, 1 decoded, -1 present but malformed/oversized */
typedef struct seed_form {
  char mut[MUT_MAX + MUT_SLACK + 1];
  char storefront[STOREFRONT_MAX + 8 + 1];
  char userid[USERID_MAX + 8 + 1];
  char nonce[NONCE_LEN + 8 + 1];
  int  mut_st, storefront_st, userid_st, nonce_st;
} seed_form_t;

static void
form_take(const char *body, size_t len, const char *key, char *dst,
          size_t cap, int *st) {
  size_t vlen = 0;
  const char *v = find_param(body, len, key, &vlen);
  if (!v) {
    *st = 0;
    return;
  }
  *st = urldecode(v, vlen, dst, cap) >= 0 ? 1 : -1;
}

/* ---- seed.json status (never exposes the token) ----------------------- */

static void
seed_status(int *seeded, char *expires, size_t cap) {
  static const char KEY[] = "\"expiresAt\"";
  char buf[MUT_MAX + 1024];
  size_t have = 0;

  *seeded = 0;
  expires[0] = '\0';
  int fd = open(g_seed_path, O_RDONLY);
  if (fd < 0) {
    return;
  }
  *seeded = 1;
  while (have < sizeof buf - 1) {
    ssize_t r = read(fd, buf + have, sizeof buf - 1 - have);
    if (r <= 0) {
      break;
    }
    have += (size_t)r;
  }
  close(fd);
  buf[have] = '\0';

  /* the token cannot contain a quote, so it cannot fake this key */
  char *p = strstr(buf, KEY);
  if (p && (p = strchr(p + sizeof KEY - 1, ':')) && (p = strchr(p, '"'))) {
    char *q = strchr(++p, '"');
    size_t n = q ? (size_t)(q - p) : 0;
    int ok = n > 0 && n < cap && n <= 40;
    for (size_t i = 0; ok && i < n; i++) {
      int c = (unsigned char)p[i];
      ok = (c >= '0' && c <= '9') || c == '-' || c == ':' || c == 'T' ||
           c == 'Z' || c == '.' || c == '+';
    }
    if (ok) {
      memcpy(expires, p, n);
      expires[n] = '\0';
    }
  }
  wipe(buf, sizeof buf);   /* the buffer held the token */
}

/* ---- route handlers (each returns the HTTP status it sent) ------------ */

static int
handle_index(int fd, const char *host) {
  ssize_t len = write_templated(-1, g_setup_html, g_setup_html_size, host,
                                g_nonce);
  if (send_head(fd, 200, "text/html; charset=utf-8", (size_t)len, 0,
                NULL) == 0) {
    write_templated(fd, g_setup_html, g_setup_html_size, host, g_nonce);
  }
  return 200;
}

/* The on-TV wizard. Like the setup page it embeds the nonce (in the QR it
 * draws), so it is served non-CORS (cors=0) — its body must not be readable
 * cross-origin. */
static int
handle_wizard(int fd, const char *host) {
  ssize_t len = write_templated(-1, g_wizard_html, g_wizard_html_size, host,
                                g_nonce);
  if (send_head(fd, 200, "text/html; charset=utf-8", (size_t)len, 0,
                NULL) == 0) {
    write_templated(fd, g_wizard_html, g_wizard_html_size, host, g_nonce);
  }
  return 200;
}

static int
handle_status(int fd) {
  int seeded = 0;
  char expires[48];
  char body[160];

  seed_status(&seeded, expires, sizeof expires);
  snprintf(body, sizeof body,
           "{\"seeded\":%s,\"expiresAt\":\"%s\",\"nonce_required\":true}\n",
           seeded ? "true" : "false", expires);
  return send_json(fd, 200, body);
}

/* The diagnostics page (GET /diagnostics). Non-CORS (cors=0), like the wizard:
 * a TV/phone surface whose body must not be cross-origin readable. */
static int
handle_diag_page(int fd, const char *host) {
  ssize_t len = write_templated(-1, g_diag_html, g_diag_html_size, host,
                                g_nonce);
  if (send_head(fd, 200, "text/html; charset=utf-8", (size_t)len, 0,
                NULL) == 0) {
    write_templated(fd, g_diag_html, g_diag_html_size, host, g_nonce);
  }
  return 200;
}

/* The raw report (GET /diagnostics.txt), served as a download. Non-CORS so no
 * other-origin page can read it. The report is token-free by construction
 * (diag.c's self-check), but it stays off-limits to cross-origin JS anyway. The
 * watcher writes it to g_diag_path; 404 if none has been generated yet. */
static int
handle_diag_txt(int fd) {
  static const char none[] = "no diagnostics recorded\n";
  /* O_NOFOLLOW: never traverse a symlink planted at the diag path, so this
   * route can never be turned into an arbitrary-file read. O_NONBLOCK: a FIFO
   * planted at the path must not block this server thread inside open(); the
   * S_ISREG check below rejects it. (Harmless on a regular file.) */
  int dfd = open(g_diag_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
  if (dfd < 0) {
    if (send_head(fd, 404, "text/plain; charset=utf-8", sizeof none - 1, 0,
                  NULL) == 0) {
      send_all(fd, none, sizeof none - 1);
    }
    return 404;
  }
  /* must be a plain regular file of a sane size (a real report is < 8 KiB) */
  struct stat dst;
  if (fstat(dfd, &dst) != 0 || !S_ISREG(dst.st_mode) ||
      dst.st_size <= 0 || dst.st_size > 16384) {
    close(dfd);
    if (send_head(fd, 404, "text/plain; charset=utf-8", sizeof none - 1, 0,
                  NULL) == 0) {
      send_all(fd, none, sizeof none - 1);
    }
    return 404;
  }
  char buf[16384];
  ssize_t got = read(dfd, buf, sizeof buf);
  close(dfd);
  if (got < 0) {
    got = 0;
  }
  /* content gate: only ever serve something that is actually a diag report.
   * Both the real report and the self-check refusal stub start with this. */
  static const char magic[] = "[bundle]\nschema=1\n";
  if ((size_t)got < sizeof magic - 1 ||
      memcmp(buf, magic, sizeof magic - 1) != 0) {
    if (send_head(fd, 404, "text/plain; charset=utf-8", sizeof none - 1, 0,
                  NULL) == 0) {
      send_all(fd, none, sizeof none - 1);
    }
    return 404;
  }
  if (send_head(fd, 200, "text/plain; charset=utf-8", (size_t)got, 0,
                "Content-Disposition: attachment; "
                "filename=\"ps5apple-diagnostics.txt\"\r\n") == 0 && got > 0) {
    send_all(fd, buf, (size_t)got);
  }
  return 200;
}

/* Validate an already-parsed seed form, store the token, and send the
 * response. Shared by POST (form body) and GET (query string). The caller
 * owns `f` and must wipe it afterwards (it holds the token). */
static int
seed_commit(int fd, int want_json, seed_form_t *f, const char **nonce_state) {
  *nonce_state = "bad";

  if (f->nonce_st != 1 || !nonce_matches(f->nonce, trim(f->nonce))) {
    return seed_fail(fd, want_json, 400, "nonce", "Token not saved",
        "The setup code is missing or wrong. Use the 6-character code from "
        "the PS5 notification. If you used the bookmark, save it again from "
        "the setup page: the code changes each time the payload is loaded.");
  }
  *nonce_state = "ok";

  if (f->mut_st == 0 || (f->mut_st == 1 && trim(f->mut) == 0)) {
    return seed_fail(fd, want_json, 400, "token", "Token not saved",
                     "No token was sent. Paste the media-user-token value "
                     "and try again.");
  }
  if (f->mut_st != 1 || !mut_valid(f->mut, strlen(f->mut))) {
    return seed_fail(fd, want_json, 400, "token", "Token not saved",
        "That does not look like an Apple Music token. Copy the whole "
        "media-user-token value, with no quotes or spaces, and try again.");
  }
  /* optional fields: an empty value counts as absent */
  if (f->storefront_st == 1 && trim(f->storefront) == 0) f->storefront_st = 0;
  if (f->userid_st == 1 && trim(f->userid) == 0) f->userid_st = 0;
  if (f->storefront_st != 0 &&
      (f->storefront_st != 1 ||
       !storefront_valid(f->storefront, strlen(f->storefront)))) {
    return seed_fail(fd, want_json, 400, "storefront", "Token not saved",
                     "The storefront value is not valid.");
  }
  if (f->userid_st != 0 &&
      (f->userid_st != 1 || !userid_valid(f->userid, strlen(f->userid)))) {
    return seed_fail(fd, want_json, 400, "userid", "Token not saved",
                     "The user id value is not valid.");
  }

  /* no lock is held here: the callback does its own locking */
  g_on_seed(f->mut, f->storefront_st ? f->storefront : NULL,
            f->userid_st ? f->userid : NULL);

  if (want_json) {
    return send_json(fd, 200, "{\"ok\":true}\n");
  }
  send_head(fd, 303, NULL, 0, 1, "Location: /success\r\n");
  return 303;
}

static int
handle_seed_post(int fd, int want_json, const char *ctype, size_t ctype_len,
                 const char *body, size_t body_len, const char **nonce_state) {
  static const char FORM_TYPE[] = "application/x-www-form-urlencoded";
  seed_form_t f;
  int code;

  if (!ctype || ctype_len < sizeof FORM_TYPE - 1 ||
      strncasecmp(ctype, FORM_TYPE, sizeof FORM_TYPE - 1) != 0) {
    return seed_fail(fd, want_json, 400, "content-type", "Token not saved",
                     "This address only accepts the setup form.");
  }

  memset(&f, 0, sizeof f);
  form_take(body, body_len, "nonce", f.nonce, sizeof f.nonce, &f.nonce_st);
  form_take(body, body_len, "mut", f.mut, sizeof f.mut, &f.mut_st);
  form_take(body, body_len, "storefront", f.storefront, sizeof f.storefront,
            &f.storefront_st);
  form_take(body, body_len, "userId", f.userid, sizeof f.userid,
            &f.userid_st);

  code = seed_commit(fd, want_json, &f, nonce_state);
  wipe(&f, sizeof f);
  return code;
}

/* GET /seed?nonce=CODE&mut=TOKEN — same capture as POST, but delivered by a
 * top-level browser navigation. This matters on iOS: the Shortcuts app cannot
 * reliably reach the LAN (its own "Local Network" permission is separate from
 * the browser's), but a Shortcut can hand the token to the browser via an
 * "Open URL" action, and the browser already holds LAN access. On success it
 * 303-redirects to /success so the token-bearing URL does not linger in the
 * address bar. The query string is never written to capture.log (log_safe). */
static int
handle_seed_get(int fd, int want_json, const char *query, size_t query_len,
                const char **nonce_state) {
  seed_form_t f;
  int code;

  memset(&f, 0, sizeof f);
  if (query) {
    form_take(query, query_len, "nonce", f.nonce, sizeof f.nonce, &f.nonce_st);
    form_take(query, query_len, "mut", f.mut, sizeof f.mut, &f.mut_st);
    form_take(query, query_len, "storefront", f.storefront,
              sizeof f.storefront, &f.storefront_st);
    form_take(query, query_len, "userId", f.userid, sizeof f.userid,
              &f.userid_st);
  }

  code = seed_commit(fd, want_json, &f, nonce_state);
  wipe(&f, sizeof f);
  return code;
}

static int
handle_seed_delete(int fd, const char *query, size_t query_len,
                   const char **nonce_state) {
  size_t vlen = 0;
  const char *v = query ? find_param(query, query_len, "nonce", &vlen) : NULL;

  if (!v || !nonce_matches(v, vlen)) {
    *nonce_state = "bad";
    return send_json(fd, 403, "{\"ok\":false,\"error\":\"bad nonce\"}\n");
  }
  *nonce_state = "ok";
  if (unlink(g_seed_path) != 0 && errno != ENOENT) {
    cap_log("unlink seed.json failed errno=%d", errno);
  }
  return send_json(fd, 200, "{\"ok\":true}\n");
}

/* ---- connection ------------------------------------------------------- */

/* printable, bounded copy for the log (the query string is never logged) */
static void
log_safe(char *dst, size_t cap, const char *src, size_t n) {
  size_t i = 0;
  for (; i < n && i + 1 < cap; i++) {
    unsigned char c = (unsigned char)src[i];
    dst[i] = (c > 0x20 && c < 0x7f) ? (char)c : '?';
  }
  dst[i] = '\0';
}

static void
serve(int fd, char *req) {
  const char *nonce_state = "-";
  char method[8] = "?";
  char path[64] = "?";
  char host[HOST_MAX];
  size_t off = 0;
  char *hdr_end = NULL;
  int code;

  /* ---- read the header block ---- */
  while (!hdr_end) {
    if (off >= REQ_MAX) {
      code = send_page(fd, 413, "Request too large",
                       "The request is larger than this page accepts.");
      goto done;
    }
    ssize_t r = recv(fd, req + off, REQ_MAX - off, 0);
    if (r < 0 && errno == EINTR) {
      continue;
    }
    if (r <= 0) {
      if (off == 0) {
        return;   /* port probe / idle connection: nothing to answer or log */
      }
      code = send_page(fd, 400, "Bad request", "Incomplete request.");
      goto done;
    }
    off += (size_t)r;
    req[off] = '\0';
    hdr_end = strstr(req, "\r\n\r\n");
  }

  /* ---- request line: METHOD SP target SP HTTP/x ---- */
  const char *line_end = strstr(req, "\r\n");
  const char *sp1 = memchr(req, ' ', (size_t)(line_end - req));
  const char *sp2 = sp1 ? memchr(sp1 + 1, ' ', (size_t)(line_end - sp1 - 1))
                        : NULL;
  if (!sp1 || !sp2 || sp1 == req || (size_t)(sp1 - req) >= sizeof method ||
      sp2 == sp1 + 1 || (sp1[1] != '/' && sp1[1] != '*') ||
      (size_t)(line_end - sp2) < 6 || memcmp(sp2 + 1, "HTTP/", 5) != 0) {
    code = send_page(fd, 400, "Bad request", "Malformed request line.");
    goto done;
  }
  const char *target = sp1 + 1;
  size_t target_len = (size_t)(sp2 - target);
  const char *q = memchr(target, '?', target_len);
  size_t path_len = q ? (size_t)(q - target) : target_len;
  const char *query = q ? q + 1 : NULL;
  size_t query_len = q ? target_len - path_len - 1 : 0;

  log_safe(method, sizeof method, req, (size_t)(sp1 - req));
  log_safe(path, sizeof path, target, path_len);
#define IS(m, p) (strcmp(method, (m)) == 0 && path_len == sizeof(p) - 1 && \
                  memcmp(target, (p), sizeof(p) - 1) == 0)

  /* ---- body (Content-Length only) ---- */
  size_t vlen = 0;
  const char *v;
  size_t content_length = 0;
  char *body = hdr_end + 4;

  if (find_header(req, hdr_end, "Transfer-Encoding", &vlen)) {
    code = send_page(fd, 400, "Bad request", "Unsupported transfer encoding.");
    goto done;
  }
  v = find_header(req, hdr_end, "Content-Length", &vlen);
  if (v) {
    if (vlen == 0 || vlen > 6) {
      code = send_page(fd, vlen ? 413 : 400, "Request too large",
                       "The request is larger than this page accepts.");
      goto done;
    }
    for (size_t i = 0; i < vlen; i++) {
      if (v[i] < '0' || v[i] > '9') {
        code = send_page(fd, 400, "Bad request", "Malformed length.");
        goto done;
      }
      content_length = content_length * 10 + (size_t)(v[i] - '0');
    }
  }
  if (content_length > BODY_MAX ||
      (size_t)(body - req) + content_length > REQ_MAX) {
    code = send_page(fd, 413, "Request too large",
        "The request is larger than this page accepts (4 KB of form data).");
    goto done;
  }
  size_t body_have = off - (size_t)(body - req);
  while (body_have < content_length) {
    ssize_t r = recv(fd, body + body_have, content_length - body_have, 0);
    if (r < 0 && errno == EINTR) {
      continue;
    }
    if (r <= 0) {
      code = send_page(fd, 400, "Bad request", "Incomplete request.");
      goto done;
    }
    body_have += (size_t)r;
  }

  /* ---- Host: IPv4 literal / localhost only (see host_valid) ---- */
  v = find_header(req, hdr_end, "Host", &vlen);
  if (v) {
    if (!host_valid(v, vlen)) {
      code = send_page(fd, 400, "Wrong address",
          "Open this page with the PS5's IP address, exactly as shown in "
          "the PS5 notification.");
      goto done;
    }
    memcpy(host, v, vlen);
    host[vlen] = '\0';
  } else {
    /* HTTP/1.0 client: fall back to the address this socket answers on */
    struct sockaddr_in sa;
    socklen_t sl = sizeof sa;
    char ip[INET_ADDRSTRLEN] = "";
    memset(&sa, 0, sizeof sa);
    if (getsockname(fd, (struct sockaddr *)&sa, &sl) != 0 ||
        !inet_ntop(AF_INET, &sa.sin_addr, ip, sizeof ip)) {
      code = send_page(fd, 400, "Bad request", "Missing Host header.");
      goto done;
    }
    snprintf(host, sizeof host, "%s:%d", ip, g_port);
  }

  /* ---- routes ---- */
  if (strcmp(method, "OPTIONS") == 0) {
    send_head(fd, 204, NULL, 0, 1,
              "Access-Control-Allow-Methods: GET, POST, DELETE, OPTIONS\r\n"
              "Access-Control-Allow-Headers: Content-Type\r\n"
              "Access-Control-Max-Age: 600\r\n");
    code = 204;
  } else if (IS("GET", "/")) {
    code = handle_index(fd, host);
  } else if (IS("GET", "/wizard")) {
    code = handle_wizard(fd, host);
  } else if (IS("GET", "/success")) {
    code = send_body(fd, 200, "text/html; charset=utf-8", g_success_html,
                     g_success_html_size);
  } else if (IS("GET", "/qrcode.min.js")) {
    code = send_body(fd, 200, "application/javascript; charset=utf-8",
                     g_qrcode_js, g_qrcode_js_size);
  } else if (IS("GET", "/status")) {
    code = handle_status(fd);
  } else if (IS("GET", "/diagnostics")) {
    code = handle_diag_page(fd, host);
  } else if (IS("GET", "/diagnostics.txt")) {
    code = handle_diag_txt(fd);
  } else if (IS("GET", "/seed")) {
    int want_json = accepts_json(req, hdr_end);
    code = handle_seed_get(fd, want_json, query, query_len, &nonce_state);
  } else if (IS("POST", "/seed")) {
    int want_json = accepts_json(req, hdr_end);
    v = find_header(req, hdr_end, "Content-Type", &vlen);
    code = handle_seed_post(fd, want_json, v, v ? vlen : 0, body,
                            content_length, &nonce_state);
  } else if (IS("DELETE", "/seed")) {
    code = handle_seed_delete(fd, query, query_len, &nonce_state);
  } else {
    code = send_page(fd, 404, "Not found", "There is nothing at this address.");
  }
#undef IS

done:
  cap_log("%s %s -> %d nonce:%s", method, path, code, nonce_state);
}

static void
handle_conn(int fd) {
  char req[REQ_MAX + 1];
  char sink[512];
  struct timeval tv = {IO_TIMEOUT_SEC, 0};
  int one = 1;

  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#ifdef SO_NOSIGPIPE
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#else
  (void)one;
#endif

  req[0] = '\0';
  serve(fd, req);

  /* Send FIN, then briefly drain what the client still has in flight, so an
   * early error reply is not turned into a reset by unread request bytes. */
  tv.tv_sec = 1;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  shutdown(fd, SHUT_WR);
  for (int i = 0; i < 64 && recv(fd, sink, sizeof sink, 0) > 0; i++) {
  }
  close(fd);

  /* both buffers may have held the token */
  wipe(req, sizeof req);
  wipe(sink, sizeof sink);
}

/* ---- listener --------------------------------------------------------- */

static int
open_listener(int port) {
  struct sockaddr_in sa;
  int one = 1;
  int s = socket(AF_INET, SOCK_STREAM, 0);

  if (s < 0) {
    cap_log("socket failed errno=%d", errno);
    return -1;
  }
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons((uint16_t)port);
  /* Phone-first: all interfaces, so a phone on the LAN can reach the page.
   * Do not narrow this to loopback. */
  sa.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(s, (struct sockaddr *)&sa, sizeof sa) != 0) {
    cap_log("bind 0.0.0.0:%d failed errno=%d", port, errno);
    close(s);
    return -1;
  }
  if (listen(s, 8) != 0) {
    cap_log("listen failed errno=%d", errno);
    close(s);
    return -1;
  }
  return s;
}

static void *
server_thread(void *arg) {
  int fails = 0;
  (void)arg;

  for (;;) {
    int c = g_listen_fd >= 0 ? accept(g_listen_fd, NULL, NULL) : -1;
    if (c >= 0) {
      fails = 0;
      handle_conn(c);
      continue;
    }
    if (g_listen_fd >= 0 && (errno == EINTR || errno == ECONNABORTED)) {
      continue;
    }
    /* persistent failure (e.g. the socket died across a network change):
     * back off, and after a run of failures open a fresh listener */
    if (++fails == 1) {
      cap_log("accept failed errno=%d", errno);
    }
    usleep(500 * 1000);
    if (fails >= ACCEPT_FAIL_MAX) {
      if (g_listen_fd >= 0) {
        close(g_listen_fd);
      }
      g_listen_fd = open_listener(g_port);
      cap_log("re-listen on 0.0.0.0:%d %s", g_port,
           g_listen_fd >= 0 ? "ok" : "failed");
      fails = 0;
    }
  }
  return NULL;
}

/* ---- public API ------------------------------------------------------- */

int
http_server_start(int port, const char *data_dir,
    void (*on_seed)(const char *mut, const char *storefront,
                    const char *user_id)) {
  pthread_attr_t attr;
  pthread_t th;
  int n;

  if (g_started || !data_dir || !data_dir[0] || !on_seed || port <= 0 ||
      port > 65535) {
    return -1;
  }
  n = snprintf(g_seed_path, sizeof g_seed_path, "%s/seed.json", data_dir);
  if (n <= 0 || (size_t)n >= sizeof g_seed_path) {
    return -1;
  }
  snprintf(g_log_path, sizeof g_log_path, "%s/capture.log", data_dir);
  snprintf(g_diag_path, sizeof g_diag_path, "%s/diag/latest.txt", data_dir);
  mkdir(data_dir, 0777);   /* normally already created by the watcher */

  /* the watcher already ignores SIGPIPE; guard anyway before any write */
  signal(SIGPIPE, SIG_IGN);

  g_port = port;
  g_on_seed = on_seed;
  nonce_generate();

  g_listen_fd = open_listener(port);
  if (g_listen_fd < 0) {
    goto fail;
  }
  if (pthread_attr_init(&attr) != 0) {
    goto fail;
  }
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_attr_setstacksize(&attr, THREAD_STACK);
  n = pthread_create(&th, &attr, server_thread, NULL);
  pthread_attr_destroy(&attr);
  if (n != 0) {
    cap_log("pthread_create failed rc=%d", n);
    goto fail;
  }
  g_started = 1;
  cap_log("setup server listening on 0.0.0.0:%d", port);
  return 0;

fail:
  if (g_listen_fd >= 0) {
    close(g_listen_fd);
    g_listen_fd = -1;
  }
  g_nonce[0] = '\0';
  g_on_seed = NULL;
  return -1;
}

int
http_server_get_nonce(char out[7]) {
  if (!g_started || !g_nonce[0]) {
    out[0] = '\0';
    return -1;
  }
  memcpy(out, g_nonce, NONCE_LEN + 1);
  return 0;
}
