// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "esp_http_server.h"

#define DLNA_EVENT_BODY_MAX 16000
typedef enum { DLNA_EVENTS_AV, DLNA_EVENTS_RC, DLNA_EVENTS_CM } dlna_event_service_t;
typedef bool (*dlna_event_snapshot_fn)(dlna_event_service_t service, char *body, size_t cap);
esp_err_t dlna_events_start(dlna_event_snapshot_fn snapshot);
esp_err_t dlna_events_subscribe(httpd_req_t *req);
esp_err_t dlna_events_unsubscribe(httpd_req_t *req);
