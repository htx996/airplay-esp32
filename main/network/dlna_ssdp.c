// SPDX-License-Identifier: GPL-3.0-or-later

#include "dlna_ssdp.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static const char renderer[] = "urn:schemas-upnp-org:device:MediaRenderer:1";
static const char *const targets[] = {
    "upnp:rootdevice", renderer,
    "urn:schemas-upnp-org:service:AVTransport:1",
    "urn:schemas-upnp-org:service:RenderingControl:1",
    "urn:schemas-upnp-org:service:ConnectionManager:1"};

static char lower(char ch) {
  return ch >= 'A' && ch <= 'Z' ? (char)(ch + 'a' - 'A') : ch;
}

static bool equal(const char *s, size_t n, const char *literal) {
  if (n != strlen(literal)) {
    return false;
  }
  for (size_t i = 0; i < n; i++) {
    if (lower(s[i]) != lower(literal[i])) {
      return false;
    }
  }
  return true;
}

static bool uuid_target(const char *s, size_t n) {
  if (n != 41 || !equal(s, 5, "uuid:")) return false;
  for (size_t i = 5; i < n; ++i) {
    char ch = lower(s[i]);
    if (i == 13 || i == 18 || i == 23 || i == 28) {
      if (ch != '-') return false;
    } else if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
  }
  return true;
}

static bool supported(const char *s, size_t n) {
  if (uuid_target(s, n)) return true;
  for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
    if (equal(s, n, targets[i])) {
      return true;
    }
  }
  return false;
}

int dlna_ssdp_search(const char *packet, size_t len, char *target, size_t cap) {
  static const char request[] = "M-SEARCH * HTTP/1.1\r\n";
  if (!packet || !target || !cap || len > 2048 ||
      len < sizeof(request) - 1 ||
      memcmp(packet, request, sizeof(request) - 1)) {
    return 0;
  }
  target[0] = 0;
  size_t pos = sizeof(request) - 1;
  bool man = false;
  bool st = false;
  bool done = false;
  while (pos < len) {
    const char *p = packet + pos;
    const char *end = memchr(p, '\n', len - pos);
    if (!end || end == p || end[-1] != '\r') {
      return 0;
    }
    pos += (size_t)(end - p) + 1;
    end--;
    if (end == p) {
      done = true;
      break;
    }
    const char *colon = memchr(p, ':', (size_t)(end - p));
    if (!colon) {
      return 0;
    }
    const char *v = colon + 1;
    while (v < end && (*v == ' ' || *v == '\t')) {
      v++;
    }
    while (end > v && (end[-1] == ' ' || end[-1] == '\t')) {
      end--;
    }
    size_t n = (size_t)(end - v);
    if (equal(p, (size_t)(colon - p), "MAN")) {
      if (man || !equal(v, n, "\"ssdp:discover\"")) {
        return 0;
      }
      man = true;
    } else if (equal(p, (size_t)(colon - p), "ST")) {
      if (st || n >= cap || (!supported(v, n) && !equal(v, n, "ssdp:all"))) {
        return 0;
      }
      memcpy(target, v, n);
      target[n] = 0;
      st = true;
    }
  }
  return done && man && st;
}

static bool safe_header(const char *s) {
  return s && *s && !strpbrk(s, "\r\n");
}

size_t dlna_ssdp_response(char *out, size_t cap, const char *ip,
                          unsigned port, const char *uuid, const char *target) {
  if (!out || !cap || !safe_header(ip) || !safe_header(uuid) ||
      !safe_header(target) || !port || port > 65535) {
    return 0;
  }
  // The caller should send one response per supported target for ssdp:all.
  if (!supported(target, strlen(target))) {
    return 0;
  }
  bool bare = uuid_target(target, strlen(target));
  if (bare && !equal(target + 5, strlen(target + 5), uuid)) return 0;
  int n = snprintf(out, cap,
                   "HTTP/1.1 200 OK\r\n"
                   "CACHE-CONTROL: max-age=120\r\n"
                   "EXT:\r\n"
                   "LOCATION: http://%s:%u/dlna/device.xml\r\n"
                   "SERVER: ESP-IDF UPnP/1.0 AirPlayESP32/1.0\r\n"
                   "ST: %s\r\n"
                   "USN: uuid:%s%s%s\r\n\r\n",
                   ip, port, target, uuid, bare ? "" : "::", bare ? "" : target);
  return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

size_t dlna_ssdp_notify(char *out, size_t cap, const char *ip, unsigned port,
                        const char *uuid, const char *target, int alive) {
  if (!out || !cap || !safe_header(ip) || !safe_header(uuid) ||
      !safe_header(target) || !port || port > 65535 ||
      !supported(target, strlen(target))) return 0;
  bool bare = uuid_target(target, strlen(target));
  if (bare && !equal(target + 5, strlen(target + 5), uuid)) return 0;
  int n;
  if (alive) {
    n = snprintf(out, cap, "NOTIFY * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
        "CACHE-CONTROL: max-age=120\r\nLOCATION: http://%s:%u/dlna/device.xml\r\n"
        "NT: %s\r\nNTS: ssdp:alive\r\nSERVER: ESP-IDF UPnP/1.0 AirPlayESP32/1.0\r\n"
        "USN: uuid:%s%s%s\r\n\r\n", ip, port, target, uuid, bare ? "" : "::", bare ? "" : target);
  } else {
    n = snprintf(out, cap, "NOTIFY * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
        "NT: %s\r\nNTS: ssdp:byebye\r\nUSN: uuid:%s%s%s\r\n\r\n",
        target, uuid, bare ? "" : "::", bare ? "" : target);
  }
  return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
