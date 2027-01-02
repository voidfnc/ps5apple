/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ps5apple - resident watcher payload (PS5, loaded after kstuff)
 *
 * Delivers a one-byte-patched launcher.js to the Apple Music title
 * (PPSA03622) by nullfs-mounting a full patched copy of its app0 tree over
 * the live app0 mount root each time the title launches, then unmounting on
 * exit so nothing is left behind. The app0/app subdir cannot be mounted over
 * directly (nsfs namespace mount), so the overlay replaces the app0 root.
 *
 * The process is resident: main() never returns. The main thread runs the
 * poll loop (sandbox detection, hash-gated staging, mount, teardown) and a
 * secondary kqueue thread provides early NOTE_EXEC launch detection to win
 * the race with the app's first read of launcher.js.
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
 *   - BackPork by BestPig (github.com/BestPig/BackPork): the nmount iovec
 *     recipe (fstype/from/fspath, each {ptr, strlen+1}, flags) and the
 *     kqueue EVFILT_PROC launch-detection approach (watch SceSysCore for
 *     NOTE_EXEC, then read the title id via sceKernelGetAppInfo).
 *   - spotless by abhi245y: the sandbox overlay payload technique.
 *   - ps5-payload-dev SDK (github.com/ps5-payload-dev): toolchain, FreeBSD
 *     headers, and kernel helpers.
 */

#include <dirent.h>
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
#include <time.h>
#include <unistd.h>

#include <sys/event.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/uio.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <ps5/kernel.h>

#include "sha256.h"
#include "http_server.h"
#include "seed_patch.h"
#include "cookie_jar.h"
#include "diag.h"

static void try_cookie_jar_mut(void);

/* ---- configuration ---------------------------------------------------- */

#define PAYLOAD_NAME   "ps5apple.elf"
#define TITLE          "PPSA03622"
#define SANDBOX_ROOT   "/mnt/sandbox"
#define DATA_DIR       "/data/ps5apple"
#define LOG_PATH       DATA_DIR "/watcher.log"
#define OVERLAY        DATA_DIR "/app0_overlay"
#define ORIG_DIR       DATA_DIR "/originals"
#define ORIG_LAUNCHER  ORIG_DIR "/launcher.js"
#define ORIG_METRICS   ORIG_DIR "/Metrics.js"
#define SEED_PATH      DATA_DIR "/seed.json"
#define SEED_TMP       DATA_DIR "/seed.json.tmp"
#define STAGE_MARKER   OVERLAY "/.staged"

#define PS5APPLE_VERSION "0.1.4"
#define DIAG_DIR       DATA_DIR "/diag"
#define DIAG_LATEST    DIAG_DIR "/latest.txt"
#define DIAG_TMP       DIAG_DIR "/latest.txt.tmp"

#define HTTP_PORT      19210

/* The expected stock-01.000.035 launcher.js SHA-256 has ONE source of truth:
 * SP_LAUNCHER_ORIG_SHA in seed_patch.c (declared in seed_patch.h). The hash gate
 * below uses it directly so the gate and sp_build_launcher can never disagree. */
#define PATCH_OFF      17530L
#define PATCH_BYTE     0x30
/* Metrics.js carries a one-token null-guard that fixes a boot-time TypeError.
 * It is a separate lazy-loaded chunk, so a re-stage (which copies the stock
 * app0 tree) must re-apply it or the app crashes on launch.
 * METRICS_SIZE is the PATCHED size (orig 13380 + 1 for the null-guard). */
#define METRICS_SIZE   13381LL

#define POLL_MS        500      /* poll loop cadence */
#define HEARTBEAT_SEC  10       /* throttle for the alive heartbeat line */

/* Hands-off first run: once the first launch has staged the overlay, close
 * Apple Music and relaunch it so it comes up patched (see the auto-restart
 * section). At most one auto-restart per (install, seed): the marker holds
 * the first 16 hex of sha256(mut), so a NEW SEED re-arms once. The watcher
 * never deletes it. */
#define AUTO_RESTART                  1      /* 0 = old manual close+reopen flow */
#define AUTO_RESTART_SIGKILL_FALLBACK 0      /* 1 = SIGKILL eboot if LNC kill fails */
#define AUTORESTART_MARKER  DATA_DIR "/autorestart.done"
#define AUTORESTART_DISABLE DATA_DIR "/no_autorestart"   /* file present => manual flow */
#define AR_PRECLOSE_MS     2500   /* let the "restarting" toast be read */
#define AR_KILL_WAIT_MS    8000   /* max wait for the closed app to exit */
#define AR_GONE_WAIT_MS   15000   /* max wait for its sandbox to disappear */
#define AR_GONE_STABLE        3   /* consecutive "no sandbox" checks required */
#define AR_SETTLE_MS       1500   /* extra quiet time after the sandbox is gone */
#define AR_LAUNCH_TRIES       2
#define AR_LAUNCH_RETRY_MS 3000
#define AR_UP_WAIT_MS     20000   /* max wait for the relaunched process */
#define AR_TOTAL_MS       60000   /* overall deadline for the whole sequence */

#define AR_TOAST_MANUAL "ps5apple: patch ready - close & reopen Apple Music."
#define AR_TOAST_OPEN   "ps5apple: patch ready - open Apple Music to sign in."

/* kinfo_proc field offsets (FreeBSD amd64 layout, as used by BackPork) */
#define KI_OFF_STRUCTSIZE 0
#define KI_OFF_PID        72
#define KI_OFF_COMM       447

/* ---- sceKernelGetAppInfo (resolved from the Sce stub libraries) ------- */

typedef struct app_info {
  uint32_t app_id;
  uint64_t unknown1;
  char     title_id[14];
  char     unknown2[0x3c];
} app_info_t;

int sceKernelGetAppInfo(pid_t pid, app_info_t *info);

/* libSceSystemService / libSceUserService (no SDK header, declared by hand;
 * -lSceSystemService -lSceUserService). Used only by the first-run
 * auto-restart: a clean ShellCore-side close of the staging run, then a normal
 * launch of the title.
 *
 * The launch needs a non-NULL argv and a non-NULL zeroed launch context whose
 * user_id is the real foreground user; a NULL in either slot is rejected with
 * 0x80940005 (invalid argument), and user_id 0 must never be passed. Layout
 * and usage follow ps5-payload-dev/websrv (src/ps5/sys.c, GPL-3.0). */
typedef struct app_launch_ctx {
  uint32_t structsize;
  uint32_t user_id;
  uint32_t app_opt;
  uint64_t crash_report;
  uint32_t check_flag;
} app_launch_ctx_t;

int sceLncUtilKillApp(uint32_t appId);
int sceUserServiceInitialize(void *);
int sceUserServiceGetForegroundUser(uint32_t *user_id);
int sceSystemServiceLaunchApp(const char *title_id, char **argv,
                              app_launch_ctx_t *ctx);
int sceSystemServiceLaunchWebBrowser(const char *uri, void *opt);

/* forward declarations */
static pid_t find_app_pid(void);
static int   proc_alive(pid_t pid);
static void  write_diag_report(const char *reason, const char *code,
                               const char *sb);
static void  launch_diag_on_tv(void);

/* ---- shared state ----------------------------------------------------- */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static int   g_mounted = 0;
static char  g_mounted_sb[1024];
static pid_t g_app_pid = -1;        /* the live app process the mount serves */
static int   g_stage_blocked = 0;   /* installed version failed the gate */
static int   g_kq_started = 0;      /* kqueue thread launched once */
static pid_t g_no_mount_pid = -1;   /* app instance we staged for: never mount
                                       it (already read stock launcher.js) and
                                       never re-stage it */
static int   g_ar_used = 0;         /* auto-restart latch: set once before the
                                       thread is spawned, never cleared */
static char  g_lan_ip[32] = {0};    /* our LAN IP, discovered once in main() */
static int   g_wizard_opened = 0;   /* first-run wizard-on-TV one-shot latch */
static int   g_diag_opened = 0;     /* diagnostics-on-TV one-shot latch (per load) */

/* ---- logging ---------------------------------------------------------- */

static void
vlog(const char *fmt, ...) {
  char line[2048];
  char stamp[64];
  time_t now = time(NULL);
  struct tm tmv;
  int off = 0;
  va_list ap;

  if (localtime_r(&now, &tmv)) {
    off = (int)strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", &tmv);
  }
  if (off <= 0) {
    snprintf(stamp, sizeof stamp, "(no-time)");
  }

  va_start(ap, fmt);
  int body = vsnprintf(line, sizeof line - 2, fmt, ap);
  va_end(ap);
  if (body < 0) {
    return;
  }

  pthread_mutex_lock(&g_log_lock);
  int fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0666);
  char out[2176];
  int n = snprintf(out, sizeof out, "[%s] %s\n", stamp, line);
  if (n > 0) {
    fwrite(out, 1, (size_t)n, stdout);
    fflush(stdout);
    if (fd >= 0) {
      ssize_t w = write(fd, out, (size_t)n);
      (void)w;
    }
  }
  if (fd >= 0) {
    close(fd);
  }
  pthread_mutex_unlock(&g_log_lock);
}

/* ---- on-screen toast (libkernel; no SDK header, declared by hand) -------
 * sceKernelSendNotificationRequest posts the top-right system toast. The SDK
 * ships no header for it (its samples declare it by hand); the symbol is in
 * libkernel, auto-linked via -lkernel_web, so no Makefile change is needed.
 * The request is a fixed 0xC30-byte struct with the message at offset 0x2D
 * (<=1023 chars, no title). Never call this while holding g_lock, and never
 * before the time-critical unmount in the exit path. */
typedef struct notify_request {
  int  type;               /* 0x000: 0 = plain text toast */
  int  req_id;             /* 0x004 */
  int  priority;           /* 0x008 */
  int  msg_id;             /* 0x00c */
  int  target_id;          /* 0x010 */
  int  user_id;            /* 0x014 */
  int  unk1;               /* 0x018 */
  int  unk2;               /* 0x01c */
  int  app_id;             /* 0x020 */
  int  error_num;          /* 0x024 */
  int  unk3;               /* 0x028 */
  char use_icon_image_uri; /* 0x02c */
  char message[1024];      /* 0x02d: NUL-terminated UTF-8 */
  char icon_uri[1024];     /* 0x42d: unconfirmed on PS5, left zero */
  char unk4[1024];         /* 0x82d */
  char pad[3];             /* 0xc2d -> total 0xc30 */
} notify_request_t;

_Static_assert(offsetof(notify_request_t, message) == 0x2d, "message offset");
_Static_assert(sizeof(notify_request_t) == 0xc30, "request size");

int sceKernelSendNotificationRequest(int device, notify_request_t *req,
                                     size_t size, int blocking);

