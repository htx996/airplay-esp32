// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "network_decode.h"
#include "network_wav.h"
/* Read returns positive bytes, 0 for confirmed EOF, -1 for failure.
 * Sink consumes all PCM frames or aborts; samples are stereo signed Q31. */
typedef int (*network_media_read_fn)(void *ctx, uint8_t *data, size_t max);
typedef bool (*network_media_pcm_fn)(void *ctx, const int32_t *pcm,
                                     size_t frames, uint32_t rate, unsigned bits);
bool network_simple_decode(network_codec_t codec, network_media_read_fn read,
                           void *read_ctx, network_media_pcm_fn sink, void *sink_ctx);
