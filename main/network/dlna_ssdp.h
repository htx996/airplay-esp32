// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>

/* Parse a bounded SSDP M-SEARCH datagram. Returns zero for unrelated or
 * malformed packets; otherwise fills target with the requested ST. */
int dlna_ssdp_search(const char *packet, size_t len, char *target, size_t cap);

/* Format an HTTP/1.1 SSDP response. ip and uuid must be trusted local
 * configuration, not user-supplied header text. Returns length, or zero. */
size_t dlna_ssdp_response(char *out, size_t cap, const char *ip,
                          unsigned port, const char *uuid, const char *target);

/* Format multicast SSDP alive/byebye for a supported service or this UUID. */
size_t dlna_ssdp_notify(char *out, size_t cap, const char *ip, unsigned port,
                        const char *uuid, const char *target, int alive);
