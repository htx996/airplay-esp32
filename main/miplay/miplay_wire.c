// SPDX-License-Identifier: MIT
// See licenses/CastFabric-MIT.txt.
#include "miplay_wire.h"

bool miplay_frame_parse(const uint8_t *p, size_t n, miplay_frame_t *out) {
  if (!p || !out || n != MIPLAY_HEADER || p[0] != 0x24) return false;
  uint32_t size = ((uint32_t)p[5] << 24) | ((uint32_t)p[6] << 16) |
                  ((uint32_t)p[7] << 8) | p[8];
  if (size > MIPLAY_MAX_CONTROL) return false;
  *out = (miplay_frame_t){.command=(uint16_t)((p[1]<<8)|p[2]),
                         .sequence=(uint16_t)((p[3]<<8)|p[4]), .size=size};
  return true;
}
bool miplay_frame_header(uint8_t p[MIPLAY_HEADER], uint16_t cmd,
                         uint16_t seq, uint32_t size) {
  if (!p || size > MIPLAY_MAX_CONTROL) return false;
  p[0]=0x24; p[1]=cmd>>8; p[2]=cmd; p[3]=seq>>8; p[4]=seq;
  p[5]=size>>24; p[6]=size>>16; p[7]=size>>8; p[8]=size;
  return true;
}
bool miplay_rtp_ts(const uint8_t *p, size_t n, const uint8_t **ts, size_t *len) {
  if (!p || !ts || !len || n < 200 || n > MIPLAY_MAX_RTP ||
      p[0] != 0x80 || (p[1]&0x7f) != 33 || (n-12)%188) return false;
  for (size_t i=12; i<n; i+=188) if (p[i]!=0x47) return false;
  *ts=p+12; *len=n-12;
  return true;
}
uint32_t miplay_crc32_mpeg(const uint8_t *p, size_t n) {
  uint32_t crc=UINT32_MAX;
  while(n--) {
    crc ^= (uint32_t)*p++ << 24;
    for (int i=0;i<8;i++) crc = (crc<<1) ^ ((crc&0x80000000U)?0x04c11db7U:0);
  }
  return crc;
}
