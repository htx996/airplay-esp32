// SPDX-License-Identifier: GPL-3.0-or-later

#include "network_wav.h"

#include <string.h>

#define WAV_HEADER_LIMIT 65536U

static uint16_t le16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool skip(network_wav_read_fn read, void *ctx, uint32_t count) {
  uint8_t scratch[128];
  while (count) {
    size_t n = count < sizeof(scratch) ? count : sizeof(scratch);
    if (!read(ctx, scratch, n)) {
      return false;
    }
    count -= (uint32_t)n;
  }
  return true;
}

bool network_wav_open(network_wav_t *wav, network_wav_read_fn read, void *ctx) {
  if (!wav || !read) {
    return false;
  }
  memset(wav, 0, sizeof(*wav));
  uint8_t head[12];
  if (!read(ctx, head, sizeof(head)) || memcmp(head, "RIFF", 4) ||
      memcmp(head + 8, "WAVE", 4) || le32(head + 4) < 4) {
    return false;
  }
  uint32_t remaining = le32(head + 4) - 4;
  uint32_t budget = WAV_HEADER_LIMIT - sizeof(head);
  network_wav_t fmt = {0};
  bool have_fmt = false;
  while (remaining >= 8 && budget >= 8) {
    uint8_t chunk[8];
    if (!read(ctx, chunk, sizeof(chunk))) {
      return false;
    }
    remaining -= 8;
    budget -= 8;
    uint32_t len = le32(chunk + 4);
    uint64_t padded = (uint64_t)len + (len & 1U);
    if (padded > remaining) {
      return false;
    }
    if (!memcmp(chunk, "data", 4)) {
      if (!have_fmt) {
        return false;
      }
      uint32_t align = fmt.channels * (fmt.bits / 8U);
      if (!len || len % align) {
        return false;
      }
      fmt.frames_left = len / align;
      *wav = fmt;
      return true;
    }
    if (padded > budget) {
      return false;
    }
    if (!memcmp(chunk, "fmt ", 4)) {
      uint8_t data[16];
      if (have_fmt || len < sizeof(data) ||
          !read(ctx, data, sizeof(data))) {
        return false;
      }
      fmt.channels = le16(data + 2);
      fmt.sample_rate = le32(data + 4);
      fmt.bits = le16(data + 14);
      if (le16(data) != 1 || (fmt.channels != 1 && fmt.channels != 2) ||
          (fmt.bits != 16 && fmt.bits != 24) || fmt.sample_rate < 8000 ||
          fmt.sample_rate > 192000) {
        return false;
      }
      uint32_t align = fmt.channels * (fmt.bits / 8U);
      if (le16(data + 12) != align ||
          le32(data + 8) != fmt.sample_rate * align) {
        return false;
      }
      if (!skip(read, ctx, (uint32_t)padded - sizeof(data))) {
        return false;
      }
      have_fmt = true;
    } else if (!skip(read, ctx, (uint32_t)padded)) {
      return false;
    }
    remaining -= (uint32_t)padded;
    budget -= (uint32_t)padded;
  }
  return false;
}

static int16_t sample16(const uint8_t *p, unsigned bytes) {
  uint16_t raw = le16(p + bytes - 2);
  return raw <= INT16_MAX ? (int16_t)raw : (int16_t)((int32_t)raw - 65536);
}

bool network_wav_read(network_wav_t *wav, network_wav_read_fn read, void *ctx,
                      int16_t *pcm, size_t capacity, size_t *frames_read) {
  if (!frames_read) {
    return false;
  }
  *frames_read = 0;
  if (!wav || !read || !pcm || (wav->channels != 1 && wav->channels != 2) ||
      (wav->bits != 16 && wav->bits != 24) ||
      capacity > SIZE_MAX / (2 * sizeof(int16_t))) {
    return false;
  }
  unsigned bytes = wav->bits / 8U;
  unsigned align = bytes * wav->channels;
  uint8_t input[128 * 6];
  size_t wanted = capacity < wav->frames_left ? capacity : wav->frames_left;
  while (*frames_read < wanted) {
    size_t n = wanted - *frames_read;
    if (n > 128) {
      n = 128;
    }
    if (!read(ctx, input, n * align)) {
      return false;
    }
    for (size_t i = 0; i < n; i++) {
      const uint8_t *p = input + i * align;
      int16_t l = sample16(p, bytes);
      size_t out = 2 * (*frames_read + i);
      pcm[out] = l;
      pcm[out + 1] = wav->channels == 2 ? sample16(p + bytes, bytes) : l;
    }
    *frames_read += n;
    wav->frames_left -= (uint32_t)n;
  }
  return true;
}
