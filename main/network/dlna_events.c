// SPDX-License-Identifier: GPL-3.0-or-later
#include "dlna_events.h"
#include "dlna_event_protocol.h"
#include "web_server.h"
#include "wifi.h"
#include "esp_http_client.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_SUBSCRIPTIONS 4
typedef struct {
  char sid[48], url[512], peer[16];
  dlna_event_service_t service;
  int64_t expiry;
  uint32_t seq;
  uint64_t digest;
  unsigned failures;
  bool initial, armed;
} subscription_t;

static SemaphoreHandle_t lock;
static subscription_t entries[MAX_SUBSCRIPTIONS];
static dlna_event_snapshot_fn get_snapshot;

static bool peer_ip(httpd_req_t *req, char out[16]) {
  struct sockaddr_in addr;
  socklen_t len = sizeof(addr);
  if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&addr, &len) ||
      addr.sin_family != AF_INET) return false;
  uint32_t a = ntohl(addr.sin_addr.s_addr);
  return ((a >> 24) == 10 || (a >> 20) == 0xac1 || (a >> 16) == 0xc0a8) &&
      inet_ntop(AF_INET, &addr.sin_addr, out, 16) != NULL;
}

static dlna_event_service_t service_of(httpd_req_t *req) {
  if (!strcmp(req->uri, "/dlna/av/events")) return DLNA_EVENTS_AV;
  if (!strcmp(req->uri, "/dlna/rc/events")) return DLNA_EVENTS_RC;
  return DLNA_EVENTS_CM;
}

static bool header(httpd_req_t *req, const char *key, char *out, size_t cap) {
  size_t len = httpd_req_get_hdr_value_len(req, key);
  if (!len) { out[0] = 0; return true; }
  return len < cap && httpd_req_get_hdr_value_str(req, key, out, cap) == ESP_OK;
}

static esp_err_t reject(httpd_req_t *req) {
  httpd_resp_set_status(req, "412 Precondition Failed");
  return httpd_resp_sendstr(req, "");
}

static void expire(int64_t now) {
  for (unsigned i = 0; i < MAX_SUBSCRIPTIONS; i++)
    if (entries[i].sid[0] && entries[i].expiry <= now) memset(&entries[i], 0, sizeof(entries[i]));
}

static void random_sid(char out[48]) {
  uint8_t r[16];
  esp_fill_random(r, sizeof(r));
  r[6] = (r[6] & 15) | 0x40;
  r[8] = (r[8] & 63) | 0x80;
  snprintf(out, 48, "uuid:%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
      r[0],r[1],r[2],r[3],r[4],r[5],r[6],r[7],r[8],r[9],r[10],r[11],r[12],r[13],r[14],r[15]);
}

esp_err_t dlna_events_subscribe(httpd_req_t *req) {
  char sid[48], callback[520], nt[32], timeout[40], ip[16], url[512];
  if (!lock || !wifi_is_connected() || !web_request_trusted(req) || req->content_len ||
      !peer_ip(req, ip) || !header(req,"SID",sid,sizeof(sid)) ||
      !header(req,"CALLBACK",callback,sizeof(callback)) ||
      !header(req,"NT",nt,sizeof(nt)) || !header(req,"TIMEOUT",timeout,sizeof(timeout)))
    return reject(req);
  unsigned seconds = dlna_event_timeout(timeout);
  if (!seconds) return reject(req);
  dlna_event_service_t service = service_of(req);
  if (sid[0] ? callback[0] || nt[0] :
      strcasecmp(nt, "upnp:event") || !dlna_event_callback(callback, ip, url, sizeof(url)))
    return reject(req);

  xSemaphoreTake(lock, portMAX_DELAY);
  int64_t now = esp_timer_get_time();
  expire(now);
  subscription_t *entry = NULL;
  for (unsigned i = 0; i < MAX_SUBSCRIPTIONS; i++) {
    subscription_t *e = &entries[i];
    if (sid[0]) {
      if (!strcmp(e->sid,sid) && !strcmp(e->peer,ip) && e->service == service) { entry=e; break; }
    } else if (!e->sid[0]) { entry=e; break; }
  }
  if (!entry) { xSemaphoreGive(lock); return reject(req); }
  if (!sid[0]) {
    memset(entry,0,sizeof(*entry));
    random_sid(entry->sid);
    strcpy(entry->peer,ip);
    strcpy(entry->url,url);
    entry->service=service;
    entry->initial=true;
  }
  entry->expiry=now+(int64_t)seconds*1000000;
  strcpy(sid,entry->sid);
  xSemaphoreGive(lock);
  snprintf(timeout,sizeof(timeout),"Second-%u",seconds);
  httpd_resp_set_hdr(req,"SID",sid);
  httpd_resp_set_hdr(req,"TIMEOUT",timeout);
  esp_err_t result=httpd_resp_sendstr(req,"");
  // GENA initial NOTIFY follows the successful SUBSCRIBE response.
  xSemaphoreTake(lock,portMAX_DELAY);
  for (unsigned i=0;i<MAX_SUBSCRIPTIONS;i++) {
    if (!strcmp(entries[i].sid,sid)) {
      if (result==ESP_OK) entries[i].armed=true;
      else if (!entries[i].armed) memset(&entries[i],0,sizeof(entries[i]));
      break;
    }
  }
  xSemaphoreGive(lock);
  return result;
}