static void notify(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void
notify(const char *fmt, ...) {
  notify_request_t req;
  va_list ap;

  memset(&req, 0, sizeof req);
  va_start(ap, fmt);
  vsnprintf(req.message, sizeof req.message, fmt, ap);
  va_end(ap);
  sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

/* 1 if OUR overlay is the filesystem currently mounted on <sb>/app0 */
static int
overlay_mounted_on(const char *sb) {
  char app0[1216];
  struct statfs st;
  snprintf(app0, sizeof app0, "%s/app0", sb);
  if (statfs(app0, &st) != 0) {
    return 0;
  }
  return strcmp(st.f_mntfromname, OVERLAY) == 0;
}

/* ---- small fs helpers ------------------------------------------------- */

static void
mkdirs(const char *path) {
  char tmp[1024];
  size_t len = strlen(path);

  if (len == 0 || len >= sizeof tmp) {
    return;
  }
  memcpy(tmp, path, len + 1);
  if (tmp[len - 1] == '/') {
    tmp[len - 1] = '\0';
  }
  for (char *p = tmp + 1; *p; p++) {
    if (*p == '/') {
      *p = '\0';
      mkdir(tmp, 0777);
      *p = '/';
    }
  }
  mkdir(tmp, 0777);
}

static int
is_dir(const char *path) {
  struct stat st;
  return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Existence check that works under elevated creds. access(2) tests the REAL
 * uid, but this payload runs with an elevated EFFECTIVE uid and a different
 * real uid, so access(R_OK)/access(F_OK) on a 0600 file (e.g. seed.json)
 * wrongly fails EACCES. stat(2) resolves the path with the effective uid and
 * does not test the file's read permission, so it is the correct check here;
 * the later open()/read of the same file also use the effective uid. */
static int
path_exists(const char *path) {
  struct stat st;
  return stat(path, &st) == 0;
}

static long long
file_size(const char *path) {
  struct stat st;
  if (stat(path, &st) != 0) {
    return -1;
  }
  return (long long)st.st_size;
}

/* returns bytes copied (>= 0), or -1 on error */
static long long
copy_file(const char *src, const char *dst) {
  int in = open(src, O_RDONLY);
  if (in < 0) {
    return -1;
  }
  int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0777);
  if (out < 0) {
    close(in);
    return -1;
  }
  char buf[65536];
  ssize_t r;
  long long total = 0;
  long long rc = 0;
  while ((r = read(in, buf, sizeof buf)) > 0) {
    ssize_t off = 0;
    while (off < r) {
      ssize_t w = write(out, buf + off, (size_t)(r - off));
      if (w <= 0) {
        rc = -1;
        goto done;
      }
      off += w;
      total += w;
    }
  }
  if (r < 0) {
    rc = -1;
  }
done:
  close(in);
  close(out);
  return (rc < 0) ? -1 : total;
}

/* recursive verbatim copy; accumulates file and byte counts */
static int
copy_tree(const char *src, const char *dst, unsigned long *nfiles,
          unsigned long long *nbytes) {
  DIR *d = opendir(src);
  if (!d) {
    return -1;
  }
  mkdirs(dst);

  struct dirent *de;
  int rc = 0;
  while ((de = readdir(d)) != NULL) {
    if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
      continue;
    }
    char sp[1024];
    char dp[1024];
    snprintf(sp, sizeof sp, "%s/%s", src, de->d_name);
    snprintf(dp, sizeof dp, "%s/%s", dst, de->d_name);

    struct stat st;
    if (stat(sp, &st) != 0) {
      rc = -1;
      continue;
    }
    if (S_ISDIR(st.st_mode)) {
      if (copy_tree(sp, dp, nfiles, nbytes) != 0) {
        rc = -1;
      }
    } else if (S_ISREG(st.st_mode)) {
      long long c = copy_file(sp, dp);
      if (c < 0) {
        vlog("copy_tree: failed to copy %s", sp);
        rc = -1;
      } else {
        (*nfiles)++;
        *nbytes += (unsigned long long)c;
      }
    } else {
      vlog("copy_tree: skipping non-regular entry %s", sp);
    }
  }
  closedir(d);
  return rc;
}

/* ---- sandbox / overlay ------------------------------------------------ */

/* resolve the highest-index /mnt/sandbox/PPSA03622_* into sb; 0 on success */
static int
resolve_sb(char *sb, size_t sbsz) {
  DIR *d = opendir(SANDBOX_ROOT);
  if (!d) {
    return -1;
  }
  const char *pref = TITLE "_";
  size_t preflen = strlen(pref);
  int best = -1;
  sb[0] = '\0';

  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    if (strncmp(de->d_name, pref, preflen) != 0) {
      continue;
    }
    const char *us = strrchr(de->d_name, '_');
    long idx = (us && us[1]) ? strtol(us + 1, NULL, 10) : 0;
    if ((int)idx > best) {
      best = (int)idx;
      snprintf(sb, sbsz, "%s/%s", SANDBOX_ROOT, de->d_name);
    }
  }
  closedir(d);
  return (sb[0] != '\0') ? 0 : -1;
}

/* 1 if any /mnt/sandbox/PPSA03622_* entry exists. Errs on the side of "exists"
 * when the scan itself fails, so callers never treat an unknown as "gone". */
static int
sandbox_exists(void) {
  DIR *d = opendir(SANDBOX_ROOT);
  if (!d) {
    return 1;
  }
  const char *pref = TITLE "_";
  size_t preflen = strlen(pref);
  int found = 0;

  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    if (strncmp(de->d_name, pref, preflen) == 0) {
      found = 1;
      break;
    }
  }
  closedir(d);
  return found;
}

static int
overlay_complete(void) {
  struct stat st;
  if (stat(STAGE_MARKER, &st) != 0) {
    return 0;
  }
  /* The patched launcher.js carries OUR flip byte at PATCH_OFF: this is the
   * content-invariant check that all seeded builds share, no matter the user's
   * token or UUID. (The pre-seed design pinned PATCHED_SHA256 compile-time,
   * which is incompatible with per-seed launcher.js content.) */
  int fd = open(OVERLAY "/app/launcher.js", O_RDONLY);
  if (fd < 0) {
    return 0;
  }
  unsigned char b = 0;
  int ok = (lseek(fd, PATCH_OFF, SEEK_SET) == (off_t)PATCH_OFF &&
            read(fd, &b, 1) == 1 && b == PATCH_BYTE);
  close(fd);
  return ok;
}

/* read the single patched byte through the sandbox view; 1 if == PATCH_BYTE */
static int
sandbox_shows_patch(const char *sb) {
  char p[1216];
  snprintf(p, sizeof p, "%s/app0/app/launcher.js", sb);
  int fd = open(p, O_RDONLY);
  if (fd < 0) {
    return 0;
  }
  unsigned char b = 0;
  int ok = 0;
  if (lseek(fd, PATCH_OFF, SEEK_SET) == (off_t)PATCH_OFF && read(fd, &b, 1) == 1) {
    ok = (b == PATCH_BYTE);
  }
  close(fd);
  return ok;
}

/* ---- small I/O helpers used by seed-driven staging -------------------- */

static int
read_whole_file(const char *path, uint8_t **out, size_t *out_sz) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) return -1;
  struct stat st;
  if (fstat(fd, &st) != 0) { close(fd); return -1; }
  if (st.st_size <= 0 || (unsigned long long)st.st_size > (16ULL << 20)) {
    close(fd);
    return -1;
  }
  size_t sz = (size_t)st.st_size;
  uint8_t *buf = (uint8_t *)malloc(sz);
  if (!buf) { close(fd); return -1; }
  size_t off = 0;
  while (off < sz) {
    ssize_t r = read(fd, buf + off, sz - off);
    if (r <= 0) { close(fd); free(buf); return -1; }
    off += (size_t)r;
  }
  close(fd);
  *out = buf;
  *out_sz = sz;
  return 0;
}

static int
write_whole_file_atomic(const char *path, const uint8_t *buf, size_t sz) {
  char tmp[1200];
  int n = snprintf(tmp, sizeof tmp, "%s.tmp", path);
  if (n < 0 || n >= (int)sizeof tmp) return -1;
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0) return -1;
  size_t off = 0;
  while (off < sz) {
    ssize_t w = write(fd, buf + off, sz - off);
    if (w <= 0) { close(fd); unlink(tmp); return -1; }
    off += (size_t)w;
  }
  if (fsync(fd) != 0) { close(fd); unlink(tmp); return -1; }
  close(fd);
  if (rename(tmp, path) != 0) { unlink(tmp); return -1; }
  return 0;
}

/* one-shot, idempotent staging; needs the app running so app0 is populated.
 *
 * Seed-driven flow (post-pivot): the owner captures their media-user-token via
 * the HTTP server on the resident watcher (phone-first flow); that writes
 * SEED_PATH. Staging then regenerates launcher.js and Metrics.js IN C on the
 * console from the seed + harvested originals, with no Apple code shipped and
 * no per-user content in the ELF. */
