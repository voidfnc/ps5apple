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
 *
 * SHA-256 follows FIPS 180-4; this is an independent implementation.
 */

#include "sha256.h"

#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static const uint32_t K[64] = {
  0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
  0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
  0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
  0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
  0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
  0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
  0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
  0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
  0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
  0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
  0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void
sha256_transform(amp_sha256_ctx *ctx, const uint8_t *p) {
  uint32_t w[64];
  uint32_t a, b, c, d, e, f, g, h;

  for (int i = 0; i < 16; i++) {
    w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
           ((uint32_t)p[i * 4 + 2] << 8) | ((uint32_t)p[i * 4 + 3]);
  }
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }

  a = ctx->state[0];
  b = ctx->state[1];
  c = ctx->state[2];
  d = ctx->state[3];
  e = ctx->state[4];
  f = ctx->state[5];
  g = ctx->state[6];
  h = ctx->state[7];

  for (int i = 0; i < 64; i++) {
    uint32_t s1 = ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25);
    uint32_t ch = (e & f) ^ ((~e) & g);
    uint32_t t1 = h + s1 + ch + K[i] + w[i];
    uint32_t s0 = ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22);
    uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    uint32_t t2 = s0 + maj;
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }

  ctx->state[0] += a;
  ctx->state[1] += b;
  ctx->state[2] += c;
  ctx->state[3] += d;
  ctx->state[4] += e;
  ctx->state[5] += f;
  ctx->state[6] += g;
  ctx->state[7] += h;
}

void
amp_sha256_init(amp_sha256_ctx *ctx) {
  ctx->state[0] = 0x6a09e667;
  ctx->state[1] = 0xbb67ae85;
  ctx->state[2] = 0x3c6ef372;
  ctx->state[3] = 0xa54ff53a;
  ctx->state[4] = 0x510e527f;
  ctx->state[5] = 0x9b05688c;
  ctx->state[6] = 0x1f83d9ab;
  ctx->state[7] = 0x5be0cd19;
  ctx->bitlen = 0;
  ctx->fill = 0;
}

void
amp_sha256_update(amp_sha256_ctx *ctx, const void *data, size_t len) {
  const uint8_t *p = (const uint8_t *)data;

  for (size_t i = 0; i < len; i++) {
    ctx->block[ctx->fill++] = p[i];
    if (ctx->fill == 64) {
      sha256_transform(ctx, ctx->block);
      ctx->bitlen += 512;
      ctx->fill = 0;
    }
  }
}

void
amp_sha256_final(amp_sha256_ctx *ctx, uint8_t out[32]) {
  uint64_t total = ctx->bitlen + (uint64_t)ctx->fill * 8;
  size_t i = ctx->fill;

  ctx->block[i++] = 0x80;
  if (i > 56) {
    while (i < 64) {
      ctx->block[i++] = 0x00;
    }
    sha256_transform(ctx, ctx->block);
    i = 0;
  }
  while (i < 56) {
    ctx->block[i++] = 0x00;
  }
  for (int s = 7; s >= 0; s--) {
    ctx->block[i++] = (uint8_t)(total >> (s * 8));
  }
  sha256_transform(ctx, ctx->block);

  for (int j = 0; j < 8; j++) {
    out[j * 4] = (uint8_t)(ctx->state[j] >> 24);
    out[j * 4 + 1] = (uint8_t)(ctx->state[j] >> 16);
    out[j * 4 + 2] = (uint8_t)(ctx->state[j] >> 8);
    out[j * 4 + 3] = (uint8_t)(ctx->state[j]);
  }
}

int
amp_sha256_file(const char *path, char out_hex[65]) {
  static const char hexd[] = "0123456789abcdef";
  amp_sha256_ctx ctx;
  uint8_t digest[32];
  uint8_t buf[65536];
  int fd;
  ssize_t r;

  fd = open(path, O_RDONLY);
  if (fd < 0) {
    return -1;
  }
  amp_sha256_init(&ctx);
  while ((r = read(fd, buf, sizeof buf)) > 0) {
    amp_sha256_update(&ctx, buf, (size_t)r);
  }
  if (r < 0) {
    close(fd);
    return -1;
  }
  close(fd);
  amp_sha256_final(&ctx, digest);

  for (int i = 0; i < 32; i++) {
    out_hex[i * 2] = hexd[digest[i] >> 4];
    out_hex[i * 2 + 1] = hexd[digest[i] & 0x0f];
  }
  out_hex[64] = '\0';
  return 0;
}
