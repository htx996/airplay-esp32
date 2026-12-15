// SPDX-License-Identifier: GPL-3.0-or-later

#include "network_pcm.h"

#include <string.h>

static bool valid(const network_pcm_t *q, uint64_t token) {
  return q && q->owner != PLAYBACK_SOURCE_NONE && token &&
         token == q->generation;
}

static size_t minimum(size_t a, size_t b) {
  return a < b ? a : b;
}

bool network_pcm_init(network_pcm_t *q, int32_t *storage, size_t capacity) {
  if (!q || !storage || !capacity ||
      capacity > SIZE_MAX / (2 * sizeof(int32_t))) {
    return false;
  }
  *q = (network_pcm_t){.storage = storage, .capacity = capacity};
  return true;
}

uint64_t network_pcm_begin(network_pcm_t *q, playback_source_t source,
                           uint32_t rate) {
  if (!q || !q->storage || !q->capacity ||
      q->owner != PLAYBACK_SOURCE_NONE ||
      (source != PLAYBACK_SOURCE_MIPLAY && source != PLAYBACK_SOURCE_DLNA) ||
      rate < 8000 || rate > 192000 || q->generation == UINT64_MAX) {
    return 0;
  }
  q->owner = source;
  q->rate = rate;
  q->read_pos = 0;
  q->used = 0;
  return ++q->generation;
}

bool network_pcm_end(network_pcm_t *q, uint64_t token) {
  if (!valid(q, token)) {
    return false;
  }
  q->owner = PLAYBACK_SOURCE_NONE;
  q->rate = 0;
  q->read_pos = 0;
  q->used = 0;
  return true;
}

size_t network_pcm_write(network_pcm_t *q, uint64_t token,
                         const int32_t *samples, size_t frames) {
  if (!valid(q, token) || !samples) {
    return 0;
  }
  size_t n = minimum(frames, q->capacity - q->used);
  size_t pos = (q->read_pos + q->used) % q->capacity;
  size_t first = minimum(n, q->capacity - pos);
  memcpy(q->storage + 2 * pos, samples, first * 2 * sizeof(int32_t));
  memcpy(q->storage, samples + 2 * first,
         (n - first) * 2 * sizeof(int32_t));
  q->used += n;
  return n;
}

size_t network_pcm_read(network_pcm_t *q, uint64_t token, int32_t *samples,
                        size_t frames) {
  if (!valid(q, token) || !samples) {
    return 0;
  }
  size_t n = minimum(frames, q->used);
  size_t first = minimum(n, q->capacity - q->read_pos);
  memcpy(samples, q->storage + 2 * q->read_pos, first * 2 * sizeof(int32_t));
  memcpy(samples + 2 * first, q->storage,
         (n - first) * 2 * sizeof(int32_t));
  q->read_pos = (q->read_pos + n) % q->capacity;
  q->used -= n;
  return n;
}