static void
stage_overlay(const char *sb) {
  char srcroot[1152];
  char srclauncher[1216];
  char srcmetrics[1216];
  char dstlauncher[1216];
  char dstmetrics[1216];
  char hex[65];
  unsigned long nfiles = 0;
  unsigned long long nbytes = 0;

  snprintf(srcroot, sizeof srcroot, "%s/app0", sb);
  snprintf(srclauncher, sizeof srclauncher, "%s/app0/app/launcher.js", sb);
  snprintf(srcmetrics, sizeof srcmetrics, "%s/app0/app/Metrics.js", sb);
  snprintf(dstlauncher, sizeof dstlauncher, "%s/app/launcher.js", OVERLAY);
  snprintf(dstmetrics, sizeof dstmetrics, "%s/app/Metrics.js", OVERLAY);

  /* need an owner-captured token before spending ~65 MB on the copy */
  if (!path_exists(SEED_PATH)) {
    vlog("stage: no %s (owner has not captured a token yet); refusing to stage",
         SEED_PATH);
    g_stage_blocked = 1;
    notify("ps5apple: no token yet. Finish setup on the TV sign-in screen, "
           "or from a phone at http://<ps5-ip>:%d/.", HTTP_PORT);
    return;
  }

  /* GATE: the installed launcher.js must be the version we patch against */
  if (amp_sha256_file(srclauncher, hex) != 0) {
    vlog("stage: cannot hash %s (errno=%d); will retry", srclauncher, errno);
    return;
  }
  if (strcmp(hex, SP_LAUNCHER_ORIG_SHA) != 0) {
    vlog("stage: installed launcher.js sha256=%s does not match expected "
         "original; refusing to stage (app version differs)", hex);
    g_stage_blocked = 1;
    write_diag_report("hash_gate", "E_SHA_UNKNOWN", sb);
    if (g_lan_ip[0]) {
      notify("ps5apple: patch not applied (version not recognized). "
             "Report: http://%s:%d/diagnostics", g_lan_ip, HTTP_PORT);
    } else {
      notify("ps5apple: patch not applied (version not recognized). "
             "Diagnostics at %s", DIAG_LATEST);
    }
    launch_diag_on_tv();
    return;
  }

  /* Harvest the stock originals once. A later re-stage (e.g. after a re-seed)
   * can then run from these known buffers. */
  mkdirs(ORIG_DIR);
  if (!path_exists(ORIG_LAUNCHER)) {
    if (copy_file(srclauncher, ORIG_LAUNCHER) < 0) {
      vlog("stage: failed to harvest %s -> %s (errno=%d)",
           srclauncher, ORIG_LAUNCHER, errno);
      return;
    }
    vlog("stage: harvested original launcher.js");
  }
  if (!path_exists(ORIG_METRICS)) {
    if (copy_file(srcmetrics, ORIG_METRICS) < 0) {
      vlog("stage: failed to harvest %s -> %s (errno=%d)",
           srcmetrics, ORIG_METRICS, errno);
      return;
    }
    vlog("stage: harvested original Metrics.js");
  }

  /* Load the seed. These buffers hold the mut; wiped before every early return. */
  char mut[SP_MUT_MAX + 1];
  char storefront[SP_STOREFRONT_MAX + 1];
  char userid[SP_USERID_MAX + 1];
  char captured_at[SP_CAPTURED_AT_MAX + 1];
  if (sp_load_seed(SEED_PATH, mut, storefront, userid, captured_at) != 0) {
    memset(mut, 0, sizeof mut);
    vlog("stage: sp_load_seed failed (seed.json malformed?)");
    notify("ps5apple: token file unreadable - re-run setup.");
    return;
  }
  char uuid[37];
  if (sp_make_uuid(mut, uuid) != 0) {
    memset(mut, 0, sizeof mut);
    vlog("stage: sp_make_uuid failed");
    return;
  }

  /* Drop any prior marker FIRST so overlay_complete() reads false for the whole
   * copy. A launch mid-copy must never see "complete" and mount a half-staged tree. */
  unlink(STAGE_MARKER);

  vlog("staging start (copying app0 -> overlay, slow ~65 MB)");
  mkdirs(OVERLAY);
  if (copy_tree(srcroot, OVERLAY, &nfiles, &nbytes) != 0) {
    memset(mut, 0, sizeof mut);
    vlog("staging: copy_tree reported errors after %lu files / %llu bytes; "
         "overlay left incomplete, will retry", nfiles, nbytes);
    return;
  }
  vlog("staged %lu files / %llu bytes", nfiles, nbytes);

  /* Regenerate launcher.js from the harvested original + seed, write to overlay. */
  uint8_t *orig_buf = NULL;
  size_t orig_sz = 0;
  if (read_whole_file(ORIG_LAUNCHER, &orig_buf, &orig_sz) != 0) {
    memset(mut, 0, sizeof mut);
    vlog("staging: failed to read %s", ORIG_LAUNCHER);
    return;
  }
  uint8_t *patched = NULL;
  size_t patched_sz = 0;
  int rc = sp_build_launcher(orig_buf, orig_sz, mut, uuid,
                             storefront[0] ? storefront : NULL,
                             userid[0] ? userid : NULL,
                             &patched, &patched_sz);
  free(orig_buf);
  memset(mut, 0, sizeof mut);  /* wipe secret from our stack ASAP */
  if (rc != 0) {
    vlog("staging: sp_build_launcher failed rc=%d", rc);
    return;
  }
  if (write_whole_file_atomic(dstlauncher, patched, patched_sz) != 0) {
    memset(patched, 0, patched_sz);
    free(patched);
    vlog("staging: failed to write %s", dstlauncher);
    return;
  }
  memset(patched, 0, patched_sz);  /* wipe token-bearing buffer */
  free(patched);

  /* Flip-byte sanity check through the overlay's own copy. */
  int fd = open(dstlauncher, O_RDONLY);
  unsigned char b = 0;
  int flip_ok = (fd >= 0 && lseek(fd, PATCH_OFF, SEEK_SET) == (off_t)PATCH_OFF &&
                 read(fd, &b, 1) == 1 && b == PATCH_BYTE);
  if (fd >= 0) close(fd);
  if (!flip_ok) {
    vlog("staging: patched launcher.js flip-byte verify FAILED");
    return;
  }

  /* Regenerate Metrics.js from the harvested original. */
  orig_buf = NULL; orig_sz = 0;
  if (read_whole_file(ORIG_METRICS, &orig_buf, &orig_sz) != 0) {
    vlog("staging: failed to read %s", ORIG_METRICS);
    return;
  }
  patched = NULL; patched_sz = 0;
  rc = sp_build_metrics(orig_buf, orig_sz, &patched, &patched_sz);
  free(orig_buf);
  if (rc != 0) {
    vlog("staging: sp_build_metrics failed rc=%d", rc);
    return;
  }
  if (write_whole_file_atomic(dstmetrics, patched, patched_sz) != 0) {
    free(patched);
    vlog("staging: failed to write %s", dstmetrics);
    return;
  }
  free(patched);
  if (file_size(dstmetrics) != METRICS_SIZE) {
    vlog("staging: patched Metrics.js size %lld != expected %lld",
         (long long)file_size(dstmetrics), (long long)METRICS_SIZE);
    return;
  }
  vlog("staging: Metrics.js crash guard applied");

  fd = open(STAGE_MARKER, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd >= 0) {
    const char *done = "patched\n";
    ssize_t w = write(fd, done, strlen(done));
    (void)w;
    close(fd);
  }
  vlog("staging done, flip byte OK");
}

/* ---- mount / unmount (BackPork iovec recipe) -------------------------- */

static int
nmount_nullfs(const char *from, const char *fspath, int flags) {
  const char *kf = "fstype";
  const char *vt = "nullfs";
  const char *kfr = "from";
  const char *kfp = "fspath";
  struct iovec iov[] = {
    { (void *)kf,     strlen(kf) + 1 },
    { (void *)vt,     strlen(vt) + 1 },
    { (void *)kfr,    strlen(kfr) + 1 },
    { (void *)from,   strlen(from) + 1 },
    { (void *)kfp,    strlen(kfp) + 1 },
    { (void *)fspath, strlen(fspath) + 1 },
  };
  return nmount(iov, (unsigned)(sizeof iov / sizeof iov[0]), flags);
}

/* caller holds g_lock.
 * returns  0 if THIS call established a tracked mount (freshly nmounted, or an
 *            overlay already on app0 adopted) -> caller must arm watch_exit;
 *          1 if the overlay was already tracked for this sb (nothing to do);
 *         -1 on failure (nothing mounted / not usable). */
static int
try_mount_locked(const char *sb) {
  char app0[1216];
  snprintf(app0, sizeof app0, "%s/app0", sb);

  if (g_mounted && strcmp(g_mounted_sb, sb) == 0) {
    return 1;
  }
  if (!overlay_complete()) {
    return -1;
  }
  if (!is_dir(app0)) {
    return -1;
  }

  /* Adopt an overlay already mounted here (e.g. left by a previous watcher
   * instance after a payload reload) rather than stacking a second nullfs
   * layer -- stacking leaves a layer behind at exit, which crashes ShellCore. */
  if (overlay_mounted_on(sb)) {
    if (sandbox_shows_patch(sb)) {
      g_mounted = 1;
      snprintf(g_mounted_sb, sizeof g_mounted_sb, "%s", sb);
      vlog("mount: adopted existing overlay at %s", app0);
      return 0;
    }
    vlog("mount: %s already carries a non-patch overlay; not stacking", app0);
    return -1;
  }

  errno = 0;
  int r = nmount_nullfs(OVERLAY, app0, 0);
  int e = errno;
  vlog("mount attempt -> nmount nullfs %s over %s ret=%d errno=%d",
       OVERLAY, app0, r, e);
  if (r != 0) {
    return -1;
  }
  if (!sandbox_shows_patch(sb)) {
    vlog("mount: nmount ok but patched byte NOT visible; backing out");
    errno = 0;
    int u = unmount(app0, MNT_FORCE);
    vlog("mount: rollback unmount(%s) ret=%d errno=%d", app0, u, errno);
    return -1;
  }

  g_mounted = 1;
  snprintf(g_mounted_sb, sizeof g_mounted_sb, "%s", sb);
  vlog("mount verified byte 0x%02x at %s", PATCH_BYTE, app0);
  return 0;
}

/* Pop every OVERLAY layer stacked on <sb>/app0. Never touches app0 once our
 * overlay is gone (so the stock app0 is never force-unmounted). Returns 0 if
 * app0 is clear of our overlay afterwards, -1 if it still appears. The caller
 * holds g_lock; this is the time-critical teardown that must beat ShellCore's
 * ProcessTerm, so it does not log inside the loop. */
static int
do_unmount(const char *sb) {
  char app0[1216];
  snprintf(app0, sizeof app0, "%s/app0", sb);

  for (int i = 0; i < 16; i++) {
    if (!overlay_mounted_on(sb)) {
      vlog("unmount %s -> clear", app0);
      return 0;
    }
    errno = 0;
    if (unmount(app0, MNT_FORCE) != 0) {
      /* transient (EBUSY/EINTR): brief pause, then re-check and retry */
      struct timespec ts = { 0, 10 * 1000 * 1000 };
      nanosleep(&ts, NULL);
    }
  }
  int still = overlay_mounted_on(sb);
  vlog("unmount %s -> %s", app0, still ? "STILL MOUNTED after retries" : "clear");
  return still ? -1 : 0;
}

/* getfsstat snapshot: returns count (>=0), fills *out (caller frees) */
static int
snapshot_mounts(struct statfs **out) {
  int count;
  long bytes;
  struct statfs *buf;

  *out = NULL;
  count = getfsstat(NULL, 0, MNT_NOWAIT);
  if (count <= 0) {
    return count;
  }
  bytes = (long)((size_t)count * sizeof(struct statfs));
  buf = (struct statfs *)malloc((size_t)bytes);
  if (!buf) {
    return -1;
  }
  count = getfsstat(buf, bytes, MNT_NOWAIT);
  if (count < 0) {
    free(buf);
    return -1;
  }
  *out = buf;
  return count;
}

/* On startup: if our overlay is mounted on a PPSA03622 app0 but no live
 * PPSA03622 process exists, force-unmount it (stale-mount cleanup). */
static void
cleanup_stale_mounts(void) {
  if (find_app_pid() > 0) {
    return; /* app is running; any mount is legitimately in use */
  }
  struct statfs *m = NULL;
  int n = snapshot_mounts(&m);
  for (int i = 0; i < n; i++) {
    if (strcmp(m[i].f_mntfromname, OVERLAY) != 0) {
      continue;
    }
    if (strncmp(m[i].f_mntonname, SANDBOX_ROOT "/" TITLE "_",
                strlen(SANDBOX_ROOT "/" TITLE "_")) != 0) {
      continue;
    }
    vlog("startup: found stale overlay, unmounting %s", m[i].f_mntonname);
    errno = 0;
    int u = unmount(m[i].f_mntonname, MNT_FORCE);
    vlog("startup: unmount %s ret=%d errno=%d", m[i].f_mntonname, u, errno);
  }
  free(m);
}

/* ---- process list via sysctl ------------------------------------------ */

