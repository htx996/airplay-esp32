// SPDX-FileCopyrightText: 2026 airplay-esp32 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "audio_clock_map.h"
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* Hardware boundaries: simulate clock lock, clock offset, I2S time and
 * the engine's wait/render contract. Use the actual production clock map. */
typedef struct {
  audio_clock_map_t clock_map;
  struct { int sample_rate; int channels; } format;
} audio_engine_v2_t;

static struct {
  bool engine_v2_ready;
  void *stream;
  audio_engine_v2_t engine_v2;
  bool engine_v2_anchor_pending;
  bool engine_v2_anchor_uses_ptp;
  uint32_t engine_v2_anchor_rtp;
  uint64_t engine_v2_anchor_network_ns;
  int64_t engine_v2_playout_offset_ns;
} receiver;

static bool locked;
static int64_t offset_ns;
static int64_t local_ns;
static uint32_t rendered_rtp;
static bool valid_render;
static bool ptp_clock_is_locked(void) { return locked; }
static bool ntp_clock_is_locked(void) { return locked; }
static int64_t ptp_clock_get_offset_ns(void) { return offset_ns; }
static int64_t ntp_clock_get_offset_ns(void) { return offset_ns; }
static int64_t esp_timer_get_time(void) { return local_ns / 1000; }
static int64_t audio_output_get_next_playout_time_ns(int64_t now_us) {
  return now_us * 1000;
}
static bool audio_engine_v2_set_anchor(audio_engine_v2_t *engine,
                                       uint32_t rtp, uint64_t time_ns,
                                       int64_t playout_offset_ns) {
  return audio_clock_map_set(&engine->clock_map, engine->format.sample_rate,
                             rtp, time_ns, playout_offset_ns);
}
static void audio_engine_v2_wait_for_anchor(audio_engine_v2_t *engine,
                                            int64_t now_us) __attribute__((unused));
static void audio_engine_v2_wait_for_anchor(audio_engine_v2_t *engine,
                                            int64_t now_us) {
  (void)now_us;
  audio_clock_map_reset(&engine->clock_map);
}
static size_t audio_engine_v2_render(audio_engine_v2_t *engine,
                                     int64_t network_ns, int16_t *out,
                                     size_t frames) {
  valid_render = audio_clock_map_network_to_rtp(&engine->clock_map, network_ns,
                                                 &rendered_rtp);
  for (size_t i = 0; i < frames * (size_t)engine->format.channels; i++)
    out[i] = valid_render ? 1234 : 0;
  return frames;
}

#include "receiver_functions.h"

static void test_loss_and_relock(bool ptp, int channels) {
  memset(&receiver, 0, sizeof(receiver));
  receiver.engine_v2_ready = true;
  receiver.stream = &receiver;
  receiver.engine_v2.format.sample_rate = 44100;
  receiver.engine_v2.format.channels = channels;
  receiver.engine_v2_anchor_uses_ptp = ptp;
  receiver.engine_v2_anchor_pending = true;
  receiver.engine_v2_anchor_rtp = 100000;
  receiver.engine_v2_anchor_network_ns = 10000000000ULL;
  local_ns = 1000000000LL;
  offset_ns = 9000000000LL;
  locked = true;
  valid_render = false;

  int16_t out[9];
  out[8] = 32767;
  assert(audio_receiver_read(out, 4) == 4);
  assert(valid_render && rendered_rtp == 100000);
  assert(out[0] == 1234);

  /* Clock loses lock with a previously valid anchor. Local I2S time is nine
   * seconds behind sender time; it must never be used as sender time. */
  locked = false;
  local_ns += 1000000000LL;
  valid_render = false;
  memset(out, 0x7f, sizeof(out));
  out[4 * channels] = 32767;
  assert(audio_receiver_read(out, 4) == 4);
  assert(!valid_render && "unlocked clock must not advance a valid RTP map");
  assert(receiver.engine_v2_anchor_pending);
  for (size_t i = 0; i < 4U * (size_t)channels; i++) assert(out[i] == 0);
  assert(out[4 * channels] == 32767);

  /* Still unlocked: don't reinterpret the local time on repeat callbacks. */
  assert(audio_receiver_read(out, 4) == 4);
  assert(!valid_render);

  /* The original anchor becomes usable again without a new RTSP session. */
  locked = true;
  local_ns += 1000000000LL;
  assert(audio_receiver_read(out, 4) == 4);
  assert(valid_render && rendered_rtp == 188200);
  assert(!receiver.engine_v2_anchor_pending && out[0] == 1234);
}

int main(void) {
  test_loss_and_relock(true, 2);
  test_loss_and_relock(false, 1);
  puts("PTP/NTP clock loss and relock tests passed");
  return 0;
}
