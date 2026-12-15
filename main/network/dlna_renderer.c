// SPDX-License-Identifier: GPL-3.0-or-later
/* Experimental LAN WAV renderer. Not a DLNA-certified implementation. */
#include "dlna_renderer.h"
#include "audio_output.h"
#include "dlna_ssdp.h"
#include "network_pcm.h"
#include "network_wav.h"
#include "network_simple_decoder.h"
#include "web_server.h"
#include "settings.h"
#include "playback_control.h"
#include "rtsp_server.h"
#include "wifi.h"

#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define PORT 8080
#define CAPACITY 8192
#define AV "urn:schemas-upnp-org:service:AVTransport:1"
#define RC "urn:schemas-upnp-org:service:RenderingControl:1"
#define CM "urn:schemas-upnp-org:service:ConnectionManager:1"
#define DEVICE "urn:schemas-upnp-org:device:MediaRenderer:1"
static const char *TAG = "dlna";
static SemaphoreHandle_t lock;
static httpd_handle_t server;
static network_pcm_t fifo;
static uint64_t token;
static bool busy, stopping, paused, ready;
static char uri[1024], uuid[40];

static bool cancelled(void) {
  xSemaphoreTake(lock, portMAX_DELAY);
  bool result = stopping;
  xSemaphoreGive(lock);
  return result || !wifi_is_connected();
}

static size_t render(int16_t *out, size_t frames) {
  if (xSemaphoreTake(lock, 0) != pdTRUE) return 0;
  size_t n = ready && !paused && !stopping ?
      network_pcm_read(&fifo, token, out, frames) : 0;
  xSemaphoreGive(lock);
  return n;
}

typedef struct {
  esp_http_client_handle_t http;
  uint8_t prefix[12];
  size_t offset;
} media_input_t;

static int media_read(void *ctx, uint8_t *dst, size_t bytes) {
  media_input_t *in = ctx;
  if (cancelled()) return -1;
  if (in->offset < sizeof(in->prefix)) {
    size_t n = sizeof(in->prefix) - in->offset;
    if (n > bytes) n = bytes;
    memcpy(dst, in->prefix + in->offset, n);
    in->offset += n;
    return (int)n;
  }
  int n = esp_http_client_read(in->http, (char *)dst, (int)bytes);
  if (n == 0 && !esp_http_client_is_complete_data_received(in->http)) return -1;
  return n;
}

static bool pull(void *ctx, void *dst, size_t bytes) {
  uint8_t *p = dst;
  while (bytes) {
    int n = media_read(ctx, p, bytes);
    if (n <= 0) return false;
    p += n;
    bytes -= (size_t)n;
  }
  return true;
}

static bool enqueue(void *ctx, const int16_t *pcm, size_t frames, uint32_t rate) {
  (void)ctx;
  if (cancelled() || (rate != 44100 && rate != 48000)) return false;
  if (!token) {
    xSemaphoreTake(lock, portMAX_DELAY);
    token = network_pcm_begin(&fifo, PLAYBACK_SOURCE_DLNA, rate);
    xSemaphoreGive(lock);
    if (!token) return false;
    playback_control_set_source(PLAYBACK_SOURCE_DLNA);
    playback_events_emit(PLAYBACK_SOURCE_DLNA, PLAYBACK_EVENT_CONNECTED, NULL);
    audio_output_set_source_rate((int)rate);
    audio_output_flush();
    audio_output_set_source(render);
    playback_events_emit(PLAYBACK_SOURCE_DLNA, PLAYBACK_EVENT_PLAYING, NULL);
  }
  while (frames && !cancelled()) {
    xSemaphoreTake(lock, portMAX_DELAY);
    if (rate != fifo.rate) {
      xSemaphoreGive(lock);
      return false;
    }
    size_t n = paused ? 0 : network_pcm_write(&fifo, token, pcm, frames);
    if (fifo.used >= 2048) ready = true;
    xSemaphoreGive(lock);
    pcm += n * 2;
    frames -= n;
    if (frames) vTaskDelay(pdMS_TO_TICKS(10));
  }
  return frames == 0;
}

/* Restrict the experimental profile to private IPv4 HTTP media servers. */
static bool allowed(const char *s) {
  if (strncmp(s, "http://", 7) || strpbrk(s, "\r\n\t @#")) return false;
  const char *host = s + 7;
  size_t n = strcspn(host, ":/");
  char ip[16];
  if (!n || n >= sizeof(ip)) return false;
  memcpy(ip, host, n);
  ip[n] = 0;
  struct in_addr addr;
  if (inet_pton(AF_INET, ip, &addr) != 1) return false;
  uint32_t a = ntohl(addr.s_addr);
  if ((a >> 24) != 10 && (a >> 20) != 0xac1 && (a >> 16) != 0xc0a8)
    return false;
  const char *path = host + n;
  if (*path == ':') {
    char *end;
    unsigned long port = strtoul(path + 1, &end, 10);
    if (!port || port > 65535 || end == path + 1) return false;
    path = end;
  }
  return *path == '/';
}

