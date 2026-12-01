/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ps5apple - token setup HTTP server (public API)
 *
 * A tiny single-threaded HTTP server that runs inside the resident watcher.
 * The console owner opens it from a phone on the same network, signs in to
 * music.apple.com there, and hands the resulting session token to the console
 * through a form POST. This layer only parses, validates and dispatches; the
 * watcher's callback owns seed.json and the on-screen toast.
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

#ifndef PS5APPLE_HTTP_SERVER_H
#define PS5APPLE_HTTP_SERVER_H

#ifdef __cplusplus
extern "C" {
#endif

/* Starts a detached HTTP server thread bound 0.0.0.0:<port>.
 * On a valid POST /seed, calls on_seed(mut, storefront_or_null, userid_or_null)
 * with STACK-COPIED strings (do NOT retain the pointers past the call; they are
 * wiped as soon as the callback returns). The callback owns writing
 * <data_dir>/seed.json and posting a toast; the HTTP layer only parses and
 * dispatches. The callback runs on the HTTP thread with no lock held, so it
 * must do its own locking against the watcher's other threads.
 * Returns 0 on success, -1 on bad arguments or bind/listen failure. */
int http_server_start(int port, const char *data_dir,
    void (*on_seed)(const char *mut, const char *storefront,
                    const char *user_id));

/* Fills out[7] with the 6-char nonce + NUL. Returns 0 if a nonce is set,
 * -1 (and an empty string) if the server has not been started. */
int http_server_get_nonce(char out[7]);

#ifdef __cplusplus
}
#endif

#endif /* PS5APPLE_HTTP_SERVER_H */