/* find the first process whose ki_comm equals name (not ourselves) */
static pid_t
find_pid(const char *name) {
  int mib[3] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC };
  size_t len = 0;
  pid_t self = getpid();
  pid_t found = -1;

  if (sysctl(mib, 3, NULL, &len, NULL, 0) != 0 || len == 0) {
    return -1;
  }
  char *buf = (char *)malloc(len);
  if (!buf) {
    return -1;
  }
  if (sysctl(mib, 3, buf, &len, NULL, 0) != 0) {
    free(buf);
    return -1;
  }

  size_t off = 0;
  size_t nlen = strlen(name);
  while (off + KI_OFF_COMM + 20 <= len) {
    char *rec = buf + off;
    int ksize = *(int *)(rec + KI_OFF_STRUCTSIZE);
    if (ksize <= 0) {
      break;
    }
    pid_t pid = *(int *)(rec + KI_OFF_PID);
    const char *comm = rec + KI_OFF_COMM;
    if (pid != self && strncmp(comm, name, nlen) == 0 && comm[nlen] == '\0') {
      found = pid;
      break;
    }
    off += (size_t)ksize;
  }
  free(buf);
  return found;
}

/* is a pid still alive? */
static int
proc_alive(pid_t pid) {
  if (pid <= 0) {
    return 0;
  }
  if (kill(pid, 0) == 0) {
    return 1;
  }
  return (errno != ESRCH);   /* EPERM etc. => still exists */
}

/* scan all processes and return the first whose title id is TITLE, else -1 */
static pid_t
find_app_pid(void) {
  int mib[3] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC };
  size_t len = 0;
  pid_t found = -1;

  if (sysctl(mib, 3, NULL, &len, NULL, 0) != 0 || len == 0) {
    return -1;
  }
  char *buf = (char *)malloc(len);
  if (!buf) {
    return -1;
  }
  if (sysctl(mib, 3, buf, &len, NULL, 0) != 0) {
    free(buf);
    return -1;
  }

  size_t off = 0;
  while (off + KI_OFF_PID + 4 <= len) {
    char *rec = buf + off;
    int ksize = *(int *)(rec + KI_OFF_STRUCTSIZE);
    if (ksize <= 0) {
      break;
    }
    pid_t pid = *(int *)(rec + KI_OFF_PID);
    if (pid > 1) {
      app_info_t info;
      memset(&info, 0, sizeof info);
      if (sceKernelGetAppInfo(pid, &info) == 0) {
        char tid[16];
        memset(tid, 0, sizeof tid);
        memcpy(tid, info.title_id, 9);
        if (strncmp(tid, TITLE, 9) == 0) {
          found = pid;
          break;
        }
      }
    }
    off += (size_t)ksize;
  }
  free(buf);
  return found;
}

/* kill every other instance of ourselves, so only one watcher remains */
static void
kill_previous(void) {
  for (int round = 0; round < 10; round++) {
    pid_t p = find_pid(PAYLOAD_NAME);
    if (p <= 0) {
      return;
    }
    vlog("single-instance: killing previous %s pid %d", PAYLOAD_NAME, p);
    kill(p, SIGKILL);
    struct timespec ts = { 0, 200 * 1000 * 1000 };
    nanosleep(&ts, NULL);
  }
}

static void
rename_self(void) {
  syscall(SYS_thr_set_name, (long)-1, PAYLOAD_NAME);
}

/* ---- teardown watcher ------------------------------------------------- */

typedef struct {
  pid_t pid;
  char  sb[1024];
} exit_args_t;

static void *
watch_exit(void *arg) {
  exit_args_t *a = (exit_args_t *)arg;
  pid_t pid = a->pid;
  char sb[1024];
  snprintf(sb, sizeof sb, "%s", a->sb);
  free(a);

  int kq = kqueue();
  if (kq >= 0) {
    struct kevent kev;
    EV_SET(&kev, pid, EVFILT_PROC, EV_ADD | EV_ENABLE, NOTE_EXIT, 0, NULL);
    if (kevent(kq, &kev, 1, NULL, 0, NULL) < 0) {
      close(kq);
      kq = -1;
    }
  }

  for (;;) {
    /* check liveness FIRST: if the pid is already dead at arm time, tear down
     * immediately instead of burning the whole margin on a wait. */
    if (kill(pid, 0) != 0 && errno == ESRCH) {
      break;
    }
    if (kq >= 0) {
      struct kevent ev;
      struct timespec ts = { 2, 0 };
      int n = kevent(kq, NULL, 0, &ev, 1, &ts);
      if (n > 0 && (ev.fflags & NOTE_EXIT)) {
        break;
      }
    } else {
      struct timespec ts = { 0, 50 * 1000 * 1000 }; /* 50 ms */
      nanosleep(&ts, NULL);
    }
  }
  if (kq >= 0) {
    close(kq);
  }

  /* Time-critical: unmount FIRST (must beat ShellCore's ProcessTerm), log
   * after. Only act if THIS pid is the one the tracked mount serves, so a
   * stale/duplicate watcher never tears down a mount serving a live app. */
  pthread_mutex_lock(&g_lock);
  int ours = (g_mounted && g_app_pid == pid && strcmp(g_mounted_sb, sb) == 0);
  if (ours) {
    do_unmount(sb);
    g_mounted = 0;
    g_mounted_sb[0] = '\0';
    g_app_pid = -1;
  }
  pthread_mutex_unlock(&g_lock);
  if (ours) {
    vlog("app process gone (pid %d) -> torn down (kqueue NOTE_EXIT)", pid);
  }
  return NULL;
}

/* returns 0 if the exit watcher was armed; -1 on failure (the caller must
 * then unmount immediately, since nothing would tear the mount down). */
static int
spawn_watch_exit(pid_t pid, const char *sb) {
  exit_args_t *a = (exit_args_t *)malloc(sizeof *a);
  if (!a) {
    return -1;
  }
  a->pid = pid;
  snprintf(a->sb, sizeof a->sb, "%s", sb);

  pthread_t th;
  if (pthread_create(&th, NULL, watch_exit, a) != 0) {
    free(a);
    return -1;
  }
  pthread_detach(th);
  return 0;
}

/* Tear the overlay down right now (used when arming the exit watcher failed,
 * so a mount is never left with no teardown path). Takes g_lock itself. */
static void
force_unmount_now(const char *sb) {
  pthread_mutex_lock(&g_lock);
  if (g_mounted && strcmp(g_mounted_sb, sb) == 0) {
    do_unmount(sb);
    g_mounted = 0;
    g_mounted_sb[0] = '\0';
    g_app_pid = -1;
  }
  pthread_mutex_unlock(&g_lock);
}

/* ---- launch handling (shared by kqueue + poll) ----------------------- */

/* Mount if the overlay is ready. Caller may pass app_pid<=0 (poll path). */
static void
handle_launch(pid_t app_pid, const char *why) {
  char sb[1024];

  /* short readiness spin: wait for the sandbox/app0 to appear */
  for (int i = 0; i < 400; i++) {
    char tmp[1088];
    if (resolve_sb(sb, sizeof sb) == 0) {
      snprintf(tmp, sizeof tmp, "%s/app0", sb);
      if (is_dir(tmp)) {
        break;
      }
    }
    struct timespec ts = { 0, 5 * 1000 * 1000 };
    nanosleep(&ts, NULL);
  }
  if (resolve_sb(sb, sizeof sb) != 0) {
    return;
  }

  pthread_mutex_lock(&g_lock);
  if (!overlay_complete()) {
    pthread_mutex_unlock(&g_lock);
    vlog("launch (%s): overlay not staged yet; this run is unpatched "
         "(will stage while app runs)", why);
    return;
  }
  /* never mount the instance we staged for this run: it already read the stock
   * launcher.js, so a late mount can't patch it and only adds crash surface. */
  if (app_pid > 0 && app_pid == g_no_mount_pid) {
    pthread_mutex_unlock(&g_lock);
    return;
  }
  int fresh = (try_mount_locked(sb) == 0);
  if (fresh && app_pid > 0) {
    g_app_pid = app_pid;
  }
  pthread_mutex_unlock(&g_lock);

  /* arm the fast exit-teardown only when WE established the mount; if arming
   * fails, unmount now so the overlay is never left for ShellCore to trip on. */
  if (fresh && app_pid > 0) {
    if (spawn_watch_exit(app_pid, sb) != 0) {
      vlog("launch (%s): watch_exit arm FAILED; unmounting now (safety)", why);
      force_unmount_now(sb);
    } else {
      notify("ps5apple: patch active - sign in with your Apple ID.");
    }
  }
}

/* ---- kqueue watcher over SceSysCore (early launch detector) ----------- */

static void
on_exec(pid_t pid) {
  app_info_t info;
  memset(&info, 0, sizeof info);

  if (sceKernelGetAppInfo(pid, &info) != 0) {
    return; /* can't identify it -> not our title; ignore */
  }
  char tid[16];
  memset(tid, 0, sizeof tid);
  memcpy(tid, info.title_id, 9);
  if (strncmp(tid, TITLE, 9) != 0) {
    return; /* a different title launched; ignore */
  }
  vlog("launch detected pid=%d title=%s (kqueue)", pid, tid);
  handle_launch(pid, "kqueue");
}

static void *
kqueue_thread(void *arg) {
  (void)arg;
  for (;;) {
    pid_t sc = find_pid("SceSysCore.elf");
    if (sc <= 0) {
      struct timespec ts = { 1, 0 };
      nanosleep(&ts, NULL);
      continue;
    }

    int kq = kqueue();
    if (kq < 0) {
      vlog("kqueue: kqueue() failed errno=%d; retrying", errno);
      struct timespec ts = { 1, 0 };
      nanosleep(&ts, NULL);
      continue;
    }
    struct kevent kev;
    EV_SET(&kev, sc, EVFILT_PROC, EV_ADD | EV_ENABLE | EV_CLEAR,
           NOTE_FORK | NOTE_EXEC | NOTE_TRACK, 0, NULL);
    if (kevent(kq, &kev, 1, NULL, 0, NULL) < 0) {
      vlog("kqueue: EV_ADD on SceSysCore pid %d failed errno=%d; retrying",
           sc, errno);
      close(kq);
      struct timespec ts = { 1, 0 };
      nanosleep(&ts, NULL);
      continue;
    }
    vlog("kqueue: watching SceSysCore pid %d", sc);

    for (;;) {
      struct kevent ev;
      struct timespec ts = { 5, 0 };
      int n = kevent(kq, NULL, 0, &ev, 1, &ts);
      if (n < 0) {
        if (errno == EINTR) {
          continue;
        }
        vlog("kqueue: kevent error errno=%d; re-acquiring", errno);
        break;
      }
      if (n == 0) {
        if (kill(sc, 0) != 0 && errno == ESRCH) {
          vlog("kqueue: SceSysCore pid %d gone; re-acquiring", sc);
          break;
        }
        continue;
      }
      if (ev.fflags & NOTE_EXEC) {
        on_exec((pid_t)ev.ident);
      } else if (ev.fflags & NOTE_CHILD) {
        continue; /* new child with no exec yet; kernel auto-tracks it */
      }
    }
    close(kq);
    struct timespec ts = { 1, 0 };
    nanosleep(&ts, NULL);
  }
  return NULL;
}