esp_err_t dlna_events_unsubscribe(httpd_req_t *req) {
  char sid[48],ip[16];
  if (!lock || !web_request_trusted(req) || req->content_len || !peer_ip(req,ip) ||
      !header(req,"SID",sid,sizeof(sid)) || !sid[0] ||
      httpd_req_get_hdr_value_len(req,"CALLBACK") || httpd_req_get_hdr_value_len(req,"NT"))
    return reject(req);
  xSemaphoreTake(lock,portMAX_DELAY);
  bool removed=false;
  for (unsigned i=0;i<MAX_SUBSCRIPTIONS;i++) {
    subscription_t *e=&entries[i];
    if (!strcmp(e->sid,sid) && !strcmp(e->peer,ip) && e->service==service_of(req)) {
      memset(e,0,sizeof(*e));removed=true;break;
    }
  }
  xSemaphoreGive(lock);
  return removed ? httpd_resp_sendstr(req,"") : reject(req);
}

static uint64_t digest(const char *s) {
  uint64_t h=UINT64_C(14695981039346656037);
  while (*s) { h^=(unsigned char)*s++; h*=UINT64_C(1099511628211); }
  return h;
}

static bool deliver(const subscription_t *e,const char *body) {
  esp_http_client_config_t cfg={.url=e->url,.method=HTTP_METHOD_NOTIFY,
      .timeout_ms=1200,.disable_auto_redirect=true};
  esp_http_client_handle_t http=esp_http_client_init(&cfg);
  if (!http) return false;
  char seq[16];
  snprintf(seq,sizeof(seq),"%" PRIu32,e->seq);
  bool ok=esp_http_client_set_header(http,"Content-Type","text/xml; charset=utf-8")==ESP_OK &&
      esp_http_client_set_header(http,"NT","upnp:event")==ESP_OK &&
      esp_http_client_set_header(http,"NTS","upnp:propchange")==ESP_OK &&
      esp_http_client_set_header(http,"SID",e->sid)==ESP_OK &&
      esp_http_client_set_header(http,"SEQ",seq)==ESP_OK &&
      esp_http_client_set_post_field(http,body,(int)strlen(body))==ESP_OK &&
      esp_http_client_perform(http)==ESP_OK &&
      esp_http_client_get_status_code(http)>=200 && esp_http_client_get_status_code(http)<300;
  esp_http_client_cleanup(http);
  return ok;
}

static void event_task(void *arg) {
  char *body=arg;
  char previous_ip[16]="";
  for (;;) {
    char ip[16];
    bool online=wifi_is_connected() && wifi_get_ip_str(ip,sizeof(ip))==ESP_OK;
    xSemaphoreTake(lock,portMAX_DELAY);
    if (!online || (previous_ip[0] && strcmp(previous_ip,ip))) memset(entries,0,sizeof(entries));
    if (online) strcpy(previous_ip,ip); else previous_ip[0]=0;
    expire(esp_timer_get_time());
    xSemaphoreGive(lock);
    for (unsigned i=0;online && i<MAX_SUBSCRIPTIONS;i++) {
      subscription_t copy;
      xSemaphoreTake(lock,portMAX_DELAY);
      copy=entries[i];
      xSemaphoreGive(lock);
      if (!copy.sid[0] || !copy.armed || !get_snapshot(copy.service,body,DLNA_EVENT_BODY_MAX)) continue;
      uint64_t hash=digest(body);
      if (!copy.initial && hash==copy.digest) continue;
      bool ok=deliver(&copy,body);
      xSemaphoreTake(lock,portMAX_DELAY);
      subscription_t *e=&entries[i];
      if (!strcmp(e->sid,copy.sid)) {
        if (ok) {
          e->initial=false;e->digest=hash;e->failures=0;
          e->seq=e->seq==UINT32_MAX?1:e->seq+1;
        } else if (++e->failures>=3) memset(e,0,sizeof(*e));
      }
      xSemaphoreGive(lock);
    }
    vTaskDelay(pdMS_TO_TICKS(500));
  }
}

esp_err_t dlna_events_start(dlna_event_snapshot_fn snapshot) {
  if (lock) return ESP_OK;
  if (!snapshot) return ESP_ERR_INVALID_ARG;
  lock=xSemaphoreCreateMutex();
  char *body=heap_caps_malloc(DLNA_EVENT_BODY_MAX,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  if (!lock || !body) goto fail;
  get_snapshot=snapshot;
  if (xTaskCreate(event_task,"dlna_events",6144,body,3,NULL)!=pdPASS) goto fail;
  return ESP_OK;
fail:
  if (lock) {vSemaphoreDelete(lock);lock=NULL;}
  free(body);return ESP_ERR_NO_MEM;
}
