/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ps5apple - cookie_jar.c
 *
 * Read the active owner's Apple `media-user-token` out of the PS5 WebKit
 * shell cookie jar (SQLite WAL mode, 0644). The jar lives at
 *   /user/home/<uid>/webkit/shell/NKCookie.jar.db
 * and is owned long-term by SceNKNetworkProcess, which keeps the writer open
 * and may hold the latest cookies in the -wal file with no checkpoint. We
 * open the plain file read-only; SQLite's WAL implementation reads -wal and
 * -shm automatically.
 *
 * SECURITY RULES (do not relax):
 *  - Match cookie BY NAME ONLY (name='media-user-token', domain LIKE '%apple.com%').
 *  - The value is the owner's live Apple credential. Never log it, never write
 *    it anywhere except seed.json (0600). Caller scrubs the buffer.
 *  - Open the DB with SQLITE_OPEN_READONLY | SQLITE_OPEN_URI and immutable=0
 *    (default): the WAL writer must be allowed to continue; immutable=1 would
 *    refuse to read live WAL state.
 */
#include "cookie_jar.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "third_party/sqlite3/sqlite3.h"

#define USER_HOME_ROOT "/user/home"
#define WEBKIT_SHELL_REL "/webkit/shell/NKCookie.jar.db"

/* Sony's user-service API (no SDK header): returns 0 on success and writes the
 * current foreground user's id as an unsigned 32-bit integer into *out. The
 * on-disk home directory for that user is lowercase hex of the id. The
 * service MUST be initialized before use — callers who have not already
 * initialized libSceUserService (e.g. a cookie-jar reader run on its own, not
 * from inside the watcher that already called init) will get
 * NOT_INITIALIZED back. We call init here defensively; the real init call in
 * the main watcher is idempotent. */
extern int sceUserServiceInitialize(void *);
extern int sceUserServiceGetForegroundUser(uint32_t *user_id);

/* -------- active-user discovery ---------------------------------------- */

/* Fallback: scan /user/home/<hex-uid>/username.dat and pick the lexically
 * latest (deterministic without mtimes to go by) directory that has one. Used
 * only if the Sony API fails. */
static int scan_hex_home(char *out, size_t out_sz) {
  DIR *d = opendir(USER_HOME_ROOT);
  if (!d) return -1;
  char best[64] = "";
  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    if (de->d_name[0] == '.' || de->d_name[0] == '\0') continue;
    size_t n = strlen(de->d_name);
    if (n == 0 || n >= sizeof best) continue;
    int all_hex = 1;
    for (size_t i = 0; i < n; i++) {
      char c = de->d_name[i];
      int hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                (c >= 'A' && c <= 'F');
      if (!hex) { all_hex = 0; break; }
    }
    if (!all_hex) continue;
    char udat[256];
    if (snprintf(udat, sizeof udat, "%s/%s/username.dat", USER_HOME_ROOT,
                 de->d_name) >= (int)sizeof udat) {
      continue;
    }
    struct stat st;
    if (stat(udat, &st) != 0 || !S_ISREG(st.st_mode)) continue;
    if (best[0] == '\0' || strcmp(de->d_name, best) > 0) {
      snprintf(best, sizeof best, "%s", de->d_name);
    }
  }
  closedir(d);
  if (best[0] == '\0') return -1;
  if (strlen(best) + 1 > out_sz) return -1;
  snprintf(out, out_sz, "%s", best);
  return 0;
}

/* Preferred path: ask the Sony user-service for the foreground user. The id is
 * a signed 32-bit integer; the on-disk directory is its lowercase hex. On a
 * console with no one signed in (foreground_user < 0) or where the API fails,
 * fall back to a filesystem scan. */
int cj_active_uid(char *out, size_t out_sz) {
  if (!out || out_sz == 0) return -1;
  out[0] = '\0';

  /* libSceUserService may not be initialized yet (SCE_USER_SERVICE_ERROR_NOT_INITIALIZED
   * = 0x80960002). init is idempotent for anyone who already called it. */
  (void)sceUserServiceInitialize(0);

  uint32_t uid = 0;
  if (sceUserServiceGetForegroundUser(&uid) == 0 && uid != 0 &&
      uid != 0xFFFFFFFFu) {
    /* Build lowercase hex of the uid, no leading zeros (how PS5 names the
     * directory, i.e. uid 0xAABBCCDD -> "aabbccdd"). Verify the dir exists;
     * if not, fall through to the scan. */
    char buf[16];
    int n = snprintf(buf, sizeof buf, "%x", (unsigned)uid);
    if (n > 0 && (size_t)n < sizeof buf) {
      char probe[256];
      if (snprintf(probe, sizeof probe, "%s/%s/username.dat", USER_HOME_ROOT,
                   buf) < (int)sizeof probe) {
        struct stat st;
        if (stat(probe, &st) == 0 && S_ISREG(st.st_mode) &&
            strlen(buf) + 1 <= out_sz) {
          snprintf(out, out_sz, "%s", buf);
          return 0;
        }
      }
    }
  }

  return scan_hex_home(out, out_sz);
}

