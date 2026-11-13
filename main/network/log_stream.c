/**
 * WebSocket-based log streaming over HTTP.
 *
 * Intercepts ESP-IDF log output via esp_log_set_vprintf(), stores lines
 * in a ring buffer, and broadcasts them to any connected WebSocket
 * client on /ws/logs.  UART output is preserved.
 */

#include "log_stream.h"
#include "settings.h"
#include "spiram_task.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Ring buffer size — must be power of two for masking. */
#define LOG_RING_SIZE 8192
#define LOG_RING_MASK (LOG_RING_SIZE - 1)

#define BROADCAST_TASK_STACK  4096
#define BROADCAST_INTERVAL_MS 200
#define MAX_SEND_CHUNK        2048

static char *s_ring;
static volatile size_t s_head; /* next write position  */
static volatile size_t s_tail; /* next read position   */
static SemaphoreHandle_t s_mutex;

static httpd_handle_t s_server;

static vprintf_like_t s_orig_vprintf;
static volatile bool s_capture_enabled;

/* ------------------------------------------------------------------ */
/*  Ring buffer helpers (protected by s_mutex)                         */
/* ------------------------------------------------------------------ */

static inline size_t ring_used(void) {
  return (s_head - s_tail) & LOG_RING_MASK;
}

static void ring_write(const char *data, size_t len) {
  for (size_t i = 0; i < len; i++) {
    /* If head is about to overwrite tail, discard oldest byte. */
    if (((s_head + 1) & LOG_RING_MASK) == (s_tail & LOG_RING_MASK)) {
      s_tail = (s_tail + 1) & LOG_RING_MASK;
    }
    s_ring[s_head & LOG_RING_MASK] = data[i];
    s_head = (s_head + 1) & LOG_RING_MASK;
  }
}

static size_t ring_read(char *buf, size_t max) {
  size_t avail = ring_used();
  if (avail > max) {
    avail = max;
  }
  for (size_t i = 0; i < avail; i++) {
    buf[i] = s_ring[s_tail & LOG_RING_MASK];
    s_tail = (s_tail + 1) & LOG_RING_MASK;
  }
  return avail;
}

/* ------------------------------------------------------------------ */
/*  Log hook — called from any task/ISR-safe context by esp_log       */
/* ------------------------------------------------------------------ */

static int log_vprintf_hook(const char *fmt, va_list args) {
  /* A va_list may only be consumed once. Keep independent UART/ring copies. */
  va_list uart_args;
  va_copy(uart_args, args);
  int ret = s_orig_vprintf(fmt, uart_args);
  va_end(uart_args);

  if (!s_capture_enabled) {
    return ret;
  }

  /* Skip the second formatting pass when the ring is busy. */
  if (xSemaphoreTake(s_mutex, 0) == pdTRUE) {
    char buf[256];
    va_list ring_args;
    va_copy(ring_args, args);
    int len = vsnprintf(buf, sizeof(buf), fmt, ring_args);
    va_end(ring_args);

    if (len > 0) {
      if ((size_t)len >= sizeof(buf)) {
        len = sizeof(buf) - 1;
      }
      ring_write(buf, (size_t)len);
    }
    xSemaphoreGive(s_mutex);
  }
  /* If the mutex is held we silently drop instead of blocking audio tasks. */
  return ret;
}

static esp_err_t ws_log_handler(httpd_req_t *req) {
  if (req->method == HTTP_GET) {
    // The browser reconnects automatically after a device or Wi-Fi restart.
    // Restore capture here so that reconnecting to /ws/logs is sufficient;
    // the page must not depend on a separate API toggle surviving reboot.
    esp_err_t capture_err = log_stream_set_enabled(true);
    if (capture_err != ESP_OK) {
      ESP_LOGW("log_stream", "Could not enable capture on reconnect: %s",
               esp_err_to_name(capture_err));
    }

    ESP_LOGI("log_stream", "WebSocket client connected (fd=%d)",
             httpd_req_to_sockfd(req));
    return ESP_OK;
  }

  /* Drain browser frames fully so the next masked frame starts aligned. */
  httpd_ws_frame_t frame = {0};
  esp_err_t err = httpd_ws_recv_frame(req, &frame, 0);
  if (err != ESP_OK) {
    return ESP_OK;
  }

  if (frame.len > 0) {
    uint8_t payload[128];
    if (frame.len > sizeof(payload)) {
      return ESP_FAIL;
    }
    frame.payload = payload;
    err = httpd_ws_recv_frame(req, &frame, sizeof(payload));
    if (err != ESP_OK) {
      return ESP_OK;
    }
  }
  return ESP_OK;
}

