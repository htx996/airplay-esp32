// SPDX-License-Identifier: GPL-3.0-or-later
#include "network_simple_decoder.h"
#include "esp_audio_simple_dec.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_audio_dec_default.h"
#include "decoder/impl/esp_aac_dec.h"
#include "esp_heap_caps.h"
#include <stdlib.h>

#define INPUT_BYTES 2048
#define PCM_BYTES 65536

static bool emit_pcm(const uint8_t *data, size_t len,
                     const esp_audio_simple_dec_info_t *info,
                     network_media_pcm_fn sink, void *ctx) {
  if ((info->channel != 1 && info->channel != 2) ||
      (info->bits_per_sample != 16 && info->bits_per_sample != 24 &&
       info->bits_per_sample != 32) ||
      (info->sample_rate != 44100 && info->sample_rate != 48000)) return false;
  const unsigned bytes = info->bits_per_sample / 8;
  const unsigned stride = bytes * info->channel;
  if (len % stride) return false;
  int16_t pcm[512];
  while (len) {
    size_t frames = len / stride;
    if (frames > 256) frames = 256;
    for (size_t i = 0; i < frames; ++i) {
      const uint8_t *p = data + i * stride;
      for (unsigned ch = 0; ch < 2; ++ch) {
        const uint8_t *s = p + (info->channel == 2 ? ch * bytes : 0);
        unsigned raw = (unsigned)s[bytes - 2] | ((unsigned)s[bytes - 1] << 8);
        pcm[2 * i + ch] = raw < 32768 ? (int16_t)raw : (int16_t)((int)raw - 65536);
      }
    }
    if (!sink(ctx, pcm, frames, info->sample_rate)) return false;
    data += frames * stride;
    len -= frames * stride;
  }
  return true;
}

bool network_simple_decode(network_codec_t codec, network_media_read_fn read,
                           void *read_ctx, network_media_pcm_fn sink, void *sink_ctx) {
  esp_audio_simple_dec_type_t type;
  switch (codec) {
  case NETWORK_CODEC_MP3: type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3; break;
  case NETWORK_CODEC_AAC: type = ESP_AUDIO_SIMPLE_DEC_TYPE_AAC; break;
  case NETWORK_CODEC_FLAC: type = ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC; break;
  case NETWORK_CODEC_TS: type = ESP_AUDIO_SIMPLE_DEC_TYPE_TS; break;
  default: return false;
  }
  uint8_t *input = heap_caps_malloc(INPUT_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  uint8_t *output = heap_caps_malloc(PCM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  esp_audio_simple_dec_handle_t dec = NULL;
  bool registered = false, parsers = false, success = false, heard = false;
  if (!input || !output || !read || !sink) goto done;
  if (esp_audio_dec_register_default() != ESP_AUDIO_ERR_OK) goto done;
  registered = true;
  if (esp_audio_simple_dec_register_default() != ESP_AUDIO_ERR_OK) goto done;
  parsers = true;
  esp_aac_dec_cfg_t aac_cfg = {0};
  aac_cfg.aac_plus_enable = true;
  esp_ts_dec_cfg_t ts_cfg = {0};
  ts_cfg.aac_plus_enable = true;
  esp_audio_simple_dec_cfg_t cfg = {.dec_type = type, .use_frame_dec = false};
  if (codec == NETWORK_CODEC_AAC) { cfg.dec_cfg = &aac_cfg; cfg.cfg_size = sizeof(aac_cfg); }
  if (codec == NETWORK_CODEC_TS) { cfg.dec_cfg = &ts_cfg; cfg.cfg_size = sizeof(ts_cfg); }
  if (esp_audio_simple_dec_open(&cfg, &dec) != ESP_AUDIO_ERR_OK) goto done;
  for (;;) {
    int n = read(read_ctx, input, INPUT_BYTES);
    if (n < 0 || n > INPUT_BYTES) goto done;
    esp_audio_simple_dec_raw_t raw = {.buffer = input, .len = (uint32_t)n, .eos = n == 0};
    unsigned no_progress = 0;
    do {
      raw.consumed = 0;
      esp_audio_simple_dec_out_t out = {.buffer = output, .len = PCM_BYTES};
      esp_audio_err_t err = esp_audio_simple_dec_process(dec, &raw, &out);
      if (err != ESP_AUDIO_ERR_OK) {
        if (n == 0 && heard) { success = true; }
        goto done;
      }
      if (raw.consumed > raw.len || out.decoded_size > PCM_BYTES) goto done;
      if (out.decoded_size) {
        esp_audio_simple_dec_info_t info = {0};
        if (esp_audio_simple_dec_get_info(dec, &info) != ESP_AUDIO_ERR_OK ||
            !emit_pcm(output, out.decoded_size, &info, sink, sink_ctx)) goto done;
        heard = true;
      }
      if (!raw.consumed) {
        if (!out.decoded_size) {
          if (raw.len) goto done;
          break;
        }
        if (++no_progress > 16) goto done;
      } else no_progress = 0;
      raw.buffer += raw.consumed;
      raw.len -= raw.consumed;
      if (n == 0 && !out.decoded_size) break;
    } while (raw.len || n == 0);
    if (n == 0) { success = heard; break; }
  }
done:
  if (dec) esp_audio_simple_dec_close(dec);
  if (parsers) esp_audio_simple_dec_unregister_default();
  if (registered) esp_audio_dec_unregister_default();
  free(input);
  free(output);
  return success;
}
