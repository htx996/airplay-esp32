// SPDX-License-Identifier: GPL-3.0-or-later
#include "dlna_ssdp.h"
#include "dlna_event_protocol.h"
#include "network_wav.h"
#include "network_decode.h"
#include "network_format.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
  const uint8_t *data;
  size_t len;
  size_t pos;
} reader_t;

static bool pull(void *ctx, void *dst, size_t len) {
  reader_t *r = ctx;
  if (len > r->len - r->pos) {
    return false;
  }
  memcpy(dst, r->data + r->pos, len);
  r->pos += len;
  return true;
}

int main(void) {
  const uint8_t wav[] = {
    'R','I','F','F', 40,0,0,0, 'W','A','V','E',
    'f','m','t',' ',16,0,0,0, 1,0,1,0, 0x80,0xbb,0,0,
    0x00,0x77,1,0, 2,0,16,0,
    'd','a','t','a',4,0,0,0, 0,0x80,0xff,0x7f
  };
  reader_t r = {wav, sizeof(wav), 0};
  network_wav_t fmt;
  assert(network_wav_open(&fmt, pull, &r));
  assert(fmt.sample_rate == 48000 && fmt.frames_left == 2);
  int32_t pcm[4];
  size_t n;
  assert(network_wav_read(&fmt, pull, &r, pcm, 2, &n));
  assert(n == 2 && pcm[0] == INT32_MIN && pcm[1] == INT32_MIN &&
         pcm[2] == 2147418112 && pcm[3] == 2147418112);
  assert(network_wav_read(&fmt, pull, &r, pcm, 2, &n) && !n);
  r = (reader_t){wav, 30, 0};
  assert(!network_wav_open(&fmt, pull, &r));
  r = (reader_t){wav, sizeof(wav) - 1, 0};
  assert(network_wav_open(&fmt, pull, &r));
  assert(!network_wav_read(&fmt, pull, &r, pcm, 2, &n));
  const char search[] = "M-SEARCH * HTTP/1.1\r\n"
                        "MAN: \"ssdp:discover\"\r\n"
                        "ST: urn:schemas-upnp-org:device:MediaRenderer:1\r\n\r\n";
  char target[100], response[512];
  assert(dlna_ssdp_search(search, strlen(search), target, sizeof(target)));
  assert(dlna_ssdp_response(response, sizeof(response), "192.168.1.20",
                            8080, "example", target));
  assert(strstr(response, "http://192.168.1.20:8080/dlna/device.xml"));
  assert(!dlna_ssdp_search(search, strlen(search) - 1, target, sizeof(target)));
  assert(!dlna_ssdp_response(response, 10, "192.168.1.20", 8080, "example",
                             "upnp:rootdevice"));
  assert(!dlna_ssdp_response(response, sizeof(response), "x\r\n", 8080,
                             "example", "upnp:rootdevice"));
  const char uuid[] = "3ebc4380-5c63-4e8f-9a01-0123456789ab";
  const char udn[] = "uuid:3ebc4380-5c63-4e8f-9a01-0123456789ab";
  const char uuid_search[] = "M-SEARCH * HTTP/1.1\r\nMAN: \"ssdp:discover\"\r\n"
      "ST: uuid:3ebc4380-5c63-4e8f-9a01-0123456789ab\r\n\r\n";
  assert(dlna_ssdp_search(uuid_search, strlen(uuid_search), target, sizeof(target)));
  assert(dlna_ssdp_response(response, sizeof(response), "192.168.1.20", 8080, uuid, udn));
  assert(strstr(response, "USN: uuid:3ebc4380-5c63-4e8f-9a01-0123456789ab\r\n"));
  assert(!dlna_ssdp_response(response, sizeof(response), "192.168.1.20", 8080, "other", udn));
  assert(dlna_ssdp_notify(response, sizeof(response), "192.168.1.20", 8080, uuid, udn, 1));
  assert(strstr(response, "NTS: ssdp:alive\r\n"));
  assert(dlna_ssdp_notify(response, sizeof(response), "192.168.1.20", 8080, uuid, udn, 0));
  assert(strstr(response, "NTS: ssdp:byebye\r\n"));
  assert(!dlna_ssdp_notify(response, 10, "192.168.1.20", 8080, uuid, udn, 1));
  assert(dlna_event_timeout("Second-300") == 300);
  assert(dlna_event_timeout("Second-infinite") == 1800);
  assert(dlna_event_timeout("Second-9999999999999") == 1800);
  assert(!dlna_event_timeout("Second-0") && !dlna_event_timeout("Second-12x"));
  assert(dlna_event_callback("<http://192.168.1.2:8080/event>", "192.168.1.2", response, sizeof(response)));
  assert(!strcmp(response, "http://192.168.1.2:8080/event"));
  assert(!dlna_event_callback("<http://192.168.1.3:8080/event>", "192.168.1.2", response, sizeof(response)));
  assert(!dlna_event_callback("<http://192.168.1.2:99999/event>", "192.168.1.2", response, sizeof(response)));
  assert(!dlna_event_callback("<http://192.168.1.2/a><http://192.168.1.2/b>", "192.168.1.2", response, sizeof(response)));
  const uint8_t mp3[] = {0xff, 0xfb, 0x90, 0x64};
  const uint8_t aac[] = {0xff, 0xf1, 0x50, 0x80};
  assert(network_codec_detect(mp3, sizeof(mp3)) == NETWORK_CODEC_MP3);
  assert(network_codec_detect(aac, sizeof(aac)) == NETWORK_CODEC_AAC);
  assert(network_codec_detect((const uint8_t *)"fLaC", 4) == NETWORK_CODEC_FLAC);
  assert(network_codec_detect(wav, sizeof(wav)) == NETWORK_CODEC_WAV);
  assert(network_codec_detect(mp3, 1) == NETWORK_CODEC_UNKNOWN);
  const uint8_t wav24[] = {
    'R','I','F','F', 42,0,0,0, 'W','A','V','E',
    'f','m','t',' ',16,0,0,0, 1,0,1,0, 0x00,0x77,1,0,
    0x00,0x65,4,0, 3,0,24,0,
    'd','a','t','a',6,0,0,0, 0x01,0x00,0x80,0x01,0x00,0x00
  };
  r = (reader_t){wav24, sizeof(wav24), 0};
  assert(network_wav_open(&fmt, pull, &r));
  assert(fmt.sample_rate == 96000 && fmt.bits == 24);
  assert(network_wav_read(&fmt, pull, &r, pcm, 2, &n));
  assert(n == 2 && pcm[0] == INT32_MIN + 256 && pcm[1] == pcm[0] &&
         pcm[2] == 256 && pcm[3] == 256);
  const uint8_t sample24[] = {0x01,0x00,0x80};
  const uint8_t sample32[] = {0x01,0x00,0x00,0x80};
  assert(network_sample_q31(sample24, 3) == INT32_MIN + 256);
  assert(network_sample_q31(sample32, 4) == INT32_MIN + 1);
  assert(network_quantize_q31(INT32_MAX, 24) == 2147483392);
  assert(network_quantize_q31(INT32_MIN, 16) == INT32_MIN);
  assert(network_quantize_q31(0x12345678, 24) == 0x12345600);
  assert(network_quantize_q31(0x12345678, 32) == 0x12345678);
  assert(network_format_valid(192000, 24) && network_format_valid(0, 0));
  assert(!network_format_valid(12345, 24) && !network_format_valid(44100, 20));
  puts("Network WAV, codec detection and SSDP tests passed");
  return 0;
}