/* ------------------------------------------------------------------ */
/*  Broadcast task                                                     */
/* ------------------------------------------------------------------ */

static void broadcast_task(void *arg) {
  (void)arg;
  char buf[MAX_SEND_CHUNK];

  while (1) {
    vTaskDelay(pdMS_TO_TICKS(s_capture_enabled ? BROADCAST_INTERVAL_MS : 1000));
    if (!s_capture_enabled) {
      continue;
    }

    /* Discover active sessions on every pass. Socket descriptors are reused by
     * lwIP, so retaining them after a disconnect can alias a later HTTP
     * request or a new WebSocket connection. */
    int clients[CONFIG_LWIP_MAX_SOCKETS];
    size_t client_count = CONFIG_LWIP_MAX_SOCKETS;
    if (httpd_get_client_list(s_server, &client_count, clients) != ESP_OK) {
      continue;
    }

    bool has_websocket = false;
    for (size_t i = 0; i < client_count; i++) {
      if (httpd_ws_get_fd_info(s_server, clients[i]) ==
          HTTPD_WS_CLIENT_WEBSOCKET) {
        has_websocket = true;
        break;
      }
    }
    if (!has_websocket) {
      continue;
    }

    size_t len = 0;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      len = ring_read(buf, sizeof(buf));
      xSemaphoreGive(s_mutex);
    }
    if (len == 0) {
      continue;
    }
    if (!s_capture_enabled) {
      continue;
    }

    httpd_ws_frame_t frame = {
        .type = HTTPD_WS_TYPE_TEXT,
        .payload = (uint8_t *)buf,
        .len = len,
    };

    for (size_t i = 0; i < client_count; i++) {
      if (!s_capture_enabled) {
        break;
      }
      int fd = clients[i];
      if (httpd_ws_get_fd_info(s_server, fd) == HTTPD_WS_CLIENT_WEBSOCKET) {
        (void)httpd_ws_send_data(s_server, fd, &frame);
      }
    }
  }
}

/* ------------------------------------------------------------------ */
/*  Public API                                                         */
/* ------------------------------------------------------------------ */

esp_err_t log_stream_init(void) {
  s_mutex = xSemaphoreCreateMutex();
  if (!s_mutex) {
    return ESP_ERR_NO_MEM;
  }

#ifdef CONFIG_SPIRAM
  s_ring = heap_caps_malloc(LOG_RING_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
  if (!s_ring) {
    s_ring = malloc(LOG_RING_SIZE);
  }
  if (!s_ring) {
    return ESP_ERR_NO_MEM;
  }

  s_head = s_tail = 0;
  s_capture_enabled = settings_web_log_enabled();

  /* Hook into esp_log — keep the original so UART output continues. */
  s_orig_vprintf = esp_log_set_vprintf(log_vprintf_hook);

  return ESP_OK;
}

esp_err_t log_stream_set_enabled(bool enabled) {
  if (!s_mutex) {
    return ESP_ERR_INVALID_STATE;
  }
  if (enabled == s_capture_enabled) {
    return ESP_OK;
  }

  bool previous = s_capture_enabled;
  if (!enabled) {
    s_capture_enabled = false;
  }
  if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
    s_capture_enabled = previous;
    return ESP_ERR_TIMEOUT;
  }

  s_head = s_tail = 0;
  if (enabled) {
    s_capture_enabled = true;
  }
  xSemaphoreGive(s_mutex);
  return ESP_OK;
}

bool log_stream_is_enabled(void) {
  return s_capture_enabled;
}

esp_err_t log_stream_register(httpd_handle_t server) {
  s_server = server;

  httpd_uri_t ws_uri = {
      .uri = "/ws/logs",
      .method = HTTP_GET,
      .handler = ws_log_handler,
      .is_websocket = true,
  };
  esp_err_t err = httpd_register_uri_handler(server, &ws_uri);
  if (err != ESP_OK) {
    ESP_LOGE("log_stream", "Failed to register /ws/logs: %s",
             esp_err_to_name(err));
    return err;
  }

  task_create_spiram(broadcast_task, "log_ws", BROADCAST_TASK_STACK, NULL, 3,
                     NULL, NULL);
  ESP_LOGI("log_stream", "Log streaming on /ws/logs");
  return ESP_OK;
}
