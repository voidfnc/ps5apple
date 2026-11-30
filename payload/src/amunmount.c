/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * amunmount - one-shot release of a pinned ps5apple overlay mount
 *
 * For every /mnt/sandbox/PPSA03622_* /app0, force-unmount it so a stale
 * nullfs overlay (which pins the sandbox directory) is released. Logs to
 * /data/ps5apple/amunmount.log and stdout, then exits 0.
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
 *   - BackPork by BestPig (github.com/BestPig/BackPork): the nmount/unmount
 *     approach on fw 12.00.
 *   - spotless by abhi245y: the sandbox overlay payload technique.
 *   - ps5-payload-dev SDK (github.com/ps5-payload-dev): toolchain and headers.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <sys/mount.h>
#include <sys/stat.h>

#define SANDBOX_ROOT "/mnt/sandbox"
#define TITLE        "PPSA03622"
#define DATA_DIR     "/data/ps5apple"
#define LOG_PATH     DATA_DIR "/amunmount.log"

static int g_log_fd = -1;

static void
logline(const char *fmt, ...) {
  char buf[2048];
  va_list ap;
  int n;

  va_start(ap, fmt);
  n = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  if (n < 0) {
    return;
  }
  if (n >= (int)sizeof buf) {
    n = (int)sizeof buf - 1;
  }
  fwrite(buf, 1, (size_t)n, stdout);
  fflush(stdout);
  if (g_log_fd >= 0) {
    ssize_t w = write(g_log_fd, buf, (size_t)n);
    (void)w;
  }
}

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

int
main(void) {
  mkdirs(DATA_DIR);
  g_log_fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0666);

  logline("========================================\n");
  logline("amunmount: releasing pinned %s overlay mounts\n", TITLE);

  DIR *d = opendir(SANDBOX_ROOT);
  if (!d) {
    logline("opendir(%s) failed: errno=%d (%s)\n",
            SANDBOX_ROOT, errno, strerror(errno));
    logline("amunmount DONE\n");
    if (g_log_fd >= 0) {
      close(g_log_fd);
    }
    return 0;
  }

  const char *pref = TITLE "_";
  size_t preflen = strlen(pref);
  int handled = 0;
  struct dirent *de;

  while ((de = readdir(d)) != NULL) {
    if (strncmp(de->d_name, pref, preflen) != 0) {
      continue;
    }
    char app0[1024];
    snprintf(app0, sizeof app0, "%s/%s/app0", SANDBOX_ROOT, de->d_name);

    errno = 0;
    int r = unmount(app0, MNT_FORCE);
    int e = errno;
    handled++;
    if (r == 0) {
      logline("unmount(%s, MNT_FORCE) OK\n", app0);
    } else if (e == ENOENT || e == EINVAL) {
      logline("unmount(%s, MNT_FORCE) ret=%d errno=%d (%s) -> nothing mounted "
              "(fine)\n", app0, r, e, strerror(e));
    } else {
      logline("unmount(%s, MNT_FORCE) ret=%d errno=%d (%s)\n",
              app0, r, e, strerror(e));
    }
  }
  closedir(d);

  if (handled == 0) {
    logline("no %s_* sandbox directories found\n", TITLE);
  }
  logline("amunmount DONE\n");
  if (g_log_fd >= 0) {
    close(g_log_fd);
  }
  return 0;
}