static void
start_kqueue_once(void) {
  if (g_kq_started) {
    return;
  }
  pthread_t th;
  if (pthread_create(&th, NULL, kqueue_thread, NULL) == 0) {
    g_kq_started = 1;   /* only latch on success, so a failed start can retry */
    pthread_detach(th);
    vlog("kqueue thread started (early NOTE_EXEC detection)");
  } else {
    vlog("WARNING: could not start kqueue thread this tick; poll loop only");
  }
}

/* ---- hands-off first run (auto close + relaunch) ----------------------
 * The first launch after install only STAGES the overlay; that run already
 * read the stock launcher.js and stays unpatched. Instead of asking the user
 * to close and reopen Apple Music, close it and relaunch it here.
 *
 * Why closing the staging run is safe: it is never mounted (g_no_mount_pid
 * keeps both launch paths off it), so there is no overlay on its app0 for
 * ShellCore's ProcessTerm to trip on. The guards below re-prove that right
 * before the close, and this code never mounts or unmounts anything itself:
 * the relaunched process is an ordinary launch, mounted and NOTE_EXIT-armed
 * by the existing kqueue/poll path. A run that HAS an overlay mounted is
 * never auto-closed (normal patched runs never reach the staging branch). */

typedef struct {
  pid_t    pid;      /* the staging run: the only pid this ever targets */
  uint32_t app_id;
  char     sb[1024];
} ar_args_t;

static long long
now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static void
sleep_ms(long long ms) {
  if (ms <= 0) {
    return;
  }
  struct timespec ts = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000 * 1000 };
  nanosleep(&ts, NULL);
}

/* budget for one step: its own cap, clipped to what is left of the deadline */
static long long
ar_budget(long long deadline, long long cap) {
  long long left = deadline - now_ms();
  if (left < 0) {
    left = 0;
  }
  return (left < cap) ? left : cap;
}

/* 1 if pid is a live process of our title; *app_id receives its app id */
static int
pid_is_title(pid_t pid, uint32_t *app_id) {
  app_info_t info;
  memset(&info, 0, sizeof info);
  if (pid <= 0 || sceKernelGetAppInfo(pid, &info) != 0) {
    return 0;
  }
  if (strncmp(info.title_id, TITLE, 9) != 0) {
    return 0;
  }
  *app_id = info.app_id;
  return 1;
}

/* 1 if OUR overlay is mounted anywhere at all (any sandbox, any index) */
static int
overlay_mounted_anywhere(void) {
  struct statfs *m = NULL;
  int n = snapshot_mounts(&m);
  int found = 0;
  for (int i = 0; i < n; i++) {
    if (strcmp(m[i].f_mntfromname, OVERLAY) == 0) {
      found = 1;
      break;
    }
  }
  free(m);
  return found;
}

/* Derive the auto-restart marker key from the current seed.
 * key = first 16 hex chars of sha256(mut). Returns 0 on success; on failure,
 * out[0] is '\0'. Wipes the mut from local stack before returning. */
#define AR_KEY_LEN 16
static int
seed_short_key(char out[AR_KEY_LEN + 1]) {
  char mut[SP_MUT_MAX + 1];
  char sf[SP_STOREFRONT_MAX + 1];
  char uid[SP_USERID_MAX + 1];
  char ca[SP_CAPTURED_AT_MAX + 1];
  out[0] = '\0';
  if (sp_load_seed(SEED_PATH, mut, sf, uid, ca) != 0) {
    return -1;
  }
  uint8_t h[32];
  amp_sha256_ctx c;
  amp_sha256_init(&c);
  amp_sha256_update(&c, mut, strlen(mut));
  amp_sha256_final(&c, h);
  memset(mut, 0, sizeof mut);  /* wipe secret before returning */
  for (int i = 0; i < AR_KEY_LEN / 2; i++) {
    static const char hex[] = "0123456789abcdef";
    out[i * 2]     = hex[(h[i] >> 4) & 0xf];
    out[i * 2 + 1] = hex[h[i] & 0xf];
  }
  out[AR_KEY_LEN] = '\0';
  return 0;
}

/* 1 if the marker records an auto-restart already done for THIS SEED */
static int
ar_marker_current(void) {
  char want[AR_KEY_LEN + 1];
  if (seed_short_key(want) != 0) {
    return 0;
  }
  char buf[AR_KEY_LEN];
  int fd = open(AUTORESTART_MARKER, O_RDONLY);
  if (fd < 0) {
    return 0;
  }
  ssize_t r = read(fd, buf, AR_KEY_LEN);
  close(fd);
  return r == (ssize_t)AR_KEY_LEN && memcmp(buf, want, AR_KEY_LEN) == 0;
}

/* 0 if the marker is durably written, -1 otherwise */
static int
ar_write_marker(void) {
  char key[AR_KEY_LEN + 1];
  if (seed_short_key(key) != 0) {
    return -1;
  }
  char line[AR_KEY_LEN + 2];
  memcpy(line, key, AR_KEY_LEN);
  line[AR_KEY_LEN] = '\n';
  line[AR_KEY_LEN + 1] = '\0';
  size_t len = AR_KEY_LEN + 1;  /* key + newline, no NUL */
  int fd = open(AUTORESTART_MARKER, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0) {
    return -1;
  }
  ssize_t w = write(fd, line, len);
  int c = close(fd);
  return (w == (ssize_t)len && c == 0) ? 0 : -1;
}

/* G0 (minus the in-memory latch): feature on, not opted out, not done yet */
static int
ar_enabled(void) {
  if (!AUTO_RESTART) {
    return 0;
  }
  if (path_exists(AUTORESTART_DISABLE)) {
    return 0;
  }
  return !ar_marker_current();
}

/* G2/G3/G4: 1 only if it is safe to close <pid> right now -- it is still the
 * live, never-mounted staging run of our title and no overlay is mounted on
 * its app0 (statfs) or anywhere else. Takes g_lock briefly; no blocking calls
 * are made while it is held. */
static int
ar_safe_to_close(pid_t pid, uint32_t app_id, const char *sb) {
  pthread_mutex_lock(&g_lock);
  int ok = (g_mounted == 0 && g_no_mount_pid == pid);
  pthread_mutex_unlock(&g_lock);
  if (!ok) {
    return 0;
  }
  if (overlay_mounted_on(sb) || overlay_mounted_anywhere()) {
    return 0;
  }
  /* same pid AND same app id: rules out a recycled pid */
  uint32_t id = 0;
  if (!proc_alive(pid) || !pid_is_title(pid, &id) || id != app_id) {
    return 0;
  }
  return 1;
}

/* wait up to ms for pid to exit; 1 if it is gone */
static int
ar_wait_dead(pid_t pid, long long ms) {
  long long end = now_ms() + ms;
  for (;;) {
    if (!proc_alive(pid)) {
      return 1;
    }
    if (now_ms() >= end) {
      return 0;
    }
    sleep_ms(100);
  }
}

/* One-shot, detached. Holds g_lock only for scalar reads/writes, never across
 * a sleep, a kill/launch call, or notify(). */
static void *
autorestart_thread(void *arg) {
  ar_args_t *a = (ar_args_t *)arg;
  pid_t pid = a->pid;
  uint32_t app_id = a->app_id;
  char sb[1024];
  snprintf(sb, sizeof sb, "%s", a->sb);
  free(a);

  long long deadline = now_ms() + AR_TOTAL_MS;

  vlog("autorestart: begin (staging pid %d, app_id 0x%08x)", (int)pid,
       (unsigned)app_id);
  notify("ps5apple: patch ready - restarting Apple Music...");
  sleep_ms(AR_PRECLOSE_MS);

  /* 1. re-check the guards immediately before the close */
  if (!ar_safe_to_close(pid, app_id, sb)) {
    if (!proc_alive(pid)) {
      vlog("autorestart: staging pid %d already exited; not relaunching",
           (int)pid);
      notify(AR_TOAST_OPEN);
    } else {
      vlog("autorestart: guards no longer hold for pid %d; manual flow",
           (int)pid);
      notify(AR_TOAST_MANUAL);
    }
    return NULL;
  }

  /* 2. CLOSE. The marker goes down FIRST so a crash or reload from here on can
   * never lead to a second automatic close for this build. */
  if (ar_write_marker() != 0) {
    vlog("autorestart: cannot write %s (errno=%d); manual flow",
         AUTORESTART_MARKER, errno);
    notify(AR_TOAST_MANUAL);
    return NULL;
  }
  int kr = sceLncUtilKillApp(app_id);
  vlog("autorestart: sceLncUtilKillApp(0x%08x) ret=0x%08x", (unsigned)app_id,
       (unsigned)kr);
  int dead = (kr == 0)
           ? ar_wait_dead(pid, ar_budget(deadline, AR_KILL_WAIT_MS))
           : !proc_alive(pid);
  if (!dead && AUTO_RESTART_SIGKILL_FALLBACK &&
      ar_safe_to_close(pid, app_id, sb)) {
    vlog("autorestart: LNC close did not end pid %d; SIGKILL fallback",
         (int)pid);
    kill(pid, SIGKILL);
    dead = ar_wait_dead(pid, ar_budget(deadline, AR_KILL_WAIT_MS));
  }
  if (!dead) {
    vlog("autorestart: pid %d still alive after close; manual flow", (int)pid);
    notify(AR_TOAST_MANUAL);
    return NULL;
  }
  vlog("autorestart: staging pid %d exited", (int)pid);

  /* 4. the staging run is confirmed dead: drop the no-mount guard so the
   * relaunch is not blocked from mounting if the pid number is reused. */
  pthread_mutex_lock(&g_lock);
  if (g_no_mount_pid == pid) {
    g_no_mount_pid = -1;
  }
  pthread_mutex_unlock(&g_lock);

  /* 3. WAIT_GONE. The process being dead is not enough: ShellCore is still
   * tearing its sandbox down. Relaunching now could have the launch path
   * resolve and mount onto that dying sandbox, i.e. a mount racing
   * ProcessTerm -- the exact console-crash condition. So relaunch only after
   * no PPSA03622 sandbox has existed for several consecutive checks, plus a
   * settle delay. On timeout, do NOT relaunch. */
  long long gone_end = now_ms() + ar_budget(deadline, AR_GONE_WAIT_MS);
  int stable = 0;
  while (stable < AR_GONE_STABLE && now_ms() < gone_end) {
    stable = sandbox_exists() ? 0 : stable + 1;
    if (stable < AR_GONE_STABLE) {
      sleep_ms(200);
    }
  }
  if (stable < AR_GONE_STABLE) {
    pid_t np = find_app_pid();
    if (np > 0 && np != pid) {
      vlog("autorestart: app reopened by hand (pid %d); done", (int)np);
    } else {
      vlog("autorestart: sandbox still present after %d ms; not relaunching",
           AR_GONE_WAIT_MS);
      notify(AR_TOAST_OPEN);
    }
    return NULL;
  }
  sleep_ms(AR_SETTLE_MS);

  /* 5. LAUNCH. Retry only while nothing of the title exists yet, so a launch
   * that is merely slow to appear is never doubled. */
  int launched = 0;
  for (int i = 0; i < AR_LAUNCH_TRIES && !launched; i++) {
    if (i > 0) {
      sleep_ms(ar_budget(deadline, AR_LAUNCH_RETRY_MS));
      if (sandbox_exists()) {
        vlog("autorestart: title is coming up; not retrying the launch");
        launched = 1;
        break;
      }
    }
    /* the launch context must carry the real foreground user; never launch
     * with user_id 0 */
    app_launch_ctx_t ctx = {0};
    char *argv[1] = {NULL};
    uint32_t uid = 0;
    int ur = sceUserServiceGetForegroundUser(&uid);
    if (ur != 0 || uid == 0) {
      vlog("autorestart: sceUserServiceGetForegroundUser ret=0x%08x uid=%u; "
           "not launching", (unsigned)ur, (unsigned)uid);
      break;
    }
    ctx.user_id = uid;
    int lr = sceSystemServiceLaunchApp(TITLE, argv, &ctx);
    vlog("autorestart: sceSystemServiceLaunchApp(%s) try %d uid=%u ret=0x%08x",
         TITLE, i + 1, (unsigned)uid, (unsigned)lr);
    /* on success the call returns the launched app's id (a positive int),
     * not 0; errors are negative (e.g. 0x80940005) */
    if (lr >= 0) {
      launched = 1;
    }
  }
  if (!launched && !sandbox_exists()) {
    vlog("autorestart: launch failed; manual open");
    notify(AR_TOAST_OPEN);
    return NULL;
  }

  /* 6. WAIT_UP. From here it is a normal launch: the kqueue/poll path mounts
   * it, arms NOTE_EXIT and posts the "patch active" toast. Nothing is mounted
   * or unmounted from this thread. */
  long long up_end = now_ms() + ar_budget(deadline, AR_UP_WAIT_MS);
  for (;;) {
    pid_t np = find_app_pid();
    if (np > 0 && np != pid) {
      vlog("autorestart: relaunched as pid %d; handing over to the launch path",
           (int)np);
      return NULL;
    }
    if (now_ms() >= up_end) {
      break;
    }
    sleep_ms(200);
  }
  vlog("autorestart: no new app process appeared; manual open");
  notify("ps5apple: open Apple Music to sign in.");
  return NULL;
}

