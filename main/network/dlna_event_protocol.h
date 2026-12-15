// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>
#include <stddef.h>

// GENA callbacks may only target the actual private IPv4 subscription peer.
bool dlna_event_callback(const char *header, const char *peer, char *url, size_t cap);
unsigned dlna_event_timeout(const char *header);
