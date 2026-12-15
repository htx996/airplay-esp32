// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef enum {
  NETWORK_CODEC_UNKNOWN, NETWORK_CODEC_WAV, NETWORK_CODEC_MP3,
  NETWORK_CODEC_AAC, NETWORK_CODEC_FLAC, NETWORK_CODEC_TS
} network_codec_t;
network_codec_t network_codec_detect(const uint8_t *data, size_t len);
