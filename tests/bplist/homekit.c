// SPDX-FileCopyrightText: 2026 airplay-esp32 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "plist.h"

#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
  if (argc == 2 && strcmp(argv[1], "remote") == 0) {
    uint8_t input[1024];
    size_t n = fread(input, 1, sizeof(input), stdin);
    int64_t remote = 0;
    return bplist_find_int_deep(input, n, "isRemoteControlOnly", &remote) &&
           remote == 1 ? 0 : 1;
  }
  static const char *pi = "12345678-1234-5678-9ABC-123456789ABC";
  static const char *device_name = "客厅🎵音箱";
  const uint8_t public_key[32] = {1, 2, 3};
  uint8_t out[1024];
  size_t len = bplist_build_homekit_configure(out, sizeof(out), pi,
                                               public_key, device_name, true);
  int64_t access = -1;
  char name[64] = {0};
  if (!len) { fprintf(stderr, "builder failed\n"); return 1; }
  if (!bplist_find_int(out, len, "Enable_HK_Access_Control", &access) ||
      access != 1) { fprintf(stderr, "access=%lld\n", (long long)access); return 1; }
  if (!bplist_find_string(out, len, "Device_Name", name, sizeof(name)) ||
      strcmp(name, device_name) != 0) {
    fprintf(stderr, "name=%s\n", name);
    return 1;
  }
  return fwrite(out, 1, len, stdout) == len ? 0 : 1;
}
