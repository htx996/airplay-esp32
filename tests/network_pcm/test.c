// SPDX-License-Identifier: GPL-3.0-or-later

#include "network_pcm.h"

#include <assert.h>
#include <stdio.h>

int main(void) {
  network_pcm_t q;
  int32_t storage[8];
  int32_t in[] = {1, -1, 2, -2, 3, -3, 4, -4, 5, -5, 6, -6};
  int32_t out[8];
  assert(!network_pcm_init(&q, storage, 0));
  assert(network_pcm_init(&q, storage, 4));
  assert(!network_pcm_begin(&q, PLAYBACK_SOURCE_AIRPLAY, 48000));
  assert(!network_pcm_begin(&q, PLAYBACK_SOURCE_DLNA, 0));
  uint64_t first = network_pcm_begin(&q, PLAYBACK_SOURCE_MIPLAY, 48000);
  assert(first);
  assert(!network_pcm_begin(&q, PLAYBACK_SOURCE_DLNA, 44100));
  assert(network_pcm_write(&q, first, in, 6) == 4);
  assert(network_pcm_write(&q, first, in, 1) == 0);
  assert(network_pcm_read(&q, first, out, 3) == 3);
  for (int i = 0; i < 6; ++i) {
    assert(out[i] == in[i]);
  }
  assert(network_pcm_write(&q, first, in + 8, 2) == 2);
  assert(network_pcm_read(&q, first, out, 4) == 3);
  for (int i = 0; i < 6; ++i) {
    assert(out[i] == in[i + 6]);
  }
  assert(network_pcm_read(&q, first, out, 1) == 0);
  assert(network_pcm_write(&q, first, in, 2) == 2);
  assert(network_pcm_end(&q, first));
  uint64_t second = network_pcm_begin(&q, PLAYBACK_SOURCE_DLNA, 44100);
  assert(second && second != first && q.rate == 44100);
  assert(!network_pcm_end(&q, first));
  assert(!network_pcm_write(&q, first, in, 1));
  assert(!network_pcm_read(&q, first, out, 1));
  assert(!network_pcm_read(&q, second, out, 1));
  assert(network_pcm_write(&q, second, in, 1) == 1);
  assert(network_pcm_read(&q, second, out, 1) == 1);
  assert(out[0] == 1 && out[1] == -1);
  assert(network_pcm_end(&q, second));
  puts("network PCM queue tests passed");
  return 0;
}
