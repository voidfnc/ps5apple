/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ps5apple - read the owner's Apple Music `media-user-token` from the PS5
 * WebKit shell cookie jar, after an on-TV Apple sign-in in the restricted
 * web card. SQLite WAL-mode, read-only.
 *
 * Match cookie BY NAME ONLY (name='media-user-token', domain LIKE '%apple.com%').
 * The value is secret: write it straight to seed.json (0600) and never log it.
 */
#ifndef PS5APPLE_COOKIE_JAR_H
#define PS5APPLE_COOKIE_JAR_H

#include <stddef.h>

/* Resolve the active PS5 user's uid directory name (lowercase hex of the
 * foreground user's 32-bit id) by asking libSceUserService, with a filesystem
 * scan of /user/home/<uid>/username.dat as the fallback.
 * Writes NUL-terminated uid into `out` (<= `out_sz` bytes).
 * Returns 0 on success, -1 on error. */
int cj_active_uid(char *out, size_t out_sz);

/* Build the absolute path to the shell cookie jar for the given uid.
 * E.g. "/user/home/<uid>/webkit/shell/NKCookie.jar.db".
 * Returns 0 on success, -1 if `out_sz` is too small. */
int cj_jar_path(const char *uid, char *out, size_t out_sz);

/* Open the jar WAL-aware read-only and look for
 *   name='media-user-token' AND domain LIKE '%apple.com%'
 * ordered by lastupdated DESC. The jar's writer (SceNKNetworkProcess) may hold
 * the WAL open with no checkpoint, so the main .db alone will not show recent
 * writes; this call opens the plain file (SQLite will read -wal / -shm itself)
 * with SQLITE_OPEN_READONLY.
 *
 * On success writes the cookie value into `out` NUL-terminated and returns its
 * length (not including the NUL). On "not found" returns 0 and sets
 * out[0] = '\0'. On any error returns -1.
 *
 * Caller MUST NOT log or echo `out` — scrub the buffer as soon as the value
 * has been persisted to seed.json. */
int cj_read_mut(const char *jar_path, char *out, size_t out_sz);

/* Convenience: discover the active uid + jar path + read MUT in one call.
 * Returns the token length (>0) on success, 0 on not-found, -1 on error. */
int cj_read_mut_auto(char *out, size_t out_sz);

#endif /* PS5APPLE_COOKIE_JAR_H */
