/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ps5apple - self-contained SHA-256 (no external crypto library)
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
 *   - BackPork by BestPig (github.com/BestPig/BackPork): the unionfs/nullfs
 *     nmount recipe and the kqueue EVFILT_PROC launch-detection approach.
 *   - spotless by abhi245y: the sandbox overlay payload technique.
 *   - ps5-payload-dev SDK (github.com/ps5-payload-dev): toolchain, FreeBSD
 *     headers, and kernel helpers.
 */

#ifndef PS5APPLE_SHA256_H
#define PS5APPLE_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint32_t state[8];
  uint64_t bitlen;
  uint8_t  block[64];
  size_t   fill;
} amp_sha256_ctx;

void amp_sha256_init(amp_sha256_ctx *ctx);
void amp_sha256_update(amp_sha256_ctx *ctx, const void *data, size_t len);
void amp_sha256_final(amp_sha256_ctx *ctx, uint8_t out[32]);

/* Lowercase-hex SHA-256 of a whole file into out_hex (>= 65 bytes).
 * Returns 0 on success, -1 on any I/O error. */
int amp_sha256_file(const char *path, char out_hex[65]);

#endif /* PS5APPLE_SHA256_H */
