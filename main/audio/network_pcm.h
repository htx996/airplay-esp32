// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "playback_events.h"

/*
 * Bounded stereo int16 PCM ingress for MiPlay and DLNA. All operations on a
 * given instance must be serialized by the caller (including the renderer).
 * No allocation, network operations, or I2S calls occur here. The caller owns
 * storage and must stop the previous output producer before acquiring output.
 * This queue arbitrates only its two network clients, not the physical DAC.
 */
typedef struct {
  int16_t *storage;
  size_t capacity;
  size_t read_pos;
  size_t used;
  uint64_t generation;
  playback_source_t owner;
  uint32_t rate;
} network_pcm_t;

/* capacity is in stereo frames; storage holds 2 * capacity int16 samples. */
bool network_pcm_init(network_pcm_t *q, int16_t *storage, size_t capacity);

/* Return a nonzero session token, or zero if busy or invalid. */
uint64_t network_pcm_begin(network_pcm_t *q, playback_source_t source,
                           uint32_t rate);

/* Only the current token can end a session or read/write frames. */
bool network_pcm_end(network_pcm_t *q, uint64_t token);
size_t network_pcm_write(network_pcm_t *q, uint64_t token,
                         const int16_t *samples, size_t frames);
size_t network_pcm_read(network_pcm_t *q, uint64_t token, int16_t *samples,
                        size_t frames);
