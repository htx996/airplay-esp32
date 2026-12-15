// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Pull exactly the requested bytes from an HTTP response, or return false
 * on EOF, cancellation or timeout. No seek or whole-file allocation. */
typedef bool (*network_wav_read_fn)(void *ctx, void *dst, size_t bytes);

typedef struct {
  uint32_t sample_rate;
  uint32_t frames_left;
  uint16_t channels;
  uint16_t bits;
} network_wav_t;

/* Locate PCM data in a RIFF/WAVE stream. Supports 16/24/32-bit mono/stereo.
 * Refuses malformed chunk sizes and bounds all pre-audio reads to 64 KiB. */
bool network_wav_open(network_wav_t *wav, network_wav_read_fn read, void *ctx);

/* Convert up to capacity frames into interleaved stereo Q31. On input
 * failure, false is returned; frames_read reports only complete frames. */
bool network_wav_read(network_wav_t *wav, network_wav_read_fn read, void *ctx,
                      int32_t *pcm, size_t capacity, size_t *frames_read);
