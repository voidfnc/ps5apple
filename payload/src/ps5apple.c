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
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/uio.h>

#include "sha256.h"

/* ---- configuration ---------------------------------------------------- */

#define PAYLOAD_NAME   "ps5apple.elf"
#define TITLE          "PPSA03622"
#define SANDBOX_ROOT   "/mnt/sandbox"
#define DATA_DIR       "/data/ps5apple"
#define LOG_PATH       DATA_DIR "/watcher.log"
#define OVERLAY        DATA_DIR "/app0_overlay"
#define PATCH_SRC      DATA_DIR "/real_upper/app/launcher.js"
#define PATCH_SRC_METRICS DATA_DIR "/real_upper/app/Metrics.js"
#define STAGE_MARKER   OVERLAY "/.staged"

#define ORIG_SHA256    "bcc6c3efe9ac5e983a2f6b93774860243064ad8939fc5fac99c484ed4911cf60"
#define PATCHED_SHA256 "96100ac444dbaed5f8ac0d115419ab7627cb475d5d61110899875d6440101471"
#define LAUNCHER_SIZE  1268865LL
#define PATCH_OFF      17530L
#define PATCH_BYTE     0x30
/* Metrics.js carries a one-token null-guard that fixes a boot-time TypeError.
 * It is a separate lazy-loaded chunk, so a re-stage (which copies the stock
 * app0 tree) must re-apply it or the app crashes on launch. PATCH_SRC_METRICS
 * is optional: if absent, staging proceeds and logs a warning. */
#define METRICS_SIZE   13381LL

#define POLL_MS        500      /* poll loop cadence */
#define HEARTBEAT_SEC  10       /* throttle for the alive heartbeat line */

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

/* forward declarations */
static pid_t find_app_pid(void);
static int   proc_alive(pid_t pid);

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

static int
overlay_complete(void) {
  struct stat st;
  if (stat(STAGE_MARKER, &st) != 0) {
    return 0;
  }
  return file_size(OVERLAY "/app/launcher.js") == LAUNCHER_SIZE;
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

/* one-shot, idempotent staging; needs the app running so app0 is populated */
static void
stage_overlay(const char *sb) {
  char srcroot[1152];
  char srclauncher[1216];
  char dstlauncher[1216];
  char hex[65];
  unsigned long nfiles = 0;
  unsigned long long nbytes = 0;

  snprintf(srcroot, sizeof srcroot, "%s/app0", sb);
  snprintf(srclauncher, sizeof srclauncher, "%s/app0/app/launcher.js", sb);
  snprintf(dstlauncher, sizeof dstlauncher, "%s/app/launcher.js", OVERLAY);

  /* need our patch source present before spending ~65 MB on the copy */
  if (access(PATCH_SRC, R_OK) != 0) {
    vlog("stage: patch source %s not readable (errno=%d); refusing to stage",
         PATCH_SRC, errno);
    g_stage_blocked = 1;
    notify("ps5apple: patch files missing - setup cannot continue.");
    return;
  }

  /* GATE: the installed launcher.js must be the version we patched against */
  if (amp_sha256_file(srclauncher, hex) != 0) {
    vlog("stage: cannot hash %s (errno=%d); will retry", srclauncher, errno);
    return;
  }
  if (strcmp(hex, ORIG_SHA256) != 0) {
    vlog("stage: installed launcher.js sha256=%s does not match expected "
         "original; refusing to stage (app version differs)", hex);
    g_stage_blocked = 1;
    notify("ps5apple: Apple Music version not recognized - patch not applied.");
    return;
  }

  /* Drop any prior marker FIRST so overlay_complete() reads false for the whole
   * copy -- stock and patched launcher.js are the same size, so without this a
   * launch mid-copy could see "complete" and mount a half-staged tree. */
  unlink(STAGE_MARKER);

  vlog("staging start (copying app0 -> overlay, slow ~65 MB)");
  mkdirs(OVERLAY);
  if (copy_tree(srcroot, OVERLAY, &nfiles, &nbytes) != 0) {
    vlog("staging: copy_tree reported errors after %lu files / %llu bytes; "
         "overlay left incomplete, will retry", nfiles, nbytes);
    return;
  }
  vlog("staged %lu files / %llu bytes", nfiles, nbytes);

  if (copy_file(PATCH_SRC, dstlauncher) < 0) {
    vlog("staging: failed to overwrite overlay launcher.js from %s", PATCH_SRC);
    return;
  }
  if (amp_sha256_file(dstlauncher, hex) != 0 ||
      strcmp(hex, PATCHED_SHA256) != 0) {
    vlog("staging: patched launcher.js verify FAILED (sha256=%s)", hex);
    return;
  }

  /* Re-apply the Metrics.js crash guard. It is a separate chunk that the stock
   * app0 copy above just restored, so without this a re-stage reintroduces the
   * boot-time TypeError. Optional: if no patched copy is staged, warn and go on. */
  if (access(PATCH_SRC_METRICS, R_OK) == 0) {
    char dstmetrics[1216];
    snprintf(dstmetrics, sizeof dstmetrics, "%s/app/Metrics.js", OVERLAY);
    if (copy_file(PATCH_SRC_METRICS, dstmetrics) < 0) {
      vlog("staging: failed to overwrite overlay Metrics.js from %s", PATCH_SRC_METRICS);
      return;
    }
    if (file_size(dstmetrics) != METRICS_SIZE) {
      vlog("staging: patched Metrics.js size %lld != expected %lld; refusing",
           (long long)file_size(dstmetrics), (long long)METRICS_SIZE);
      return;
    }
    vlog("staging: Metrics.js crash guard applied");
  } else {
    vlog("staging: WARNING no patched Metrics.js at %s; boot crash guard NOT applied",
         PATCH_SRC_METRICS);
  }

  int fd = open(STAGE_MARKER, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd >= 0) {
    ssize_t w = write(fd, PATCHED_SHA256 "\n", strlen(PATCHED_SHA256) + 1);
    (void)w;
    close(fd);
  }
  vlog("staging done, patched sha OK");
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
          if (!overlay_complete()) {
            if (!g_stage_blocked && cur_app != nomount0) {
              pthread_mutex_lock(&g_lock);
              g_no_mount_pid = cur_app; /* stage once; never mount this run */
              pthread_mutex_unlock(&g_lock);
              notify("ps5apple: setting up patch (first run, ~15s). Please wait...");
              stage_overlay(sb);
              if (overlay_complete()) {
                notify("ps5apple: patch ready. CLOSE Apple Music, then open it "
                       "again to sign in.");
              } else if (!g_stage_blocked) {
                notify("ps5apple: patch setup failed - see log. Reload the "
                       "payload to retry.");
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

int
main(void) {
  /* a write to a dead loader socket must not kill us while a mount is live */
  signal(SIGPIPE, SIG_IGN);

  mkdirs(DATA_DIR);
  rename_self();
  kill_previous();

  vlog("========================================");
  vlog("ps5apple watcher starting (title %s)", TITLE);
  vlog("overlay=%s patch_src=%s", OVERLAY, PATCH_SRC);

  int staged = overlay_complete();
  if (staged) {
    vlog("overlay already staged");
    notify("ps5apple ready (patched). Open Apple Music and sign in.");
  } else {
    vlog("overlay not staged; will stage on first launch while app runs");
    notify("ps5apple ready. Open Apple Music - the first run sets up the patch.");
  }

  /* release any overlay left mounted from a previous run with no live app */
  cleanup_stale_mounts();

  /* resident: this never returns */
  poll_loop();
  return 0;
}
