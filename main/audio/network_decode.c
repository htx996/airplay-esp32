// SPDX-License-Identifier: GPL-3.0-or-later
#include "network_decode.h"
#include <string.h>

network_codec_t network_codec_detect(const uint8_t *data, size_t len) {
  if (!data) return NETWORK_CODEC_UNKNOWN;
  if (len >= 12 && !memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WAVE", 4))
    return NETWORK_CODEC_WAV;
  if (len >= 4 && !memcmp(data, "fLaC", 4)) return NETWORK_CODEC_FLAC;
  if (len >= 3 && !memcmp(data, "ID3", 3)) return NETWORK_CODEC_MP3;
  if (len >= 4 && data[0] == 0xff && (data[1] & 0xe0) == 0xe0) {
    if ((data[1] & 0xf6) == 0xf0 && ((data[2] >> 2) & 15) != 15)
      return NETWORK_CODEC_AAC;
    unsigned version = (data[1] >> 3) & 3;
    unsigned layer = (data[1] >> 1) & 3;
    unsigned bitrate = data[2] >> 4;
    unsigned rate = (data[2] >> 2) & 3;
    if (version != 1 && layer != 0 && bitrate != 0 && bitrate != 15 && rate != 3)
      return NETWORK_CODEC_MP3;
  }
  return NETWORK_CODEC_UNKNOWN;
}