/* Called from the poll loop right after a successful first-run staging of
 * <pid>'s sandbox. Either starts the one-shot auto-restart or posts the toast
 * for the manual flow. Must be called WITHOUT g_lock held. */
static void
autorestart_or_prompt(pid_t pid, const char *sb) {
  /* G0: off / opted out / already done for this build -> old manual flow */
  if (!ar_enabled()) {
    notify("ps5apple: patch ready. CLOSE Apple Music, then open it "
           "again to sign in.");
    return;
  }

  /* G2: the user closed the app while we staged -> never auto-launch */
  if (!proc_alive(pid)) {
    vlog("autorestart: app exited during staging; not relaunching");
    notify(AR_TOAST_OPEN);
    return;
  }

  /* G1 (staged this tick) + app id of the staging run */
  uint32_t app_id = 0;
  if (!overlay_complete() || !pid_is_title(pid, &app_id) || app_id == 0) {
    vlog("autorestart: cannot identify staging pid %d; manual flow", (int)pid);
    notify(AR_TOAST_MANUAL);
    return;
  }

  /* G4: statfs hard check, outside the lock */
  int clear = !overlay_mounted_on(sb) && !overlay_mounted_anywhere();

  ar_args_t *a = (ar_args_t *)malloc(sizeof *a);
  if (a) {
    a->pid = pid;
    a->app_id = app_id;
    snprintf(a->sb, sizeof a->sb, "%s", sb);
  }

  /* G0 latch + G2 + G3 under the lock; the latch is taken here, before the
   * thread exists, so there is at most one auto-restart per watcher process */
  pthread_mutex_lock(&g_lock);
  int go = (a != NULL && clear && !g_ar_used && g_mounted == 0 &&
            g_no_mount_pid == pid);
  if (go) {
    g_ar_used = 1;
  }
  pthread_mutex_unlock(&g_lock);

  if (go) {
    pthread_t th;
    if (pthread_create(&th, NULL, autorestart_thread, a) == 0) {
      pthread_detach(th);
      return;
    }
    vlog("autorestart: pthread_create failed; manual flow");
  } else {
    vlog("autorestart: guards not met for pid %d; manual flow", (int)pid);
  }
  free(a);
  notify(AR_TOAST_MANUAL);
}

/* Put the setup wizard on the TV in the PS5 system browser. Used on first run
 * (no token yet) so the owner sees the big QR + live status on-screen instead
 * of having to find the LAN URL by hand. Backgrounds the foreground app; it
 * never touches the overlay/mount path, so it adds no teardown surface. */
static void
launch_wizard_on_tv(void) {
  if (g_lan_ip[0] == '\0') {
    vlog("wizard: LAN IP unknown; not opening system browser");
    return;
  }
  char url[96];
  snprintf(url, sizeof url, "http://%s:%d/wizard", g_lan_ip, HTTP_PORT);
  int r = sceSystemServiceLaunchWebBrowser(url, 0);
  vlog("wizard: sceSystemServiceLaunchWebBrowser(%s) ret=0x%08x", url,
       (unsigned)r);
}

/* Put the diagnostics page on the TV (once per payload load) so, after a patch
 * failure, the owner sees the report + QR without finding the URL by hand.
 * Never touches the overlay/mount path. */
static void
launch_diag_on_tv(void) {
  if (g_diag_opened || g_lan_ip[0] == '\0') {
    return;
  }
  g_diag_opened = 1;
  char url[96];
  snprintf(url, sizeof url, "http://%s:%d/diagnostics", g_lan_ip, HTTP_PORT);
  int r = sceSystemServiceLaunchWebBrowser(url, 0);
  vlog("diag: sceSystemServiceLaunchWebBrowser(%s) ret=0x%08x", url,
       (unsigned)r);
}

/* ---- diagnostic report (privacy-scrubbed; see diag.c) ----------------- */

static void
sha_hex_mem(const uint8_t *b, size_t n, char out[65]) {
  amp_sha256_ctx c;
  uint8_t d[32];
  static const char H[] = "0123456789abcdef";
  amp_sha256_init(&c);
  amp_sha256_update(&c, b, n);
  amp_sha256_final(&c, d);
  for (int i = 0; i < 32; i++) {
    out[i * 2] = H[d[i] >> 4];
    out[i * 2 + 1] = H[d[i] & 15];
  }
  out[64] = '\0';
}

/* Read a whole file into a fresh buffer (<= cap). Caller frees. NULL on any
 * error or oversize. */
static uint8_t *
read_file_alloc(const char *path, size_t cap, size_t *outsz) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    return NULL;
  }
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size <= 0 || (uint64_t)st.st_size > cap) {
    close(fd);
    return NULL;
  }
  size_t sz = (size_t)st.st_size;
  uint8_t *buf = (uint8_t *)malloc(sz);
  if (!buf) {
    close(fd);
    return NULL;
  }
  size_t got = 0;
  while (got < sz) {
    ssize_t r = read(fd, buf + got, sz - got);
    if (r <= 0) {
      break;
    }
    got += (size_t)r;
  }
  close(fd);
  if (got != sz) {
    free(buf);
    return NULL;
  }
  *outsz = sz;
  return buf;
}

/* Gather facts and write the privacy-scrubbed diagnostic report to DIAG_LATEST
 * (atomic tmp+rename). `sb` is the app sandbox (may be NULL if the app is not
 * running); when present we read the installed launcher.js / Metrics.js to
 * fingerprint them and run the read-only anchor probe. Never writes a token:
 * diag_build() self-checks the result and refuses (stub) if anything leaks. */
