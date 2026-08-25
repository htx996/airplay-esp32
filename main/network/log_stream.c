/**
 * WebSocket-based log streaming over HTTP.
 *
 * Intercepts ESP-IDF log output via esp_log_set_vprintf(), stores lines
 * in a ring buffer, and broadcasts them to any connected WebSocket
 * client on /ws/logs.  UART output is preserved.
 */

#include "log_stream.h"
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

#define MAX_WS_CLIENTS        3
#define BROADCAST_TASK_STACK  4096
#define BROADCAST_INTERVAL_MS 200
#define MAX_SEND_CHUNK        2048

static char *s_ring;
static volatile size_t s_head; /* next write position  */
static volatile size_t s_tail; /* next read position   */
static SemaphoreHandle_t s_mutex;

static httpd_handle_t s_server;
static int s_clients[MAX_WS_CLIENTS];
static int s_client_count;
static SemaphoreHandle_t s_client_mutex;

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

/* ------------------------------------------------------------------ */
/*  WebSocket handler                                                  */
/* ------------------------------------------------------------------ */

static bool client_registered_locked(int fd) {
  for (int i = 0; i < s_client_count; i++) {
    if (s_clients[i] == fd) {
      return true;
    }
  }
  return false;
}

static void remove_client_fd(int fd) {
  if (xSemaphoreTake(s_client_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
    return;
  }

  for (int i = 0; i < s_client_count; i++) {
    if (s_clients[i] == fd) {
      s_clients[i] = s_clients[s_client_count - 1];
      s_client_count--;
      break;
    }
  }
  xSemaphoreGive(s_client_mutex);
}

static esp_err_t ws_log_handler(httpd_req_t *req) {
  if (req->method == HTTP_GET) {
    /* Handshake — register this socket. */
    int fd = httpd_req_to_sockfd(req);
    if (xSemaphoreTake(s_client_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
      if (client_registered_locked(fd)) {
        xSemaphoreGive(s_client_mutex);
        return ESP_OK;
      } else if (s_client_count < MAX_WS_CLIENTS) {
        s_clients[s_client_count++] = fd;
        int total = s_client_count;
        xSemaphoreGive(s_client_mutex);
        ESP_LOGI("log_stream", "WebSocket client connected (fd=%d, total=%d)",
                 fd, total);
      } else {
        xSemaphoreGive(s_client_mutex);
        ESP_LOGW("log_stream", "Max WebSocket clients reached, rejecting fd=%d",
                 fd);
        return ESP_FAIL;
      }
    } else {
      ESP_LOGW("log_stream", "Client mutex timeout, rejecting fd=%d", fd);
      return ESP_FAIL;
    }
    return ESP_OK;
  }

  /* Drain browser frames fully so the next masked frame starts aligned. */
  int fd = httpd_req_to_sockfd(req);
  httpd_ws_frame_t frame = {0};
  esp_err_t err = httpd_ws_recv_frame(req, &frame, 0);
  if (err != ESP_OK) {
    remove_client_fd(fd);
    return ESP_OK;
  }

  if (frame.len > 0) {
    uint8_t payload[128];
    if (frame.len > sizeof(payload)) {
      remove_client_fd(fd);
      return ESP_FAIL;
    }
    frame.payload = payload;
    err = httpd_ws_recv_frame(req, &frame, sizeof(payload));
    if (err != ESP_OK) {
      remove_client_fd(fd);
      return ESP_OK;
    }
  }

  if (frame.type == HTTPD_WS_TYPE_CLOSE) {
    remove_client_fd(fd);
  }
  return ESP_OK;
}

/* ------------------------------------------------------------------ */
/*  Broadcast task                                                     */
/* ------------------------------------------------------------------ */

static void broadcast_task(void *arg) {
  (void)arg;
  char buf[MAX_SEND_CHUNK];
  int clients[MAX_WS_CLIENTS];

  while (1) {
    vTaskDelay(pdMS_TO_TICKS(s_capture_enabled ? BROADCAST_INTERVAL_MS : 1000));
    if (!s_capture_enabled) {
      continue;
    }

    int client_count = 0;
    if (xSemaphoreTake(s_client_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      client_count = s_client_count;
      memcpy(clients, s_clients, (size_t)client_count * sizeof(clients[0]));
      xSemaphoreGive(s_client_mutex);
    }
    if (client_count == 0) {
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

    for (int i = 0; i < client_count; i++) {
      if (!s_capture_enabled) {
        break;
      }
      int fd = clients[i];
      esp_err_t err = ESP_ERR_INVALID_STATE;
      if (httpd_ws_get_fd_info(s_server, fd) == HTTPD_WS_CLIENT_WEBSOCKET) {
        err = httpd_ws_send_data(s_server, fd, &frame);
      }
      if (err != ESP_OK) {
        remove_client_fd(fd);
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
  s_client_count = 0;
  s_capture_enabled = false;

  s_client_mutex = xSemaphoreCreateMutex();
  if (!s_client_mutex) {
    return ESP_ERR_NO_MEM;
  }

  /* Hook into esp_log — keep the original so UART output continues. */
  s_orig_vprintf = esp_log_set_vprintf(log_vprintf_hook);

  return ESP_OK;
}

esp_err_t log_stream_set_enabled(bool enabled) {
  if (!s_mutex) {
    return ESP_ERR_INVALID_STATE;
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