int cj_jar_path(const char *uid, char *out, size_t out_sz) {
  if (!uid || !out || out_sz == 0) return -1;
  int n = snprintf(out, out_sz, "%s/%s%s", USER_HOME_ROOT, uid,
                   WEBKIT_SHELL_REL);
  if (n < 0 || (size_t)n >= out_sz) {
    out[0] = '\0';
    return -1;
  }
  return 0;
}

/* -------- cookie read --------------------------------------------------- */

/* Run the MUT-selection query. On any defensive error returns -1 and leaves
 * out[0] = '\0'. "Not found" is 0 with out[0] = '\0'. On success returns the
 * token length. */
int cj_read_mut(const char *jar_path, char *out, size_t out_sz) {
  if (!jar_path || !out || out_sz == 0) return -1;
  out[0] = '\0';

  /* Refuse to even try if the file isn't there: sqlite_open_v2 with READONLY
   * creates an empty DB in some builds, and we want zero side-effects on the
   * jar area. A missing jar is "not found", not an error. */
  struct stat st;
  if (stat(jar_path, &st) != 0 || !S_ISREG(st.st_mode)) {
    return 0;
  }

  /* file: URI with mode=ro; SQLite reads -wal / -shm beside the file. */
  char uri[1024];
  int n = snprintf(uri, sizeof uri, "file:%s?mode=ro", jar_path);
  if (n < 0 || (size_t)n >= sizeof uri) return -1;

  sqlite3 *db = NULL;
  int rc = sqlite3_open_v2(
      uri, &db,
      SQLITE_OPEN_READONLY | SQLITE_OPEN_URI | SQLITE_OPEN_NOMUTEX, NULL);
  if (rc != SQLITE_OK) {
    if (db) sqlite3_close(db);
    return -1;
  }

  /* 2-second busy timeout: SceNKNetworkProcess is a live writer; reads should
   * not block it, but a passing checkpoint can briefly contend. */
  sqlite3_busy_timeout(db, 2000);

  /* Narrow the query to NAME + DOMAIN only. Ordered by lastupdated DESC so if
   * two profiles ever end up in this jar the freshest wins. */
  static const char *const q =
      "SELECT value FROM Cookie"
      " WHERE name = 'media-user-token'"
      "   AND domain LIKE '%apple.com%'"
      " ORDER BY lastupdated DESC"
      " LIMIT 1";

  sqlite3_stmt *stmt = NULL;
  rc = sqlite3_prepare_v2(db, q, -1, &stmt, NULL);
  if (rc != SQLITE_OK) {
    if (stmt) sqlite3_finalize(stmt);
    sqlite3_close(db);
    return -1;
  }

  int ret = 0;
  rc = sqlite3_step(stmt);
  if (rc == SQLITE_ROW) {
    const unsigned char *v = sqlite3_column_text(stmt, 0);
    int vn = sqlite3_column_bytes(stmt, 0);
    if (!v || vn <= 0) {
      ret = 0;
    } else if ((size_t)vn + 1 > out_sz) {
      ret = -1;  /* caller's buffer too small; refuse rather than truncate */
    } else {
      memcpy(out, v, (size_t)vn);
      out[vn] = '\0';
      ret = vn;
    }
  } else if (rc == SQLITE_DONE) {
    ret = 0;
  } else {
    ret = -1;
  }

  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return ret;
}

int cj_read_mut_auto(char *out, size_t out_sz) {
  if (!out || out_sz == 0) return -1;
  out[0] = '\0';

  char uid[64];
  if (cj_active_uid(uid, sizeof uid) != 0) return -1;

  char path[512];
  if (cj_jar_path(uid, path, sizeof path) != 0) return -1;

  return cj_read_mut(path, out, out_sz);
}
