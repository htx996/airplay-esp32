// SPDX-License-Identifier: GPL-3.0-or-later
/* Experimental LAN WAV renderer. Not a DLNA-certified implementation. */
#include "dlna_renderer.h"
#include "audio_output.h"
#include "dlna_ssdp.h"
#include "dlna_scpd.h"
#include "dlna_events.h"
#include "network_output.h"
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
#include "esp_timer.h"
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
#define AV "urn:schemas-upnp-org:service:AVTransport:1"
#define RC "urn:schemas-upnp-org:service:RenderingControl:1"
#define CM "urn:schemas-upnp-org:service:ConnectionManager:1"
#define DEVICE "urn:schemas-upnp-org:device:MediaRenderer:1"
#define SINK_PROTOCOLS "http-get:*:audio/wav:*,http-get:*:audio/x-wav:*,http-get:*:audio/mpeg:*,http-get:*:audio/flac:*,http-get:*:audio/aac:*"
static const char *TAG = "dlna";
static SemaphoreHandle_t lock;
static httpd_handle_t server;
static bool busy, stopping;
static bool media_error;
static char uri[1024], uuid[40];
static unsigned duration_secs;

static bool cancelled(void) {
  return network_output_cancelled(PLAYBACK_SOURCE_DLNA);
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

static bool enqueue(void *ctx, const int32_t *pcm, size_t frames, uint32_t rate, unsigned bits) {
  (void)ctx;
  return !frames || network_output_push(PLAYBACK_SOURCE_DLNA, pcm, frames, rate, bits);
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
      if (ok && wav.sample_rate) {
        xSemaphoreTake(lock, portMAX_DELAY);
        duration_secs = (unsigned)(wav.frames_left / wav.sample_rate);
        xSemaphoreGive(lock);
      }
      int32_t pcm[512];
      while (ok && wav.frames_left && !cancelled()) {
        size_t n = 0;
        ok = network_wav_read(&wav, pull, &in, pcm, 256, &n) &&
             enqueue(NULL, pcm, n, wav.sample_rate, wav.bits);
      }
    } else {
      ok = network_simple_decode(codec, media_read, &in, enqueue, NULL);
    }
  }
  if (!ok) ESP_LOGW(TAG, "Media open/decode interrupted or unsupported");
  network_output_finish(PLAYBACK_SOURCE_DLNA, ok);
  if (http) {
    if (opened) esp_http_client_close(http);
    esp_http_client_cleanup(http);
  }
  xSemaphoreTake(lock, portMAX_DELAY);
  media_error = !ok && !stopping;
  busy = stopping = false;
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
 "<eventSubURL>/dlna/" path "/events</eventSubURL></service>"
static bool escape_xml(const char *src, char *dst, size_t cap) {
  size_t used = 0;
  for (; *src; src++) {
    const char *rep = NULL;
    switch (*src) {
      case '&': rep = "&amp;"; break;
      case '<': rep = "&lt;"; break;
      case '>': rep = "&gt;"; break;
      case '"': rep = "&quot;"; break;
    }
    size_t n = rep ? strlen(rep) : 1;
    if (n >= cap - used) return false;
    if (rep) memcpy(dst + used, rep, n); else dst[used] = *src;
    used += n;
  }
  dst[used] = 0;
  return true;
}
static const char *transport_state_locked(void) {
  if (!uri[0]) return "NO_MEDIA_PRESENT";
  if (!busy || stopping || cancelled()) return "STOPPED";
  if (network_output_is_paused(PLAYBACK_SOURCE_DLNA)) return "PAUSED_PLAYBACK";
  return network_output_started(PLAYBACK_SOURCE_DLNA) ? "PLAYING" : "TRANSITIONING";
}

