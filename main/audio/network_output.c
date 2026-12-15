// SPDX-License-Identifier: GPL-3.0-or-later
#include "network_output.h"
#include "audio_output.h"
#include "network_pcm.h"
#include "network_format.h"
#include "resampler.h"
#include "settings.h"
#include "playback_control.h"
#include "rtsp_server.h"
#include "wifi.h"

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <stdlib.h>
#include <string.h>

#define CAPACITY 8192

static SemaphoreHandle_t lock, claim_serial;
static uint64_t rendered;
static uint32_t underruns, claims, rejected_claims;
static network_pcm_t fifo;
static playback_source_t owner;
static uint64_t token;
static bool cancelled, paused, ready, draining;
static bool network_active;
static uint32_t input_rate, target_rate;
static unsigned input_bits, target_bits;
static Resample *converter;
static float *convert_in, *convert_out;
static int32_t *convert_pcm;
#define CONVERT_IN 128
#define CONVERT_OUT 4096

esp_err_t network_output_init(void) {
  if (lock) return ESP_OK;
  int32_t *storage = heap_caps_malloc(CAPACITY * 2 * sizeof(int32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  SemaphoreHandle_t mutex = xSemaphoreCreateMutex();
  SemaphoreHandle_t serial = xSemaphoreCreateMutex();
  if (!storage || !mutex || !serial || !network_pcm_init(&fifo, storage, CAPACITY)) {
    if (mutex) vSemaphoreDelete(mutex);
    if (serial) vSemaphoreDelete(serial);
    free(storage);
    return ESP_ERR_NO_MEM;
  }
  claim_serial = serial;
  lock = mutex;
  return ESP_OK;
}

bool network_output_claim(playback_source_t source) {
  if (!lock || (source != PLAYBACK_SOURCE_DLNA && source != PLAYBACK_SOURCE_MIPLAY))
    return false;
  if (xSemaphoreTake(claim_serial, pdMS_TO_TICKS(1000)) != pdTRUE) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  bool available = owner == PLAYBACK_SOURCE_NONE;
  if (!available && owner == source) {
    xSemaphoreGive(lock);
    xSemaphoreGive(claim_serial);
    return false;
  }
  if (!available) cancelled = true;
  xSemaphoreGive(lock);
  for (unsigned i = 0; !available && i < 60; ++i) {
    vTaskDelay(pdMS_TO_TICKS(50));
    xSemaphoreTake(lock, portMAX_DELAY);
    available = owner == PLAYBACK_SOURCE_NONE;
    xSemaphoreGive(lock);
  }
  bool ok = available && rtsp_server_claim_network_audio();
  if (ok) {
    xSemaphoreTake(lock, portMAX_DELAY);
    owner = source;
    __atomic_store_n(&network_active, true, __ATOMIC_RELEASE);
    token = 0;
    rendered = 0;
    input_rate = target_rate = 0;
    input_bits = target_bits = 0;
    claims++;
    underruns = 0;
    cancelled = paused = ready = draining = false;
    xSemaphoreGive(lock);
  }
  if (!ok) {
    xSemaphoreTake(lock, portMAX_DELAY);
    rejected_claims++;
    xSemaphoreGive(lock);
  }
  xSemaphoreGive(claim_serial);
  return ok;
}

bool network_output_cancelled(playback_source_t source) {
  if (!lock) return true;
  xSemaphoreTake(lock, portMAX_DELAY);
  bool stop = owner != source || cancelled;
  xSemaphoreGive(lock);
  return stop || !wifi_is_connected() || rtsp_server_network_audio_cancelled();
}

bool network_output_started(playback_source_t source) {
  if (!lock) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  bool started = owner == source && token && !cancelled;
  xSemaphoreGive(lock);
  return started;
}

void network_output_cancel(playback_source_t source) {
  if (!lock) return;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (owner == source) cancelled = true;
  xSemaphoreGive(lock);
}

bool network_output_is_paused(playback_source_t source) {
  if (!lock) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  bool result = owner == source && paused && !cancelled;
  xSemaphoreGive(lock);
  return result;
}

static void set_paused_locked(bool pause) {
  paused = pause;
  // A live MiPlay source may continue sending while locally paused.
  // Drop queued audio and rebuffer on resume, rather than replaying stale PCM.
  if (owner == PLAYBACK_SOURCE_MIPLAY && token) {
    fifo.read_pos = 0;
    fifo.used = 0;
    ready = false;
  }
}

void network_output_pause(playback_source_t source, bool pause) {
  if (!lock) return;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (owner == source && !cancelled && paused != pause) {
    set_paused_locked(pause);
    if (token) playback_events_emit(source, pause ? PLAYBACK_EVENT_PAUSED :
                                    PLAYBACK_EVENT_PLAYING, NULL);
  }
  xSemaphoreGive(lock);
}

unsigned network_output_position_secs(playback_source_t source) {
  if (!lock) return 0;
  xSemaphoreTake(lock, portMAX_DELAY);
  unsigned secs = owner == source && token && fifo.rate ?
                  (unsigned)(rendered / fifo.rate) : 0;
  xSemaphoreGive(lock);
  return secs;
}

void network_output_toggle_pause(playback_source_t source) {
  if (!lock) return;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (owner == source && token && !cancelled) {
    set_paused_locked(!paused);
    playback_events_emit(source, paused ? PLAYBACK_EVENT_PAUSED :
                         PLAYBACK_EVENT_PLAYING, NULL);
  }
  xSemaphoreGive(lock);
}

bool network_output_render(int32_t *out, size_t frames, uint32_t rate,
                           size_t *written, unsigned *bits) {
  *written = 0;
  *bits = 32;
  if (!lock || !__atomic_load_n(&network_active, __ATOMIC_ACQUIRE)) return false;
  if (xSemaphoreTake(lock, 0) != pdTRUE) return true;
  if (owner == PLAYBACK_SOURCE_NONE) {
    xSemaphoreGive(lock);
    return false;
  }
  if (target_bits) *bits = target_bits;
  size_t n = rate == fifo.rate && ready && !paused && !cancelled ?
             network_pcm_read(&fifo, token, out, frames) : 0;
  rendered += n;
  if (!fifo.used && !draining && ready && !paused && !cancelled) {
    if (n < frames) underruns++;
    ready = false;
  }
  *written = n;
  xSemaphoreGive(lock);
  return true;
}

static bool push_native(playback_source_t source, const int32_t *pcm,
                        size_t frames, uint32_t rate) {
  if (!pcm || !frames || network_output_cancelled(source)) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (owner != source || cancelled) {
    xSemaphoreGive(lock);
    return false;
  }
  bool first = !token;
  if (first) token = network_pcm_begin(&fifo, source, rate);
  bool valid = token && fifo.rate == rate;
  xSemaphoreGive(lock);
  if (!valid) return false;
  if (first) {
    playback_control_set_source(source);
    playback_events_emit(source, PLAYBACK_EVENT_CONNECTED, NULL);
    audio_output_set_source_rate((int)rate);
    audio_output_flush();
    /* Wait for the writer to accept the requested clock. A rejected clock
     * must not leave the producer blocked forever on a full FIFO. */
    for (unsigned i = 0; i < 100 && audio_output_current_rate() != rate; ++i) {
      if (network_output_cancelled(source)) return false;
      vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (audio_output_current_rate() != rate) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    playback_events_emit(source, paused ? PLAYBACK_EVENT_PAUSED :
                         PLAYBACK_EVENT_PLAYING, NULL);
    xSemaphoreGive(lock);
  }
  unsigned stalled = 0;
  while (frames && !network_output_cancelled(source)) {
    xSemaphoreTake(lock, portMAX_DELAY);
    bool waiting_pause = paused;
    size_t n = paused ? (source == PLAYBACK_SOURCE_MIPLAY ? frames : 0) :
                       network_pcm_write(&fifo, token, pcm, frames);
    if (fifo.used >= (rate / 25u > CAPACITY / 2 ? CAPACITY / 2 : rate / 25u)) ready = true;
    xSemaphoreGive(lock);
    if (n || waiting_pause) stalled = 0;
    else if (++stalled >= 300) return false;
    pcm += n * 2;
    frames -= n;
    if (frames) vTaskDelay(pdMS_TO_TICKS(10));
  }
  return frames == 0;
}

static void converter_free(void) {
  if (converter) resampleFree(converter);
  converter = NULL;
  free(convert_in); convert_in = NULL;
  free(convert_out); convert_out = NULL;
  free(convert_pcm); convert_pcm = NULL;
}
static bool converter_init(uint32_t from, uint32_t to) {
  if (from == to) return true;
  converter = resampleFixedRatioInit(2, 28, 256, from, to, 0,
      SUBSAMPLE_INTERPOLATE | INCLUDE_LOWPASS | BLACKMAN_HARRIS);
  convert_in = heap_caps_malloc(CONVERT_IN * 2 * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  convert_out = heap_caps_malloc(CONVERT_OUT * 2 * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  convert_pcm = heap_caps_malloc(CONVERT_OUT * 2 * sizeof(int32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return converter && convert_in && convert_out && convert_pcm;
}
bool network_output_push(playback_source_t source, const int32_t *pcm,
                         size_t frames, uint32_t rate, unsigned bits) {
  if (!pcm || !frames || !network_rate_valid(rate) || !network_bits_valid(bits) ||
      network_output_cancelled(source)) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (owner != source || cancelled) {
    xSemaphoreGive(lock);
    return false;
  }
  bool first = !input_rate;
  if (first) {
    uint32_t format = settings_network_format();
    input_rate = rate;
    input_bits = bits;
    target_rate = format & 0xfffffu;
    target_bits = format >> 20;
    if (!target_rate) target_rate = rate;
    if (!target_bits) target_bits = bits;
  }
  bool valid = input_rate == rate && input_bits == bits;
  uint32_t out_rate = target_rate;
  xSemaphoreGive(lock);
  if (!valid || (first && !converter_init(rate, out_rate))) return false;
  if (rate == out_rate) return push_native(source, pcm, frames, rate);
  if (!converter) return false;
  double ratio = (double)out_rate / rate;
  while (frames && !network_output_cancelled(source)) {
    size_t n = frames < CONVERT_IN ? frames : CONVERT_IN;
    for (size_t i = 0; i < n * 2; ++i)
      convert_in[i] = (float)pcm[i] * (1.0f / 2147483648.0f);
    ResampleResult result = resampleProcessInterleaved(converter, convert_in,
        (int)n, convert_out, CONVERT_OUT, ratio);
    if (result.input_used != n || result.output_generated > CONVERT_OUT) return false;
    for (size_t i = 0; i < result.output_generated * 2u; ++i) {
      float v = convert_out[i] * 2147483648.0f;
      convert_pcm[i] = v >= 2147483648.0f ? INT32_MAX :
                       v <= -2147483648.0f ? INT32_MIN : (int32_t)v;
    }
    if (result.output_generated && !push_native(source, convert_pcm, result.output_generated, out_rate))
      return false;
    pcm += n * 2;
    frames -= n;
  }
  return frames == 0;
}

/* Called exactly once by the task that owns the claim, after its last write. */
void network_output_finish(playback_source_t source, bool drain) {
  if (!lock) return;
  xSemaphoreTake(lock, portMAX_DELAY);
  bool mine = owner == source;
  xSemaphoreGive(lock);
  if (!mine) return;
  if (converter && drain && !network_output_cancelled(source)) {
    double ratio = (double)target_rate / input_rate;
    ResampleResult result = resampleProcessInterleaved(converter, NULL, -1,
        convert_out, CONVERT_OUT, ratio);
    if (result.output_generated <= CONVERT_OUT) {
      for (size_t i = 0; i < result.output_generated * 2u; ++i) {
        float v = convert_out[i] * 2147483648.0f;
        convert_pcm[i] = v >= 2147483648.0f ? INT32_MAX :
                         v <= -2147483648.0f ? INT32_MIN : (int32_t)v;
      }
      if (result.output_generated)
        (void)push_native(source, convert_pcm, result.output_generated, target_rate);
    }
  }
  converter_free();
  for (unsigned i = 0; drain && i < 300 && !network_output_cancelled(source); ++i) {
    xSemaphoreTake(lock, portMAX_DELAY);
    bool done = !fifo.used || paused;
    draining = true;
    ready = true;
    xSemaphoreGive(lock);
    if (done) break;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  xSemaphoreTake(lock, portMAX_DELAY);
  cancelled = true;
  if (token) {
    audio_output_flush();
    network_pcm_end(&fifo, token);
    token = 0;
    playback_events_clear(source);
    playback_control_set_source(PLAYBACK_SOURCE_AIRPLAY);
  }
  ready = paused = draining = false;
  input_rate = target_rate = 0;
  input_bits = target_bits = 0;
  owner = PLAYBACK_SOURCE_NONE;
  __atomic_store_n(&network_active, false, __ATOMIC_RELEASE);
  rtsp_server_release_network_audio();
  xSemaphoreGive(lock);
}

void network_output_get_stats(network_output_stats_t *out) {
  if (!out) return;
  memset(out, 0, sizeof(*out));
  if (!lock) return;
  xSemaphoreTake(lock, portMAX_DELAY);
  out->source = owner;
  out->paused = paused;
  out->ready = ready;
  out->cancelled = owner != PLAYBACK_SOURCE_NONE && cancelled;
  out->sample_rate = input_rate;
  out->output_rate = token ? fifo.rate : 0;
  out->input_bits = input_bits;
  out->output_bits = target_bits;
  out->buffered_frames = fifo.used;
  out->rendered_frames = rendered;
  out->underruns = underruns;
  out->claims = claims;
  out->rejected_claims = rejected_claims;
  xSemaphoreGive(lock);
}
