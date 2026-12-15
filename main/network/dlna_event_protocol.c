// SPDX-License-Identifier: GPL-3.0-or-later
#include "dlna_event_protocol.h"
#include <string.h>
#include <strings.h>

bool dlna_event_callback(const char *header, const char *peer, char *url, size_t cap) {
  if (!header || !peer || !url || !cap || strncmp(header, "<http://", 8)) return false;
  const char *end = strchr(header, '>');
  if (!end || end[1] || (size_t)(end - header - 1) >= cap) return false;
  const char *host = header + 8;
  size_t n = strcspn(host, ":/>");
  if (n != strlen(peer) || strncmp(host, peer, n)) return false;
  const char *p = host + n;
  if (*p == ':') {
    unsigned port = 0;
    ++p;
    if (*p < '0' || *p > '9') return false;
    while (*p >= '0' && *p <= '9') {
      port = port * 10 + (unsigned)(*p++ - '0');
      if (port > 65535) return false;
    }
    if (!port) return false;
  }
  if (*p != '/') return false;
  for (; p < end; ++p) {
    unsigned char ch = (unsigned char)*p;
    if (ch <= 32 || ch >= 127 || ch == '#' || ch == '<' || ch == '\\') return false;
  }
  memcpy(url, header + 1, (size_t)(end - header - 1));
  url[end - header - 1] = 0;
  return true;
}

unsigned dlna_event_timeout(const char *header) {
  if (!header || !*header || !strcasecmp(header, "Second-infinite")) return 1800;
  if (strncasecmp(header, "Second-", 7) || !header[7]) return 0;
  unsigned value = 0;
  for (const char *p = header + 7; *p; ++p) {
    if (*p < '0' || *p > '9') return 0;
    if (value < 1800) {
      value = value * 10 + (unsigned)(*p - '0');
      if (value > 1800) value = 1800;
    }
  }
  return value ? value : 0;
}