static void media_task(void *arg) {
  (void)arg;
  esp_http_client_config_t cfg = {
      .url = uri, .timeout_ms = 1500, .disable_auto_redirect = true,
      .buffer_size = 2048};
  esp_http_client_handle_t http = esp_http_client_init(&cfg);
  media_input_t in = {.http = http, .offset = sizeof(in.prefix)};
  bool opened = http && esp_http_client_open(http, 0) == ESP_OK;
  bool ok = opened && esp_http_client_fetch_headers(http) >= 0 &&
      esp_http_client_get_status_code(http) == 200 &&
      pull(&in, in.prefix, sizeof(in.prefix));
  if (ok) {
    in.offset = 0;
    network_codec_t codec = network_codec_detect(in.prefix, sizeof(in.prefix));
    if (codec == NETWORK_CODEC_WAV) {
      network_wav_t wav;
      ok = network_wav_open(&wav, pull, &in);
      int16_t pcm[512];
      while (ok && wav.frames_left && !cancelled()) {
        size_t n = 0;
        ok = network_wav_read(&wav, pull, &in, pcm, 256, &n) &&
             enqueue(NULL, pcm, n, wav.sample_rate);
      }
    } else {
      ok = network_simple_decode(codec, media_read, &in, enqueue, NULL);
    }
  }
  if (!ok) ESP_LOGW(TAG, "Media open/decode interrupted or unsupported");
  if (token) {
    while (!cancelled()) {
      xSemaphoreTake(lock, portMAX_DELAY);
      bool empty = fifo.used == 0;
      ready = true;
      xSemaphoreGive(lock);
      if (empty) break;
      vTaskDelay(pdMS_TO_TICKS(10));
    }
    audio_output_set_source(NULL);
    audio_output_flush();
    xSemaphoreTake(lock, portMAX_DELAY);
    network_pcm_end(&fifo, token);
    token = 0;
    ready = false;
    xSemaphoreGive(lock);
    playback_events_clear(PLAYBACK_SOURCE_DLNA);
    playback_control_set_source(PLAYBACK_SOURCE_AIRPLAY);
  }
  if (http) {
    if (opened) esp_http_client_close(http);
    esp_http_client_cleanup(http);
  }
  rtsp_server_release_network_audio();
  xSemaphoreTake(lock, portMAX_DELAY);
  busy = stopping = paused = false;
  xSemaphoreGive(lock);
  vTaskDelete(NULL);
}

static esp_err_t xml(httpd_req_t *r, const char *s) {
  httpd_resp_set_type(r, "text/xml; charset=utf-8");
  return httpd_resp_sendstr(r, s);
}

#define SERVICE(kind, type, path) "<service><serviceType>" type "</serviceType>" \
 "<serviceId>urn:upnp-org:serviceId:" kind "</serviceId>" \
 "<SCPDURL>/dlna/" path ".xml</SCPDURL><controlURL>/dlna/" path "</controlURL>" \
 "<eventSubURL>/dlna/events</eventSubURL></service>"
static esp_err_t description(httpd_req_t *r) {
  char body[1800];
  snprintf(body, sizeof(body),
      "<?xml version=\"1.0\"?><root xmlns=\"urn:schemas-upnp-org:device-1-0\">"
      "<specVersion><major>1</major><minor>0</minor></specVersion><device>"
      "<deviceType>" DEVICE "</deviceType><friendlyName>Han Audio DLNA Dev</friendlyName>"
      "<manufacturer>Han</manufacturer><modelName>ESP32-S3</modelName><UDN>uuid:%s</UDN>"
      "<serviceList>" SERVICE("AVTransport", AV, "av")
      SERVICE("RenderingControl", RC, "rc")
      SERVICE("ConnectionManager", CM, "cm")
      "</serviceList></device></root>", uuid);
  return xml(r, body);
}
#define SCPD "<?xml version=\"1.0\"?><scpd xmlns=\"urn:schemas-upnp-org:service-1-0\"><specVersion><major>1</major><minor>0</minor></specVersion><actionList>"
#define ACTION(n) "<action><name>" n "</name></action>"
#define END "</actionList><serviceStateTable/></scpd>"
static esp_err_t scpd(httpd_req_t *r) {
  if (!strcmp(r->uri, "/dlna/av.xml"))
    return xml(r, SCPD ACTION("SetAVTransportURI") ACTION("Play")
        ACTION("Pause") ACTION("Stop") ACTION("GetTransportInfo") END);
  if (!strcmp(r->uri, "/dlna/rc.xml"))
    return xml(r, SCPD ACTION("GetVolume") ACTION("SetVolume") END);
  return xml(r, SCPD ACTION("GetProtocolInfo") END);
}