static bool event_snapshot(dlna_event_service_t service, char *body, size_t cap) {
  static const char head[] = "<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\">";
  static const char tail[] = "</e:propertyset>";
  int n;
  if (service == DLNA_EVENTS_CM) {
    n = snprintf(body,cap,"%s<e:property><SourceProtocolInfo></SourceProtocolInfo></e:property>"
        "<e:property><SinkProtocolInfo>" SINK_PROTOCOLS "</SinkProtocolInfo></e:property>"
        "<e:property><CurrentConnectionIDs>0</CurrentConnectionIDs></e:property>%s",head,tail);
  } else if (service == DLNA_EVENTS_RC) {
    n = snprintf(body,cap,"%s<e:property><LastChange>"
        "&lt;Event xmlns=&quot;urn:schemas-upnp-org:metadata-1-0/RCS/&quot;&gt;"
        "&lt;InstanceID val=&quot;0&quot;&gt;&lt;Volume channel=&quot;Master&quot; val=&quot;%d&quot;/&gt;"
        "&lt;/InstanceID&gt;&lt;/Event&gt;</LastChange></e:property>%s",
        head,playback_control_get_level_percent(),tail);
  } else {
    char *escaped = malloc(6144), *inner = malloc(7000);
    if (!escaped || !inner) { free(escaped);free(inner);return false; }
    xSemaphoreTake(lock,portMAX_DELAY);
    const char *state=transport_state_locked();
    const char *actions=!busy || stopping ? (uri[0] ? "Play" : "") :
      network_output_is_paused(PLAYBACK_SOURCE_DLNA) ? "Play,Stop" : "Pause,Stop";
    bool ok=escape_xml(uri,escaped,6144);
    int len=ok?snprintf(inner,7000,
        "<Event xmlns=\"urn:schemas-upnp-org:metadata-1-0/AVT/\"><InstanceID val=\"0\">"
        "<TransportState val=\"%s\"/><TransportStatus val=\"%s\"/>"
        "<CurrentTransportActions val=\"%s\"/><AVTransportURI val=\"%s\"/>"
        "<CurrentTrackDuration val=\"%02u:%02u:%02u\"/></InstanceID></Event>",
        state,media_error?"ERROR_OCCURRED":"OK",actions,escaped,
        duration_secs/3600,duration_secs/60%60,duration_secs%60):-1;
    xSemaphoreGive(lock);
    free(escaped);
    if (len<0 || len>=7000) {free(inner);return false;}
    n=snprintf(body,cap,"%s<e:property><LastChange>",head);
    if (n<0 || (size_t)n>=cap || !escape_xml(inner,body+n,cap-(size_t)n)) {free(inner);return false;}
    free(inner);
    size_t used=strlen(body);
    int rest=snprintf(body+used,cap-used,"</LastChange></e:property>%s",tail);
    return rest>=0 && (size_t)rest<cap-used;
  }
  return n>=0 && (size_t)n<cap;
}

