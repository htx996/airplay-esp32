// SPDX-License-Identifier: MIT
// Based on public wire structures documented by CastFabric contributors.
// See licenses/CastFabric-MIT.txt.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define MIPLAY_HEADER 9
#define MIPLAY_MAX_CONTROL 8192
#define MIPLAY_MAX_RTP (12 + 188 * 7)
typedef struct {
  uint16_t command;
  uint16_t sequence;
  uint32_t size;
} miplay_frame_t;
bool miplay_frame_parse(const uint8_t *bytes, size_t len, miplay_frame_t *frame);
bool miplay_frame_header(uint8_t bytes[MIPLAY_HEADER], uint16_t command,
                         uint16_t sequence, uint32_t size);
bool miplay_rtp_ts(const uint8_t *packet, size_t len,
                   const uint8_t **ts, size_t *ts_len);
uint32_t miplay_crc32_mpeg(const uint8_t *data, size_t size);