/* Plain-text arguments only. Decode XML ampersands in URLs. */
static bool argument(const char *body, const char *key, char *out, size_t cap) {
  char open[64], close[64];
  snprintf(open, sizeof(open), "<%s>", key);
  snprintf(close, sizeof(close), "</%s>", key);
  const char *p = strstr(body, open);
  if (!p) return false;
  p += strlen(open);
  const char *end = strstr(p, close);
  size_t n = 0;
  while (end && p < end) {
    char ch = *p++;
    if (ch == '&') {
      if (end - p < 4 || memcmp(p, "amp;", 4)) return false;
      p += 4;
    } else if (ch == '<') return false;
    if (n + 1 >= cap) return false;
    out[n++] = ch;
  }
  out[n] = 0;
  return end != NULL;
}
static esp_err_t fault(httpd_req_t *r, int code) {
  char s[450];
  snprintf(s, sizeof(s),
    "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body>"
    "<s:Fault><faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring>"
    "<detail><UPnPError xmlns=\"urn:schemas-upnp-org:control-1-0\">"
    "<errorCode>%d</errorCode><errorDescription>Action failed</errorDescription>"
    "</UPnPError></detail></s:Fault></s:Body></s:Envelope>", code);
  httpd_resp_set_status(r, "500 Internal Server Error");
  return xml(r, s);
}

static esp_err_t control(httpd_req_t *r) {
  bool av = !strcmp(r->uri, "/dlna/av"), rc = !strcmp(r->uri, "/dlna/rc");
  const char *service = av ? AV : rc ? RC : CM;
  char header[160];
  if (!wifi_is_connected() || !web_request_trusted(r) || r->content_len > 8192 ||
      httpd_req_get_hdr_value_str(r, "SOAPAction", header, sizeof(header)) != ESP_OK)
    return fault(r, 402);
  char *action = strchr(header, '#');
  char *prefix = header[0] == '"' ? header + 1 : header;
  if (!action || (size_t)(action - prefix) != strlen(service) ||
      strncmp(prefix, service, strlen(service))) return fault(r, 401);
  action++;
  char *quote = strchr(action, '"');
  if (quote) *quote = 0;
  char *body = malloc(r->content_len + 1);
  if (!body) return fault(r, 501);
  size_t got = 0;
  while (got < r->content_len) {
    int n = httpd_req_recv(r, body + got, r->content_len - got);
    if (n <= 0) { free(body); return fault(r, 402); }
    got += (size_t)n;
  }
  body[got] = 0;
  char value[1024], result[350] = "";
  int error = 0;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (av && !strcmp(action, "SetAVTransportURI")) {
    if (busy || !argument(body, "CurrentURI", value, sizeof(value)) || !allowed(value))
      error = 714;
    else strcpy(uri, value);
  } else if (av && !strcmp(action, "Play")) {
    if (busy && paused && !stopping) {
      paused = false;
    } else if (busy || !uri[0] || !rtsp_server_claim_network_audio()) {
      error = 701;
    } else {
      busy = true;
      stopping = paused = ready = false;
      if (xTaskCreate(media_task, "dlna_media", 6144, NULL, 5, NULL) != pdPASS) {
        busy = false;
        rtsp_server_release_network_audio();
        error = 501;
      }
    }
  } else if (av && !strcmp(action, "Pause")) {
    if (!busy || !token) error = 701;
    else paused = true;
  } else if (av && !strcmp(action, "Stop")) {
    stopping = busy;
  } else if (av && !strcmp(action, "GetTransportInfo")) {
    snprintf(result, sizeof(result), "<CurrentTransportState>%s</CurrentTransportState>"
        "<CurrentTransportStatus>OK</CurrentTransportStatus><CurrentSpeed>1</CurrentSpeed>",
        !busy || stopping ? "STOPPED" : paused ? "PAUSED_PLAYBACK" :
        token ? "PLAYING" : "TRANSITIONING");
  } else if (rc && !strcmp(action, "GetVolume")) {
    snprintf(result, sizeof(result), "<CurrentVolume>%d</CurrentVolume>",
             playback_control_get_level_percent());
  } else if (rc && !strcmp(action, "SetVolume")) {
    if (!token || !argument(body, "DesiredVolume", value, sizeof(value))) error = 701;
    else {
      char *end;
      long n = strtol(value, &end, 10);
      if (!value[0] || *end || n < 0 || n > 100) error = 402;
      else playback_control_set_volume_percent((int)n);
    }
  } else if (!av && !rc && !strcmp(action, "GetProtocolInfo")) {
    strcpy(result, "<Source></Source><Sink>http-get:*:audio/wav:*,http-get:*:audio/x-wav:*,http-get:*:audio/mpeg:*,http-get:*:audio/flac:*,http-get:*:audio/aac:*</Sink>");
  } else error = 401;
  xSemaphoreGive(lock);
  free(body);
  if (error) return fault(r, error);
  char response[800];
  int n = snprintf(response, sizeof(response),
      "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body>"
      "<u:%sResponse xmlns:u=\"%s\">%s</u:%sResponse></s:Body></s:Envelope>",
      action, service, result, action);
  return n > 0 && n < (int)sizeof(response) ? xml(r, response) : fault(r, 501);
}