static esp_err_t description(httpd_req_t *r) {
  char body[2400], name[128], escaped[768];
  settings_get_device_name(name, sizeof(name));
  if (!escape_xml(name, escaped, sizeof(escaped))) return ESP_FAIL;
  snprintf(body, sizeof(body),
      "<?xml version=\"1.0\"?><root xmlns=\"urn:schemas-upnp-org:device-1-0\">"
      "<specVersion><major>1</major><minor>0</minor></specVersion><device>"
      "<deviceType>" DEVICE "</deviceType><friendlyName>%s</friendlyName>"
      "<manufacturer>Han</manufacturer><modelName>ESP32-S3</modelName><UDN>uuid:%s</UDN>"
      "<serviceList>" SERVICE("AVTransport", AV, "av")
      SERVICE("RenderingControl", RC, "rc")
      SERVICE("ConnectionManager", CM, "cm")
      "</serviceList></device></root>", escaped, uuid);
  return xml(r, body);
}
static esp_err_t scpd(httpd_req_t *r) {
  if (!strcmp(r->uri, "/dlna/av.xml")) return xml(r, dlna_av_scpd);
  if (!strcmp(r->uri, "/dlna/rc.xml")) return xml(r, dlna_rc_scpd);
  return xml(r, dlna_cm_scpd);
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

static bool private_peer(httpd_req_t *req) {
  struct sockaddr_in peer;
  socklen_t size=sizeof(peer);
  if (getpeername(httpd_req_to_sockfd(req),(struct sockaddr *)&peer,&size) ||
      peer.sin_family != AF_INET) return false;
  uint32_t a=ntohl(peer.sin_addr.s_addr);
  return (a >> 24)==10 || (a >> 20)==0xac1 || (a >> 16)==0xc0a8;
}

static esp_err_t control(httpd_req_t *r) {
  bool av = !strcmp(r->uri, "/dlna/av"), rc = !strcmp(r->uri, "/dlna/rc");
  const char *service = av ? AV : rc ? RC : CM;
  char header[160];
  if (!wifi_is_connected() || !private_peer(r) || !web_request_trusted(r) || !r->content_len || r->content_len > 8192 ||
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
  char value[1024];
  char *result = calloc(1, 6500);
  if (!result) { free(body); return fault(r, 501); }
  int error = 0;
  xSemaphoreTake(lock, portMAX_DELAY);
  if ((av || rc) && (!argument(body, "InstanceID", value, sizeof(value)) || strcmp(value, "0"))) {
    error = 718;
  } else if (rc && (!argument(body, "Channel", value, sizeof(value)) || strcmp(value, "Master"))) {
    error = 402;
  } else if (av && !strcmp(action, "SetAVTransportURI")) {
    if (!argument(body, "CurrentURI", value, sizeof(value)) ||
        (value[0] && !allowed(value))) {
      error = 714;
    } else {
      // A controller can change tracks without first sending Stop.
      // Release this mutex while waiting: the worker needs it for cleanup.
      if (busy) {
        stopping = true;
        network_output_cancel(PLAYBACK_SOURCE_DLNA);
        for (unsigned i = 0; busy && i < 60; ++i) {
          xSemaphoreGive(lock);
          vTaskDelay(pdMS_TO_TICKS(50));
          xSemaphoreTake(lock, portMAX_DELAY);
        }
      }
      if (busy) error = 701;
      else {
        strcpy(uri, value);
        duration_secs = 0;
        media_error = false;
      }
    }
  } else if (av && !strcmp(action, "Play")) {
    if (busy && !stopping && !cancelled()) {
      // Play is idempotent and resumes a locally paused stream too.
      network_output_pause(PLAYBACK_SOURCE_DLNA, false);
    } else if (busy || !uri[0] || !network_output_claim(PLAYBACK_SOURCE_DLNA)) {
      error = 701;
    } else {
      busy = true;
      stopping = media_error = false;
      if (xTaskCreate(media_task, "dlna_media", 6144, NULL, 5, NULL) != pdPASS) {
        busy = false;
        network_output_finish(PLAYBACK_SOURCE_DLNA, false);
        error = 501;
      }
    }
  } else if (av && !strcmp(action, "Pause")) {
    if (!busy || !network_output_started(PLAYBACK_SOURCE_DLNA)) error = 701;
    else network_output_pause(PLAYBACK_SOURCE_DLNA, true);
  } else if (av && !strcmp(action, "Stop")) {
    stopping = busy;
    network_output_cancel(PLAYBACK_SOURCE_DLNA);
  } else if (av && !strcmp(action, "GetTransportInfo")) {
    snprintf(result, 6500, "<CurrentTransportState>%s</CurrentTransportState>"
        "<CurrentTransportStatus>%s</CurrentTransportStatus><CurrentSpeed>1</CurrentSpeed>",
        transport_state_locked(), media_error ? "ERROR_OCCURRED" : "OK");
  } else if (av && !strcmp(action, "GetPositionInfo")) {
    unsigned pos = network_output_position_secs(PLAYBACK_SOURCE_DLNA);
    char *escaped = malloc(6144);
    if (!escaped || !escape_xml(uri, escaped, 6144)) error = 501;
    else {
      int n = snprintf(result, 6500, "<Track>%u</Track><TrackDuration>%02u:%02u:%02u</TrackDuration>"
          "<TrackMetaData></TrackMetaData><TrackURI>%s</TrackURI>"
          "<RelTime>%02u:%02u:%02u</RelTime><AbsTime>%02u:%02u:%02u</AbsTime>"
          "<RelCount>2147483647</RelCount><AbsCount>2147483647</AbsCount>",
          uri[0] ? 1U : 0U, duration_secs / 3600, duration_secs / 60 % 60, duration_secs % 60,
          escaped, pos / 3600, pos / 60 % 60, pos % 60, pos / 3600, pos / 60 % 60, pos % 60);
      if (n < 0 || n >= 6500) error = 501;
    }
    free(escaped);
  } else if (av && !strcmp(action, "GetCurrentTransportActions")) {
    snprintf(result, 6500, "<Actions>%s</Actions>", busy && !stopping ?
        (network_output_is_paused(PLAYBACK_SOURCE_DLNA) ? "Play,Stop" : "Pause,Stop") : uri[0] ? "Play" : "");
  } else if (!av && !rc && !strcmp(action, "GetCurrentConnectionIDs")) {
    strcpy(result, "<ConnectionIDs>0</ConnectionIDs>");
  } else if (rc && !strcmp(action, "GetVolume")) {
    snprintf(result, 6500, "<CurrentVolume>%d</CurrentVolume>",
             playback_control_get_level_percent());
  } else if (rc && !strcmp(action, "SetVolume")) {
    if (!network_output_started(PLAYBACK_SOURCE_DLNA) || !argument(body, "DesiredVolume", value, sizeof(value))) error = 701;
    else {
      char *end;
      long n = strtol(value, &end, 10);
      if (!value[0] || *end || n < 0 || n > 100) error = 402;
      else playback_control_set_volume_percent((int)n);
    }
  } else if (!av && !rc && !strcmp(action, "GetProtocolInfo")) {
    strcpy(result, "<Source></Source><Sink>" SINK_PROTOCOLS "</Sink>");
  } else error = 401;
  xSemaphoreGive(lock);
  free(body);
  if (error) { free(result); return fault(r, error); }
  char *response = malloc(7000);
  if (!response) { free(result); return fault(r, 501); }
  int n = snprintf(response, 7000,
      "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body>"
      "<u:%sResponse xmlns:u=\"%s\">%s</u:%sResponse></s:Body></s:Envelope>",
      action, service, result, action);
  free(result);
  esp_err_t status = n > 0 && n < 7000 ? xml(r, response) : fault(r, 501);
  free(response);
  return status;
}

static void discovery(void *arg) {
  (void)arg;
  char udn[48];
  snprintf(udn, sizeof(udn), "uuid:%s", uuid);
  const char *targets[] = {"upnp:rootdevice", DEVICE, AV, RC, CM, udn};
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
      struct sockaddr_in multicast = {.sin_family=AF_INET, .sin_port=htons(1900),
                                      .sin_addr.s_addr=group.imr_multiaddr.s_addr};
      setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &group.imr_interface, sizeof(group.imr_interface));
      int64_t next_alive = 0;
      while (wifi_is_connected()) {
        if (esp_timer_get_time() >= next_alive) {
          for (size_t i = 0; i < sizeof(targets)/sizeof(targets[0]); ++i) {
            size_t len = dlna_ssdp_notify(reply, sizeof(reply), ip, PORT, uuid, targets[i], 1);
            if (len) sendto(fd, reply, len, 0, (struct sockaddr *)&multicast, sizeof(multicast));
          }
          next_alive = esp_timer_get_time() + 60000000;
        }
        char now[16];
        if (wifi_get_ip_str(now, sizeof(now)) != ESP_OK || strcmp(now, ip)) break;
        struct sockaddr_in peer;
        socklen_t size = sizeof(peer);
        int n = recvfrom(fd, packet, sizeof(packet), 0, (struct sockaddr *)&peer, &size);
        if (n <= 0 || !dlna_ssdp_search(packet, (size_t)n, target, sizeof(target))) continue;
        uint32_t a = ntohl(peer.sin_addr.s_addr);
        if ((a >> 24) != 10 && (a >> 20) != 0xac1 && (a >> 16) != 0xc0a8) continue;
        for (size_t i=0; i<sizeof(targets)/sizeof(targets[0]); i++) {
          if (!strcasecmp(target, "ssdp:all") || !strcasecmp(target, targets[i])) {
            size_t len = dlna_ssdp_response(reply, sizeof(reply), ip, PORT, uuid, targets[i]);
            if (len) sendto(fd, reply, len, 0, (struct sockaddr *)&peer, size);
          }
        }
      }
      for (size_t i = 0; i < sizeof(targets)/sizeof(targets[0]); ++i) {
        size_t len = dlna_ssdp_notify(reply, sizeof(reply), ip, PORT, uuid, targets[i], 0);
        if (len) sendto(fd, reply, len, 0, (struct sockaddr *)&multicast, sizeof(multicast));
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
  if (network_output_init() != ESP_OK) return ESP_ERR_NO_MEM;
  if (!lock) lock = xSemaphoreCreateMutex();
  if (!lock) return ESP_ERR_NO_MEM;
  if (dlna_events_start(event_snapshot) != ESP_OK) return ESP_ERR_NO_MEM;
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = PORT;
  config.ctrl_port = 32769;
  config.stack_size = 8192;
  config.max_open_sockets = 3;
  config.max_uri_handlers = 14;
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
    {.uri="/dlna/av/events", .method=HTTP_SUBSCRIBE, .handler=dlna_events_subscribe},
    {.uri="/dlna/av/events", .method=HTTP_UNSUBSCRIBE, .handler=dlna_events_unsubscribe},
    {.uri="/dlna/rc/events", .method=HTTP_SUBSCRIBE, .handler=dlna_events_subscribe},
    {.uri="/dlna/rc/events", .method=HTTP_UNSUBSCRIBE, .handler=dlna_events_unsubscribe},
    {.uri="/dlna/cm/events", .method=HTTP_SUBSCRIBE, .handler=dlna_events_subscribe},
    {.uri="/dlna/cm/events", .method=HTTP_UNSUBSCRIBE, .handler=dlna_events_unsubscribe},
  };
  for (size_t i=0; i<sizeof(handlers)/sizeof(handlers[0]); i++) {
    if (httpd_register_uri_handler(server, &handlers[i]) != ESP_OK) goto fail;
  }
  if (xTaskCreate(discovery, "dlna_ssdp", 6144, NULL, 4, NULL) != pdPASS) goto fail;
  ESP_LOGI(TAG, "Experimental DLNA renderer on port %d", PORT);
  return ESP_OK;
fail:
  if (server) { httpd_stop(server); server = NULL; }
  // The event task owns a permanent reference to this mutex; keep it on retry.
  return ESP_FAIL;
}