static void
write_diag_report(const char *reason, const char *code, const char *sb) {
  diag_facts_t f;
  char fstype[32] = "unknown";
  char fw[8] = "unknown";
  uint32_t fwver = kernel_get_fw_version();
  uint8_t *lb = NULL, *mb = NULL;
  size_t lsz = 0, msz = 0;

  if (fwver) {
    snprintf(fw, sizeof fw, "%x.%02x", (fwver >> 24) & 0xff,
             (fwver >> 16) & 0xff);
  }

  memset(&f, 0, sizeof f);
  f.reason = reason;
  f.failure_code = code;
  f.payload_version = PS5APPLE_VERSION;
  f.title_id = TITLE;
  f.expected_launcher_sha256 = SP_LAUNCHER_ORIG_SHA;
  f.expected_launcher_size = (long long)SP_LAUNCHER_ORIG_SIZE;
  f.expected_metrics_size = (long long)SP_METRICS_ORIG_SIZE;
  f.fw = fw;
  f.app_version = "unknown";
  f.launcher_size = -1;
  f.metrics_size = -1;
  f.launcher_flip_byte = -1;
  f.launcher_src = "na";
  f.seed_mode = -1;
  f.seed_expired = -1;
  f.app0_fstype = fstype;

  int mounted = sb ? (overlay_mounted_on(sb) ? 1 : 0) : 0;
  if (sb) {
    char lpath[1216], mpath[1216], app0[1216];
    struct statfs stf;
    snprintf(lpath, sizeof lpath, "%s/app0/app/launcher.js", sb);
    snprintf(mpath, sizeof mpath, "%s/app0/app/Metrics.js", sb);
    lb = read_file_alloc(lpath, 4u * 1024 * 1024, &lsz);
    mb = read_file_alloc(mpath, 1u * 1024 * 1024, &msz);

    /* Metrics.js carries no owner data even when patched (only the null-guard),
     * so fingerprint it directly. */
    if (mb) {
      f.metrics_present = 1;
      f.metrics_size = (long long)msz;
      sha_hex_mem(mb, msz, f.metrics_sha);
    }

    /* The launcher at app0 may be OUR patched overlay, which carries the token
     * and the account UUID -- its SHA / size / offsets would be an account
     * correlator and a token-length oracle. NEVER fingerprint a patched
     * launcher. Detect patched-ness by the mount and by our own patched anchor
     * forms (reliable across app versions; a raw byte at a fixed offset is not,
     * since the offset is meaningless in a different build). On the normal
     * hash-gate case the installed launcher is an unknown STOCK build -- not
     * mounted, no patched anchors -- so it is fingerprinted as intended. */
    if (lb) {
      f.launcher_present = 1;
    }
    sp_probe_t lp;
    memset(&lp, 0, sizeof lp);
    if (lb) {
      sp_probe(lb, lsz, NULL, 0, &lp);
    }
    /* "We patched it" means OUR find-form anchor is GONE (we replaced the one
     * supportsFirstPartyAuth(){return!1} with ...!0), not merely that a !0 form
     * is present: the stock 01.000.035 bundle NATURALLY contains one
     * supportsFirstPartyAuth(){return!0} (a second, always-true instance), so
     * flip_patched_count is already 1 on an unpatched file. The reliable signal
     * is flip_count==0 (the find-form we replace is absent). Same for isSubscribed.
     * (Validated on hardware 2026-12-01: stock flip_count=1/flip_patched=1;
     * patched flip_count=0/flip_patched=2.) */
    int launcher_patched = mounted ||
        (lp.flip_count == 0 && lp.flip_patched_count > 0) ||
        (lp.issub_count == 0 && lp.issub_patched_count > 0) ||
        lp.diag_marker_count;

    /* INVARIANT: the SHA/size/flip/probe fields must all come from the SAME
     * buffer, and that buffer must be token-free (stock live, or the harvested
     * stock original). Never mix a probe of one buffer with a hash of another
     * -- R5 in diag.c is the backstop if this is ever violated. */
    if (lb && !launcher_patched) {
      /* stock (possibly unknown-version) launcher: safe to fingerprint */
      f.launcher_src = "live";
      f.launcher_size = (long long)lsz;
      sha_hex_mem(lb, lsz, f.launcher_sha);
      if (lsz > (size_t)PATCH_OFF) {
        f.launcher_flip_byte = lb[PATCH_OFF];
      }
      sp_probe(lb, lsz, mb, msz, &f.probe);
      f.have_probe = 1;
      f.launcher_diag_marker = (int)f.probe.diag_marker_count;
    } else {
      /* patched or unreadable live launcher: fall back to the stock harvested
       * original (token-free) if we have it; otherwise probe Metrics only. The
       * fingerprint_src marker tells triage this SHA is the harvested original,
       * not the live installed build. */
      size_t osz = 0;
      uint8_t *ob = read_file_alloc(ORIG_LAUNCHER, 4u * 1024 * 1024, &osz);
      if (ob) {
        f.launcher_present = 1;
        f.launcher_src = "harvested";
        f.launcher_size = (long long)osz;
        sha_hex_mem(ob, osz, f.launcher_sha);
        if (osz > (size_t)PATCH_OFF) {
          f.launcher_flip_byte = ob[PATCH_OFF];
        }
        sp_probe(ob, osz, mb, msz, &f.probe);
        f.have_probe = 1;
        f.launcher_diag_marker = (int)f.probe.diag_marker_count;
        /* wipe before free, for parity with lb (defensive; ob is stock) */
        { volatile uint8_t *v = (volatile uint8_t *)ob; size_t k = osz;
          while (k--) { *v++ = 0; } }
        free(ob);
      } else {
        f.launcher_src = "none";
        if (mb) {
          sp_probe(NULL, 0, mb, msz, &f.probe);
          f.have_probe = 1;
        }
      }
    }

    f.overlay_staged = overlay_complete() ? 1 : 0;
    f.app0_is_ours = mounted;
    snprintf(app0, sizeof app0, "%s/app0", sb);
    if (statfs(app0, &stf) == 0) {
      snprintf(fstype, sizeof fstype, "%s", stf.f_fstypename);
    }
  } else {
    f.overlay_staged = overlay_complete() ? 1 : 0;
  }

  f.seed_present = path_exists(SEED_PATH) ? 1 : 0;
  if (f.seed_present) {
    struct stat sst;
    char mut[SP_MUT_MAX + 1], sfb[SP_STOREFRONT_MAX + 1];
    char uidb[SP_USERID_MAX + 1], cab[SP_CAPTURED_AT_MAX + 1];
    if (stat(SEED_PATH, &sst) == 0) {
      f.seed_mode = (int)(sst.st_mode & 07777);
    }
    if (sp_load_seed(SEED_PATH, mut, sfb, uidb, cab) == 0 && mut[0]) {
      size_t ml = strlen(mut);
      f.seed_parse_ok = 1;
      f.seed_len_bucket = ml < 128 ? 1 : ml < 256 ? 2 : ml < 512 ? 3 : 4;
      f.seed_default_storefront = (strcmp(sfb, "143441-1,29") == 0) ? 1 : 0;
      f.seed_default_userid = (strcmp(uidb, "UserId_1") == 0) ? 1 : 0;
    }
    /* wipe the seed scratch (held the token) */
    { volatile char *v = (volatile char *)mut; size_t k = sizeof mut; while (k--) *v++ = 0; }
    { volatile char *v = (volatile char *)sfb; size_t k = sizeof sfb; while (k--) *v++ = 0; }
    { volatile char *v = (volatile char *)uidb; size_t k = sizeof uidb; while (k--) *v++ = 0; }
    { volatile char *v = (volatile char *)cab; size_t k = sizeof cab; while (k--) *v++ = 0; }
  }

  /* lb may be the patched launcher (token + account UUID); wipe before free. */
  if (lb) {
    volatile uint8_t *v = (volatile uint8_t *)lb;
    size_t k = lsz;
    while (k--) { *v++ = 0; }
    free(lb);
  }
  if (mb) {
    volatile uint8_t *v = (volatile uint8_t *)mb;
    size_t k = msz;
    while (k--) { *v++ = 0; }
    free(mb);
  }

  char report[DIAG_MAX];
  report[0] = '\0';
  int rc = diag_build(&f, SEED_PATH, report, sizeof report);
  if (rc <= 0) {
    vlog("diag: build/self-check refused (rc=%d); writing stub", rc);
  }
  size_t rlen = (rc > 0) ? (size_t)rc : strlen(report);

  mkdirs(DIAG_DIR);
  int wfd = open(DIAG_TMP, O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW | O_NONBLOCK,
                 0644);
  if (wfd < 0) {
    vlog("diag: cannot open %s (errno=%d)", DIAG_TMP, errno);
    return;
  }
  size_t wrote = 0;
  while (wrote < rlen) {
    ssize_t w = write(wfd, report + wrote, rlen - wrote);
    if (w <= 0) {
      break;
    }
    wrote += (size_t)w;
  }
  fsync(wfd);
  close(wfd);
  if (wrote != rlen || rename(DIAG_TMP, DIAG_LATEST) != 0) {
    vlog("diag: write/rename failed (wrote %zu/%zu errno=%d)", wrote, rlen,
         errno);
    unlink(DIAG_TMP);
    return;
  }
  vlog("diag: wrote %s (%zu bytes, reason=%s)", DIAG_LATEST, rlen, reason);
}

/* ---- resident poll loop (runs in main thread, never returns) ---------- */

static void
poll_loop(void) {
  time_t last_hb = 0;
  pid_t last_pid = -2;
  int last_alive = -1, last_staged = -1, last_mnt = -1;

  vlog("entering poll loop (resident); cadence %d ms", POLL_MS);

  for (;;) {
    pid_t cur_app = -1;
    int alive = 0;

    /* clear the no-mount guard once the instance we staged for has exited */
    pthread_mutex_lock(&g_lock);
    if (g_no_mount_pid > 0 && !proc_alive(g_no_mount_pid)) {
      g_no_mount_pid = -1;
    }
    int mounted0 = g_mounted;
    pid_t tracked0 = g_app_pid;
    pid_t nomount0 = g_no_mount_pid;
    char sb0[1024];
    snprintf(sb0, sizeof sb0, "%s", g_mounted_sb);
    pthread_mutex_unlock(&g_lock);

    if (mounted0) {
      /* invariant: a mount lives only while its app process lives. This is the
       * backup teardown; watch_exit's NOTE_EXIT path normally fires first. */
      cur_app = tracked0;
      alive = proc_alive(tracked0);
      if (!alive) {
        pthread_mutex_lock(&g_lock);
        if (g_mounted && g_app_pid == tracked0) {
          do_unmount(sb0);
          g_mounted = 0;
          g_mounted_sb[0] = '\0';
          g_app_pid = -1;
          pthread_mutex_unlock(&g_lock);
          vlog("app process gone (pid %d) -> unmounted %s (poll backup)",
               tracked0, sb0);
        } else {
          pthread_mutex_unlock(&g_lock);
        }
      }
    } else {
      /* Not mounted. If the overlay is not staged yet, stage it ONCE for this
       * app instance and do NOT mount this run: the app already read the stock
       * launcher.js, so a late mount can't patch it and only adds crash
       * surface. That run is unpatched but SAFE; the next launch is patched.
       * When the overlay IS staged (and this is not the staged-for instance),
       * mount and arm the fast NOTE_EXIT unmount so teardown beats ShellCore. */
      cur_app = find_app_pid();
      alive = (cur_app > 0);
      if (alive) {
        char sb[1024];
        if (resolve_sb(sb, sizeof sb) == 0) {
          /* First run, no token captured yet: the app can't be patched until
           * the owner seeds it. Put our setup wizard on the TV (once) so the
           * QR + live status are on-screen. Staging below still refuses safely
           * and posts the setup-URL toast as a fallback. */
          if (!overlay_complete() && !g_wizard_opened &&
              !path_exists(SEED_PATH)) {
            g_wizard_opened = 1;
            launch_wizard_on_tv();
          }
          /* Companion no-phone capture: while the wizard is up on the TV and
           * no seed has been written, poll the PS5's WebKit shell cookie jar
           * for an Apple `media-user-token`. If the owner taps "Sign in on
           * this TV" (wizard button -> music.apple.com in the same card) and
           * signs into their Apple ID, Apple's own set-cookie lands in the
           * shared shell jar via a nullfs/bind mount, and we can lift it
           * directly. If they use the phone path instead, this is a cheap
           * no-op (the poll finds nothing and loops). Guards: the phone flow
           * may have created seed.json between loop ticks; re-check here. */
          try_cookie_jar_mut();
          if (!overlay_complete()) {
            if (!g_stage_blocked && cur_app != nomount0) {
              pthread_mutex_lock(&g_lock);
              g_no_mount_pid = cur_app; /* stage once; never mount this run */
              pthread_mutex_unlock(&g_lock);
              notify("ps5apple: setting up patch (first run, ~15s). Please wait...");
              stage_overlay(sb);
              if (overlay_complete()) {
                /* first-run staging just finished: auto close + relaunch, or
                 * the manual close+reopen toast if that is off / not safe */
                autorestart_or_prompt(cur_app, sb);
              } else if (!g_stage_blocked) {
                write_diag_report("stage_io", "E_STAGE", sb);
                if (g_lan_ip[0]) {
                  notify("ps5apple: patch setup failed. Report: "
                         "http://%s:%d/diagnostics", g_lan_ip, HTTP_PORT);
                } else {
                  notify("ps5apple: patch setup failed - see log. Reload the "
                         "payload to retry.");
                }
                launch_diag_on_tv();
              }
            }
          } else if (cur_app != nomount0) {
            pthread_mutex_lock(&g_lock);
            int fresh = (try_mount_locked(sb) == 0);
            if (fresh) {
              g_app_pid = cur_app;
            }
            pthread_mutex_unlock(&g_lock);
            if (fresh) {
              if (spawn_watch_exit(cur_app, sb) != 0) {
                vlog("poll: watch_exit arm FAILED; unmounting now (safety)");
                force_unmount_now(sb);
              } else {
                notify("ps5apple: patch active - sign in with your Apple ID.");
              }
            }
          }
        }
      }
    }

    int staged = overlay_complete();
    pthread_mutex_lock(&g_lock);
    int mnt = g_mounted;
    pid_t hbpid = g_mounted ? g_app_pid : cur_app;
    pthread_mutex_unlock(&g_lock);

    /* heartbeat: on state change, or at least every HEARTBEAT_SEC */
    time_t now = time(NULL);
    if (hbpid != last_pid || alive != last_alive || staged != last_staged ||
        mnt != last_mnt || now - last_hb >= HEARTBEAT_SEC) {
      vlog("poll: app_pid=%d alive=%d staged=%d mounted=%d",
           (int)hbpid, alive, staged, mnt);
      last_hb = now;
      last_pid = hbpid;
      last_alive = alive;
      last_staged = staged;
      last_mnt = mnt;
    }

    /* start the early detector after we have proven the poll loop is alive */
    start_kqueue_once();

    struct timespec ts = { 0, POLL_MS * 1000 * 1000 };
    nanosleep(&ts, NULL);
  }
}