static void discovery(void *arg) {
  (void)arg;
  const char *targets[] = {"upnp:rootdevice", DEVICE, AV, RC, CM};
  char ip[16], packet[2049], reply[512], target[128];
  for (;;) {
    if (!wifi_is_connected() || wifi_get_ip_str(ip, sizeof(ip)) != ESP_OK) {
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }
    int yes = 1;
    struct timeval timeout = {.tv_sec = 1};
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    struct sockaddr_in local = {.sin_family=AF_INET, .sin_port=htons(1900),
                                .sin_addr.s_addr=htonl(INADDR_ANY)};
    struct ip_mreq group = {.imr_multiaddr.s_addr=inet_addr("239.255.255.250"),
                            .imr_interface.s_addr=inet_addr(ip)};
    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) == 0 &&
        setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &group, sizeof(group)) == 0) {
      while (wifi_is_connected()) {
        char now[16];
        if (wifi_get_ip_str(now, sizeof(now)) != ESP_OK || strcmp(now, ip)) break;
        struct sockaddr_in peer;
        socklen_t size = sizeof(peer);
        int n = recvfrom(fd, packet, sizeof(packet), 0, (struct sockaddr *)&peer, &size);
        if (n <= 0 || !dlna_ssdp_search(packet, (size_t)n, target, sizeof(target))) continue;
        for (size_t i=0; i<sizeof(targets)/sizeof(targets[0]); i++) {
          if (!strcasecmp(target, "ssdp:all") || !strcasecmp(target, targets[i])) {
            size_t len = dlna_ssdp_response(reply, sizeof(reply), ip, PORT, uuid, targets[i]);
            if (len) sendto(fd, reply, len, 0, (struct sockaddr *)&peer, size);
          }
        }
      }
    }
    close(fd);
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

esp_err_t dlna_renderer_start(void) {
  if (server) return ESP_OK;
  uint8_t mac[6];
  if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) return ESP_FAIL;
  snprintf(uuid, sizeof(uuid), "3ebc4380-5c63-4e8f-9a01-%02x%02x%02x%02x%02x%02x",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  int16_t *storage = heap_caps_malloc(CAPACITY*4, MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  lock = xSemaphoreCreateMutex();
  if (!storage || !lock || !network_pcm_init(&fifo, storage, CAPACITY)) goto fail;
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = PORT;
  config.ctrl_port = 32769;
  config.stack_size = 8192;
  config.max_open_sockets = 3;
  config.max_uri_handlers = 8;
  config.lru_purge_enable = true;
  if (httpd_start(&server, &config) != ESP_OK) goto fail;
  const httpd_uri_t handlers[] = {
    {.uri="/dlna/device.xml", .method=HTTP_GET, .handler=description},
    {.uri="/dlna/av.xml", .method=HTTP_GET, .handler=scpd},
    {.uri="/dlna/rc.xml", .method=HTTP_GET, .handler=scpd},
    {.uri="/dlna/cm.xml", .method=HTTP_GET, .handler=scpd},
    {.uri="/dlna/av", .method=HTTP_POST, .handler=control},
    {.uri="/dlna/rc", .method=HTTP_POST, .handler=control},
    {.uri="/dlna/cm", .method=HTTP_POST, .handler=control},
  };
  for (size_t i=0; i<sizeof(handlers)/sizeof(handlers[0]); i++) {
    if (httpd_register_uri_handler(server, &handlers[i]) != ESP_OK) goto fail;
  }
  if (xTaskCreate(discovery, "dlna_ssdp", 6144, NULL, 4, NULL) != pdPASS) goto fail;
  ESP_LOGI(TAG, "Experimental DLNA renderer on port %d", PORT);
  return ESP_OK;
fail:
  if (server) { httpd_stop(server); server = NULL; }
  if (lock) { vSemaphoreDelete(lock); lock = NULL; }
  free(storage);
  return ESP_FAIL;
}
