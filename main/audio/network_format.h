// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <limits.h>
static inline bool network_rate_valid(uint32_t rate) {
  switch (rate) {
  case 8000: case 11025: case 12000: case 16000: case 22050: case 24000:
  case 32000: case 44100: case 48000: case 88200: case 96000:
  case 176400: case 192000: return true;
  default: return false;
  }
}
static inline bool network_bits_valid(unsigned bits) {
  return bits == 16 || bits == 24 || bits == 32;
}
static inline bool network_format_valid(uint32_t rate, unsigned bits) {
  return (!rate || network_rate_valid(rate)) && (!bits || network_bits_valid(bits));
}
static inline int32_t network_sample_q31(const uint8_t *p, unsigned bytes) {
  uint32_t word = 0;
  for (unsigned i = 0; i < bytes; ++i)
    word |= (uint32_t)p[i] << (8 * (i + 4 - bytes));
  return word <= INT32_MAX ? (int32_t)word : (int32_t)((int64_t)word - 4294967296LL);
}
static inline int32_t network_quantize_q31(int32_t word, unsigned bits) {
  if (bits == 32) return word;
  int64_t step = (int64_t)1 << (32 - bits);
  int64_t rounded = ((int64_t)word + step / 2) & ~(step - 1);
  if (rounded > INT32_MAX) rounded = (int64_t)INT32_MAX & ~(step - 1);
  return (int32_t)rounded;
}
