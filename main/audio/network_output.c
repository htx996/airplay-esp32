// SPDX-License-Identifier: GPL-3.0-or-later
#include "network_output.h"
#include "audio_output.h"
#include "network_pcm.h"
#include "playback_control.h"
#include "rtsp_server.h"
#include "wifi.h"

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <stdlib.h>

#define CAPACITY 8192

static SemaphoreHandle_t lock;
static network_pcm_t fifo;
static playback_source_t owner;
static uint64_t token;
static bool cancelled, paused, ready;

esp_err_t network_output_init(void) {
  if (lock) return ESP_OK;
  int16_t *storage = heap_caps_malloc(CAPACITY * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  SemaphoreHandle_t mutex = xSemaphoreCreateMutex();
  if (!storage || !mutex || !network_pcm_init(&fifo, storage, CAPACITY)) {
    if (mutex) vSemaphoreDelete(mutex);
    free(storage);
    return ESP_ERR_NO_MEM;
  }
  lock = mutex;
  return ESP_OK;
}

bool network_output_claim(playback_source_t source) {
  if (!lock || (source != PLAYBACK_SOURCE_DLNA && source != PLAYBACK_SOURCE_MIPLAY)) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  bool ok = owner == PLAYBACK_SOURCE_NONE && rtsp_server_claim_network_audio();
  if (ok) {
    owner = source;
    token = 0;
    cancelled = paused = ready = false;
  }
  xSemaphoreGive(lock);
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

void network_output_pause(playback_source_t source, bool pause) {
  if (!lock) return;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (owner == source && !cancelled && paused != pause) {
    paused = pause;
    if (token) playback_events_emit(source, pause ? PLAYBACK_EVENT_PAUSED :
                                    PLAYBACK_EVENT_PLAYING, NULL);
  }
  xSemaphoreGive(lock);
}

static size_t render(int16_t *out, size_t frames) {
  if (xSemaphoreTake(lock, 0) != pdTRUE) return 0;
  size_t n = ready && !paused && !cancelled ?
             network_pcm_read(&fifo, token, out, frames) : 0;
  xSemaphoreGive(lock);
  return n;
}

bool network_output_push(playback_source_t source, const int16_t *pcm,
                         size_t frames, uint32_t rate) {
  if (!pcm || !frames || network_output_cancelled(source) ||
      (rate != 44100 && rate != 48000)) return false;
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
    audio_output_set_source(render);
    xSemaphoreTake(lock, portMAX_DELAY);
    playback_events_emit(source, paused ? PLAYBACK_EVENT_PAUSED :
                         PLAYBACK_EVENT_PLAYING, NULL);
    xSemaphoreGive(lock);
  }
  while (frames && !network_output_cancelled(source)) {
    xSemaphoreTake(lock, portMAX_DELAY);
    size_t n = paused ? 0 : network_pcm_write(&fifo, token, pcm, frames);
    if (fifo.used >= 2048) ready = true;
    xSemaphoreGive(lock);
    pcm += n * 2;
    frames -= n;
    if (frames) vTaskDelay(pdMS_TO_TICKS(10));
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
  for (unsigned i = 0; drain && i < 300 && !network_output_cancelled(source); ++i) {
    xSemaphoreTake(lock, portMAX_DELAY);
    bool done = !fifo.used || paused;
    ready = true;
    xSemaphoreGive(lock);
    if (done) break;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  xSemaphoreTake(lock, portMAX_DELAY);
  cancelled = true;
  if (token) {
    audio_output_set_source(NULL);
    audio_output_flush();
    network_pcm_end(&fifo, token);
    token = 0;
    playback_events_clear(source);
    playback_control_set_source(PLAYBACK_SOURCE_AIRPLAY);
  }
  ready = paused = false;
  owner = PLAYBACK_SOURCE_NONE;
  rtsp_server_release_network_audio();
  xSemaphoreGive(lock);
}
