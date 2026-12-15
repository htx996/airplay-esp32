// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "esp_err.h"
#include "playback_events.h"

esp_err_t network_output_init(void);
bool network_output_claim(playback_source_t source);
bool network_output_cancelled(playback_source_t source);
bool network_output_started(playback_source_t source);
void network_output_cancel(playback_source_t source);
void network_output_pause(playback_source_t source, bool pause);
bool network_output_push(playback_source_t source, const int32_t *pcm,
                         size_t frames, uint32_t rate, unsigned bits);
bool network_output_render(int32_t *out, size_t capacity, uint32_t rate,
                           size_t *frames, unsigned *bits);
void network_output_finish(playback_source_t source, bool drain);

unsigned network_output_position_secs(playback_source_t source);
void network_output_toggle_pause(playback_source_t source);

bool network_output_is_paused(playback_source_t source);

typedef struct {
  playback_source_t source;
  bool paused, ready, cancelled;
  uint32_t sample_rate, output_rate;
  unsigned input_bits, output_bits;
  size_t buffered_frames;
  uint64_t rendered_frames;
  uint32_t underruns, claims, rejected_claims;
} network_output_stats_t;
void network_output_get_stats(network_output_stats_t *out);
