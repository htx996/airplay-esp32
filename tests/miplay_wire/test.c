// SPDX-License-Identifier: MIT
#include "miplay_wire.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
  uint8_t h[9];miplay_frame_t f;
  assert(miplay_frame_header(h,0x1402,0x1234,40));
  const uint8_t expected[]={0x24,0x14,2,0x12,0x34,0,0,0,40};
  assert(!memcmp(h,expected,sizeof(h)));
  assert(miplay_frame_parse(h,9,&f)&&f.command==0x1402&&f.sequence==0x1234&&f.size==40);
  assert(!miplay_frame_parse(h,8,&f));
  h[5]=1;assert(!miplay_frame_parse(h,9,&f));
  assert(!miplay_frame_header(h,0,0,MIPLAY_MAX_CONTROL+1));
  uint8_t rtp[200]={0x80,33};rtp[12]=0x47;
  const uint8_t *ts;size_t n;
  assert(miplay_rtp_ts(rtp,sizeof(rtp),&ts,&n)&&ts==rtp+12&&n==188);
  rtp[12]=0;assert(!miplay_rtp_ts(rtp,sizeof(rtp),&ts,&n));
  assert(miplay_crc32_mpeg((const uint8_t *)"123456789",9)==0x0376e6e7U);
  puts("MiPlay wire tests passed");return 0;
}