/* ---- entry ------------------------------------------------------------ */

/* ---- phone-first HTTP setup (owner-supplied token flow) --------------- */

/* Discover this console's primary LAN IPv4. Opens a UDP socket and `connect`s
 * it to a public address (no packet is sent on connect for SOCK_DGRAM, just a
 * route is chosen), reads the local peer back from getsockname, formats as
 * dotted-quad into out[]. Returns 0 on success. */
static int
discover_lan_ip(char *out, size_t cap) {
  int s = socket(AF_INET, SOCK_DGRAM, 0);
  if (s < 0) return -1;
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons(53);
  sa.sin_addr.s_addr = htonl(0x01010101);  /* 1.1.1.1 - route pick only */
  if (connect(s, (struct sockaddr *)&sa, sizeof sa) != 0) {
    close(s);
    return -1;
  }
  struct sockaddr_in local;
  socklen_t llen = sizeof local;
  int rc = getsockname(s, (struct sockaddr *)&local, &llen);
  close(s);
  if (rc != 0) return -1;
  return inet_ntop(AF_INET, &local.sin_addr, out, (socklen_t)cap) ? 0 : -1;
}

/* Forward decl: on_seed_captured owns seed.json writes and the "token
 * imported" toast; the cookie-jar path reuses it exactly. */
static void on_seed_captured(const char *mut, const char *storefront,
                             const char *user_id);

/* Cookie-jar helper (no-phone setup path). Opens the PS5 WebKit shell cookie
 * jar read-only, looks for a cookie NAMED media-user-token on apple.com. On
 * hit, feeds the value through on_seed_captured(), which owns the atomic
 * seed.json write + toast. Rate-limited to avoid every-second SQLite opens:
 * only the first poll tick in `CJ_POLL_EVERY_TICKS` actually queries. The MUT
 * buffer is scrubbed before this function returns.
 *
 * SECURITY: the value is a live Apple credential. It is passed to
 * on_seed_captured (which writes it to /data/ps5apple/seed.json 0600) and
 * never leaves this function in any other form. We log only metadata (length). */
#define CJ_POLL_EVERY_TICKS 2   /* 1 Hz poll * 2 = 0.5 Hz effective (2 s) */

static void
try_cookie_jar_mut(void) {
  static int ticks = 0;
  if (++ticks < CJ_POLL_EVERY_TICKS) return;
  ticks = 0;

  /* Guard: a seed may have landed via the phone POST /seed between loop
   * iterations. Don't overwrite a good file with a stale read. */
  if (path_exists(SEED_PATH)) return;

  /* 2KB is plenty for an Apple MUT (typical ~256 chars). An oversize value
   * gets refused by the reader rather than silently truncated. */
  char mut[2048];
  int n = cj_read_mut_auto(mut, sizeof mut);

  if (n <= 0) {
    /* n == 0: not found yet; n < 0: error. Both are "nothing to do" — the
     * poll loop retries. Never log the value even on partial reads. */
    memset(mut, 0, sizeof mut);
    return;
  }

  vlog("cookie-jar: captured media-user-token (len=%d)", n);
  on_seed_captured(mut, NULL, NULL);
  memset(mut, 0, sizeof mut);  /* scrub the stack copy */
}

/* HTTP server callback. Runs on the HTTP thread with NO lock held. Writes
 * seed.json atomically, invalidates the stage/autorestart markers so the next
 * launch re-stages with the new seed, and toasts. NEVER logs the mut. */
static void
on_seed_captured(const char *mut, const char *storefront, const char *user_id) {
  if (!mut || !*mut) {
    vlog("on_seed: empty mut");
    notify("ps5apple: invalid token.");
    return;
  }

  char now_iso[32];
  char exp_iso[32];
  time_t now = time(NULL);
  struct tm tmv;
  gmtime_r(&now, &tmv);
  strftime(now_iso, sizeof now_iso, "%Y-%m-%dT%H:%M:%SZ", &tmv);
  time_t exp = now + 180LL * 86400;  /* ~180 day MUT TTL */
  gmtime_r(&exp, &tmv);
  strftime(exp_iso, sizeof exp_iso, "%Y-%m-%dT%H:%M:%SZ", &tmv);

  int fd = open(SEED_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) {
    vlog("on_seed: open(%s) failed errno=%d", SEED_TMP, errno);
    notify("ps5apple: could not save token.");
    return;
  }
  fchmod(fd, 0600);
  char buf[4096];
  int n = snprintf(buf, sizeof buf,
      "{\n"
      "  \"schema\": 1,\n"
      "  \"mut\": \"%s\",\n"
      "  \"userId\": \"%s\",\n"
      "  \"storefront\": \"%s\",\n"
      "  \"capturedAt\": \"%s\",\n"
      "  \"expiresAt\": \"%s\",\n"
      "  \"source\": \"phone-browser\"\n"
      "}\n",
      mut,
      user_id ? user_id : "UserId_1",
      storefront ? storefront : "143441-1,29",
      now_iso, exp_iso);
  if (n <= 0 || (size_t)n >= sizeof buf) {
    close(fd);
    unlink(SEED_TMP);
    memset(buf, 0, sizeof buf);
    vlog("on_seed: json too large");
    notify("ps5apple: token too large.");
    return;
  }
  ssize_t w = write(fd, buf, (size_t)n);
  int fs = fsync(fd);
  close(fd);
  memset(buf, 0, sizeof buf);  /* wipe secret from our stack */
  if (w != n || fs != 0) {
    unlink(SEED_TMP);
    vlog("on_seed: write/fsync failed errno=%d", errno);
    notify("ps5apple: could not save token.");
    return;
  }
  if (rename(SEED_TMP, SEED_PATH) != 0) {
    unlink(SEED_TMP);
    vlog("on_seed: rename -> %s failed errno=%d", SEED_PATH, errno);
    notify("ps5apple: could not save token.");
    return;
  }

  /* Invalidate any prior staging so the next launch picks up the new seed.
   * Also clear the autorestart marker so the auto-close+relaunch arms once
   * for the new seed. Lock for the write-visible invariants.
   *
   * Clear g_no_mount_pid too. Rationale: when Apple Music launches without a
   * seed, the poll loop records the app's pid in g_no_mount_pid as a
   * "stage once, never mount this run" guard — the app already read the
   * stock launcher.js, so mounting over its live sandbox is pointless and
   * adds crash surface. That guard assumes the seed arrives on a LATER
   * launch (new pid). The on-TV cookie-jar flow breaks that assumption: the
   * owner signs in on the same Apple Music session, and the seed appears
   * while the "no-mount" pid is still alive — so the staging/autorestart
   * branch below never fires. Clearing g_no_mount_pid here lets the next
   * poll tick stage against this very process and then autorestart it. */
  pthread_mutex_lock(&g_lock);
  unlink(STAGE_MARKER);
  unlink(AUTORESTART_MARKER);
  g_stage_blocked = 0;
  g_no_mount_pid = -1;
  pthread_mutex_unlock(&g_lock);

  /* Metadata log only. mut length is informative, not the mut itself. */
  vlog("on_seed: token captured (mut_len=%zu) -> seed.json", strlen(mut));
  notify("ps5apple: token imported. Launch Apple Music to sign in.");
}

/* ---- entry ------------------------------------------------------------ */

int
main(void) {
  /* a write to a dead loader socket must not kill us while a mount is live */
  signal(SIGPIPE, SIG_IGN);

  mkdirs(DATA_DIR);
  rename_self();
  kill_previous();

  vlog("========================================");
  vlog("ps5apple watcher starting (title %s)", TITLE);
  vlog("overlay=%s seed=%s", OVERLAY, SEED_PATH);

  /* wire seed_patch's logger to ours; it must not log secrets by contract */
  sp_set_logger(vlog);

  int staged = overlay_complete();
  int has_seed = path_exists(SEED_PATH);

  if (staged) {
    vlog("overlay already staged");
    notify("ps5apple ready (patched). Open Apple Music and sign in.");
  } else if (!has_seed) {
    vlog("overlay not staged; no seed yet (awaiting setup)");
    /* The "open Apple Music" call to action is posted below, after the setup
     * server is up, so it is the last (lingering) toast a new user sees. */
  } else {
    vlog("overlay not staged; seed present; will stage on next launch");
    notify("ps5apple ready. Open Apple Music to apply the patch.");
  }

  /* a freshly started watcher never resumes an in-flight auto-restart */
  if (path_exists(AUTORESTART_MARKER)) {
    vlog("autorestart: marker %s present (%s this seed)", AUTORESTART_MARKER,
         ar_marker_current() ? "already done for" : "from a different seed than");
  }

  /* release any overlay left mounted from a previous run with no live app */
  cleanup_stale_mounts();

  /* once, for the auto-restart's foreground-user lookup */
  int ur = sceUserServiceInitialize(0);
  vlog("sceUserServiceInitialize ret=0x%08x", (unsigned)ur);

  /* Start the phone-first HTTP capture server (LAN-bound). If it fails to
   * bind, the watcher still runs; the owner just can't re-seed from a phone
   * until the port is free. */
  if (http_server_start(HTTP_PORT, DATA_DIR, on_seed_captured) != 0) {
    vlog("http_server_start failed; remote setup disabled");
    notify("ps5apple: setup port %d busy. Remote setup unavailable.", HTTP_PORT);
  } else {
    char nonce[7];
    http_server_get_nonce(nonce);
    char ip[32];
    if (discover_lan_ip(ip, sizeof ip) == 0) {
      snprintf(g_lan_ip, sizeof g_lan_ip, "%s", ip);  /* for the wizard URL */
      vlog("http server: http://%s:%d/#code=%s", ip, HTTP_PORT, nonce);
      if (!has_seed) {
        notify("ps5apple: prefer a phone or computer? Open "
               "http://%s:%d/ (code %s).", ip, HTTP_PORT, nonce);
      }
    } else {
      vlog("http server: port %d (LAN IP unknown); code=%s", HTTP_PORT, nonce);
      if (!has_seed) {
        notify("ps5apple: prefer a phone or computer? Open "
               "http://<ps5-ip>:%d/ (code %s).", HTTP_PORT, nonce);
      }
    }
  }

  /* First-run call to action, posted LAST so it is the toast that stays on
   * screen: a new user must open Apple Music to begin. The watcher then opens
   * the on-TV sign-in wizard by itself; no phone is required. */
  if (!staged && !has_seed) {
    notify("ps5apple ready. Open Apple Music to start setup "
           "(sign in on your TV).");
  }

  /* resident: this never returns */
  poll_loop();
  return 0;
}
