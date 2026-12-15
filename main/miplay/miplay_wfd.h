// SPDX-License-Identifier: MIT
// Protocol reference: CastFabric, licenses/CastFabric-MIT.txt.
#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef bool (*miplay_cancel_fn)(void *ctx);
typedef void (*miplay_started_fn)(void *ctx);
bool miplay_wfd_run(const char *peer,uint16_t port,miplay_cancel_fn cancelled,
                    miplay_started_fn started,void *ctx);
