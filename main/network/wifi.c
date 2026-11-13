// SPDX-FileCopyrightText: 2026 airplay-esp32 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <ctype.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs_flash.h"

#include "wifi.h"
#include "wifi_reconnect_policy.h"
#include "settings.h"

static const char *TAG = "wifi";

// Event group to signal WiFi connection
static EventGroupHandle_t s_wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

// lwIP DHCP hostnames are limited to 31 characters plus the trailing NUL.
#define DHCP_HOSTNAME_MAX_LEN    31
#define WIFI_CONNECT_WATCHDOG_MS 15000U

static uint32_t s_retry_num = 0;
static esp_netif_t *s_sta_netif = NULL;
static esp_netif_t *s_ap_netif = NULL;
static bool s_wifi_initialized = false;
static bool s_wifi_started = false;
static bool s_sta_connected = false;
static bool s_bssid_set = false;
static bool s_connect_worker_running = false;
static uint32_t s_wifi_generation = 0;
static uint32_t s_connect_worker_generation = 0;
static bool s_fallback_ap_active = false;
static bool s_manual_ap_active = false;
static esp_timer_handle_t s_retry_timer = NULL;
static SemaphoreHandle_t s_scan_mutex = NULL;
static SemaphoreHandle_t s_ap_state_mutex = NULL;
static portMUX_TYPE s_wifi_state_lock = portMUX_INITIALIZER_UNLOCKED;

// Saved AP config from init, used to re-enable AP without duplication
static wifi_config_t s_ap_config;

static void schedule_retry(void);
static void arm_retry_timer(uint32_t delay_ms, const char *reason);
static esp_err_t wifi_enable_ap_mode_internal(bool manual);
static void wifi_disable_fallback_ap_after_recovery(void);
static esp_err_t wifi_connect_serialized(uint32_t generation);
static esp_err_t wifi_select_best_ap(const char *ssid);
static void scan_and_connect_task(void *arg);

static bool sta_config_has_ssid(void) {
  wifi_config_t cfg;
  return esp_wifi_get_config(WIFI_IF_STA, &cfg) == ESP_OK &&
         cfg.sta.ssid[0] != '\0';
}

static bool connect_worker_is_current(uint32_t generation) {
  portENTER_CRITICAL(&s_wifi_state_lock);
  bool current = s_wifi_started && generation == s_wifi_generation;
  portEXIT_CRITICAL(&s_wifi_state_lock);
  return current;
}

static void finish_connect_worker(uint32_t generation) {
  portENTER_CRITICAL(&s_wifi_state_lock);
  if (s_connect_worker_running && s_connect_worker_generation == generation) {
    s_connect_worker_running = false;
  }
  portEXIT_CRITICAL(&s_wifi_state_lock);
}

static void invalidate_connect_workers(void) {
  portENTER_CRITICAL(&s_wifi_state_lock);
  s_wifi_generation++;
  s_connect_worker_running = false;
  s_connect_worker_generation = s_wifi_generation;
  portEXIT_CRITICAL(&s_wifi_state_lock);
}

static void wifi_clear_bssid_lock(void) {
  if (!s_bssid_set) {
    return;
  }

  wifi_config_t sta_cfg;
  if (esp_wifi_get_config(WIFI_IF_STA, &sta_cfg) == ESP_OK) {
    memset(sta_cfg.sta.bssid, 0, sizeof(sta_cfg.sta.bssid));
    sta_cfg.sta.bssid_set = false;
    esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
  }
  s_bssid_set = false;
}

static void start_scan_connect_task(const char *task_name) {
  if (!s_wifi_started || s_sta_connected || !sta_config_has_ssid()) {
    return;
  }

  portENTER_CRITICAL(&s_wifi_state_lock);
  if (s_connect_worker_running) {
    portEXIT_CRITICAL(&s_wifi_state_lock);
    ESP_LOGD(TAG, "Connect worker already running; keeping retry armed");
    schedule_retry();
    return;
  }
  s_connect_worker_running = true;
  uint32_t generation = s_wifi_generation;
  s_connect_worker_generation = generation;
  portEXIT_CRITICAL(&s_wifi_state_lock);

  if (xTaskCreate(scan_and_connect_task, task_name, 4096,
                  (void *)(uintptr_t)generation, 3, NULL) != pdPASS) {
    finish_connect_worker(generation);
    ESP_LOGW(TAG, "Failed to create %s task", task_name);
    schedule_retry();
  }
}

void wifi_set_hostname(const char *device_name) {
  if (!s_sta_netif || !device_name) {
    return;
  }
  char hostname[DHCP_HOSTNAME_MAX_LEN + 1];
  settings_device_name_to_hostname(device_name, hostname, sizeof(hostname));
  esp_err_t err = esp_netif_set_hostname(s_sta_netif, hostname);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to set hostname '%s': %s", hostname,
             esp_err_to_name(err));
  } else {
    ESP_LOGI(TAG, "Hostname set to: %s", hostname);
  }
}

static void retry_timer_callback(void *arg) {
  (void)arg;
  if (s_wifi_started && !s_sta_connected && sta_config_has_ssid()) {
    ESP_LOGI(TAG, "Retry timer fired (next attempt %lu)",
             (unsigned long)(s_retry_num + 1U));
    start_scan_connect_task("wifi_retry");
  }
}

static void arm_retry_timer(uint32_t delay_ms, const char *reason) {
  if (!s_retry_timer || !s_wifi_started || s_sta_connected ||
      !sta_config_has_ssid()) {
    return;
  }

  if (esp_timer_is_active(s_retry_timer)) {
    esp_timer_stop(s_retry_timer);
  }

  ESP_LOGI(TAG, "%s in %lu ms", reason, (unsigned long)delay_ms);
  esp_err_t err =
      esp_timer_start_once(s_retry_timer, (uint64_t)delay_ms * 1000ULL);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "Failed to start retry timer: %s", esp_err_to_name(err));
  }
}

static void schedule_retry(void) {
  uint32_t jitter_ms = esp_random() % 1001U;
  uint32_t delay_ms = wifi_reconnect_delay_ms(s_retry_num, jitter_ms);
  arm_retry_timer(delay_ms, "Scheduling STA retry");
}

static void resume_retry_after_user_scan(bool should_resume) {
  if (!should_resume || s_sta_connected) {
    return;
  }

  ESP_LOGI(TAG, "Resuming STA retry after WiFi scan");
  schedule_retry();
}

static esp_err_t wifi_enable_ap_mode_internal(bool manual) {
  if (!s_wifi_initialized) {
    wifi_init_apsta(NULL, NULL);
  }
  if (!s_ap_state_mutex ||
      xSemaphoreTake(s_ap_state_mutex, pdMS_TO_TICKS(10000)) != pdTRUE) {
    return ESP_ERR_TIMEOUT;
  }

  bool previous_owner = manual ? s_manual_ap_active : s_fallback_ap_active;
  if (manual) {
    s_manual_ap_active = true;
  } else {
    s_fallback_ap_active = true;
  }

  wifi_mode_t mode;
  esp_err_t err = esp_wifi_get_mode(&mode);
  if (err != ESP_OK) {
    goto fail;
  }

  if (!s_ap_netif) {
    s_ap_netif = esp_netif_create_default_wifi_ap();
  }

  if (mode != WIFI_MODE_APSTA) {
    ESP_LOGI(TAG, "%s AP+STA mode",
             manual ? "Enabling manual" : "Enabling fallback");
    err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err != ESP_OK) {
      goto fail;
    }
  } else {
    ESP_LOGI(TAG, "AP mode already active, refreshing AP config");
  }

  err = esp_wifi_set_config(WIFI_IF_AP, &s_ap_config);
  if (err != ESP_OK) {
    goto fail;
  }

  if (!s_wifi_started) {
    s_wifi_started = true;
    err = esp_wifi_start();
    if (err != ESP_OK) {
      s_wifi_started = false;
      goto fail;
    }
  }

  // GOT_IP may have arrived while AP+STA was being enabled. Close only an
  // automatic fallback; a manual AP request owns the mode and remains active.
  if (!manual && s_sta_connected && !s_manual_ap_active) {
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) {
      s_fallback_ap_active = false;
    }
  }
  xSemaphoreGive(s_ap_state_mutex);
  return err;

fail:
  if (manual) {
    s_manual_ap_active = previous_owner;
  } else {
    s_fallback_ap_active = previous_owner;
  }
  xSemaphoreGive(s_ap_state_mutex);
  return err;
}

static void wifi_disable_fallback_ap_after_recovery(void) {
  if (!s_ap_state_mutex ||
      xSemaphoreTake(s_ap_state_mutex, pdMS_TO_TICKS(10000)) != pdTRUE) {
    ESP_LOGW(TAG, "Timed out waiting to close fallback AP");
    return;
  }

  wifi_mode_t mode;
  if (s_fallback_ap_active && !s_manual_ap_active &&
      esp_wifi_get_mode(&mode) == ESP_OK && mode == WIFI_MODE_APSTA) {
    ESP_LOGI(TAG, "STA recovered; disabling fallback AP");
    esp_err_t mode_err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (mode_err == ESP_OK) {
      s_fallback_ap_active = false;
    } else {
      ESP_LOGW(TAG, "Failed to disable fallback AP: %s",
               esp_err_to_name(mode_err));
    }
  }
  xSemaphoreGive(s_ap_state_mutex);
}

esp_err_t wifi_enable_ap_mode(void) {
  esp_err_t err = wifi_enable_ap_mode_internal(true);
  if (err == ESP_OK) {
    s_manual_ap_active = true;
  }
  return err;
}

static void event_handler(void *arg, esp_event_base_t event_base,
                          int32_t event_id, void *event_data) {
  if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
    if (sta_config_has_ssid()) {
      start_scan_connect_task("wifi_start");
    } else {
      ESP_LOGI(TAG,
               "No saved WiFi credentials; AP provisioning remains active");
    }
  } else if (event_base == WIFI_EVENT &&
             event_id == WIFI_EVENT_STA_DISCONNECTED) {
    s_sta_connected = false;
    if (s_retry_timer && esp_timer_is_active(s_retry_timer)) {
      esp_timer_stop(s_retry_timer);
    }
    xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    wifi_event_sta_disconnected_t *disconnected =
        (wifi_event_sta_disconnected_t *)event_data;
    ESP_LOGI(TAG, "Disconnected from AP, reason: %d", disconnected->reason);

    wifi_clear_bssid_lock();
    if (!sta_config_has_ssid()) {
      return;
    }

    if (wifi_reconnect_should_enable_fallback(s_retry_num)) {
      xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
      if (!s_fallback_ap_active) {
        ESP_LOGW(TAG, "STA offline after %lu attempts; enabling fallback AP",
                 (unsigned long)s_retry_num);
        esp_err_t ap_err = wifi_enable_ap_mode_internal(false);
        if (ap_err != ESP_OK) {
          ESP_LOGW(TAG, "Failed to enable fallback AP: %s",
                   esp_err_to_name(ap_err));
        }
      }
    }
    schedule_retry();
  } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
    ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
    ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
    s_retry_num = 0;
    s_sta_connected = true;
    invalidate_connect_workers();
    esp_timer_stop(s_retry_timer);
    xEventGroupClearBits(s_wifi_event_group, WIFI_FAIL_BIT);
    xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);

    // Only automatic fallback AP is closed. A user-requested AP stays active.
    wifi_disable_fallback_ap_after_recovery();
  } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_START) {
    ESP_LOGI(TAG, "AP started");
  }
}

static esp_err_t wifi_connect_serialized(uint32_t generation) {
  if (!s_scan_mutex ||
      xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(10000)) != pdTRUE) {
    return ESP_ERR_TIMEOUT;
  }

  esp_err_t err = connect_worker_is_current(generation) ? esp_wifi_connect()
                                                        : ESP_ERR_INVALID_STATE;
  xSemaphoreGive(s_scan_mutex);
  return err;
}

// One-shot worker. Normal retries let the WiFi driver choose an AP; a periodic
// explicit scan refreshes a stale mesh/BSSID choice without scanning every
// time.
static void scan_and_connect_task(void *arg) {
  uint32_t generation = (uint32_t)(uintptr_t)arg;
  wifi_config_t cfg;
  if (!connect_worker_is_current(generation) || s_sta_connected ||
      esp_wifi_get_config(WIFI_IF_STA, &cfg) != ESP_OK ||
      cfg.sta.ssid[0] == '\0') {
    ESP_LOGW(TAG, "No saved WiFi SSID, skipping STA connect");
    finish_connect_worker(generation);
    vTaskDelete(NULL);
    return;
  }

  // A 32-character SSID fills the driver field and has no terminator.
  char ssid[sizeof(cfg.sta.ssid) + 1] = {0};
  memcpy(ssid, cfg.sta.ssid, sizeof(cfg.sta.ssid));

  uint32_t attempt = ++s_retry_num;
  ESP_LOGI(TAG, "Starting STA connection attempt %lu", (unsigned long)attempt);

  if (connect_worker_is_current(generation) &&
      wifi_reconnect_should_enable_fallback(attempt) && !s_fallback_ap_active) {
    ESP_LOGW(TAG, "STA still offline; enabling fallback AP+STA");
    esp_err_t ap_err = wifi_enable_ap_mode_internal(false);
    if (ap_err != ESP_OK) {
      ESP_LOGW(TAG, "Failed to enable fallback AP: %s",
               esp_err_to_name(ap_err));
    }
  }

  if (!connect_worker_is_current(generation)) {
    finish_connect_worker(generation);
    vTaskDelete(NULL);
    return;
  }

  if (wifi_reconnect_should_refresh_bssid(attempt)) {
    if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(10000)) == pdTRUE) {
      esp_err_t scan_err = connect_worker_is_current(generation)
                               ? wifi_select_best_ap(ssid)
                               : ESP_ERR_INVALID_STATE;
      xSemaphoreGive(s_scan_mutex);
      if (scan_err != ESP_OK) {
        ESP_LOGW(TAG, "Target SSID refresh failed: %s",
                 esp_err_to_name(scan_err));
      }
    } else {
      ESP_LOGW(TAG, "Target SSID refresh skipped: scan lock timeout");
    }
  }

  esp_err_t err = wifi_connect_serialized(generation);
  finish_connect_worker(generation);

  if (!connect_worker_is_current(generation)) {
    vTaskDelete(NULL);
    return;
  }

  if (err != ESP_OK) {
    ESP_LOGW(TAG, "esp_wifi_connect failed: %s", esp_err_to_name(err));
    if (!s_sta_connected) {
      schedule_retry();
    }
  } else if (!s_sta_connected) {
    arm_retry_timer(WIFI_CONNECT_WATCHDOG_MS, "Arming STA connection watchdog");
  }
  vTaskDelete(NULL);
}

// Scan for the best AP matching our SSID and set its BSSID in the STA config
static esp_err_t wifi_select_best_ap(const char *ssid) {
  wifi_clear_bssid_lock();

  wifi_scan_config_t scan_config = {
      .ssid = (uint8_t *)ssid,
      .bssid = NULL,
      .channel = 0,
      .show_hidden = false,
      .scan_type = WIFI_SCAN_TYPE_ACTIVE,
      .scan_time = {.active = {.min = 0,
                               .max = 0}}, // 0, 0 needed for BT co-exist
  };

  esp_err_t err = esp_wifi_scan_start(&scan_config, true);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "Best-AP scan failed: %s", esp_err_to_name(err));
    return err;
  }

  uint16_t ap_count = 0;
  err = esp_wifi_scan_get_ap_num(&ap_count);
  if (err != ESP_OK) {
    esp_wifi_clear_ap_list();
    return err;
  }
  if (ap_count == 0) {
    ESP_LOGW(TAG, "Best-AP scan: no APs found for SSID %s", ssid);
    esp_wifi_clear_ap_list();
    return ESP_ERR_NOT_FOUND;
  }

  wifi_ap_record_t *ap_list = malloc(sizeof(wifi_ap_record_t) * ap_count);
  if (!ap_list) {
    esp_wifi_clear_ap_list();
    return ESP_ERR_NO_MEM;
  }

  err = esp_wifi_scan_get_ap_records(&ap_count, ap_list);
  if (err != ESP_OK) {
    free(ap_list);
    return err;
  }

  // Find AP with strongest signal
  int best_idx = 0;
  for (int i = 1; i < ap_count; i++) {
    if (ap_list[i].rssi > ap_list[best_idx].rssi) {
      best_idx = i;
    }
  }

#if CONFIG_WIFI_PREFER_5GHZ
  // Prefer the 5 GHz band when the same SSID is present on both bands.
  // 5 GHz APs use channels above 14; 2.4 GHz uses channels 1-14. Pick the
  // strongest AP in each band, then favour 5 GHz unless it is too weak and a
  // 2.4 GHz AP is available (in which case 2.4 GHz is the more reliable link).
  int best_5g = -1;
  int best_24 = -1;
  for (int i = 0; i < ap_count; i++) {
    if (ap_list[i].primary > 14) {
      if (best_5g < 0 || ap_list[i].rssi > ap_list[best_5g].rssi) {
        best_5g = i;
      }
    } else {
      if (best_24 < 0 || ap_list[i].rssi > ap_list[best_24].rssi) {
        best_24 = i;
      }
    }
  }
  if (best_5g >= 0 && (best_24 < 0 || ap_list[best_5g].rssi >=
                                          CONFIG_WIFI_PREFER_5GHZ_MIN_RSSI)) {
    best_idx = best_5g;
    ESP_LOGI(TAG, "Preferring 5 GHz AP (rssi=%d, ch=%d)", ap_list[best_5g].rssi,
             ap_list[best_5g].primary);
  } else if (best_5g >= 0) {
    ESP_LOGI(TAG, "5 GHz AP too weak (rssi=%d < %d), falling back to 2.4 GHz",
             ap_list[best_5g].rssi, CONFIG_WIFI_PREFER_5GHZ_MIN_RSSI);
    best_idx = best_24;
  }
#endif

  ESP_LOGI(TAG, "Found %d APs for SSID '%s', best: " MACSTR " (rssi=%d, ch=%d)",
           ap_count, ssid, MAC2STR(ap_list[best_idx].bssid),
           ap_list[best_idx].rssi, ap_list[best_idx].primary);

  for (int i = 0; i < ap_count; i++) {
    if (i != best_idx) {
      ESP_LOGI(TAG, "  Other AP: " MACSTR " (rssi=%d, ch=%d)",
               MAC2STR(ap_list[i].bssid), ap_list[i].rssi, ap_list[i].primary);
    }
  }

  // Set BSSID in the STA config to lock to the best AP
  wifi_config_t sta_cfg;
  err = esp_wifi_get_config(WIFI_IF_STA, &sta_cfg);
  if (err != ESP_OK) {
    free(ap_list);
    return err;
  }
  memcpy(sta_cfg.sta.bssid, ap_list[best_idx].bssid, 6);
  sta_cfg.sta.bssid_set = true;
  err = esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
  if (err == ESP_OK) {
    s_bssid_set = true;
  }

  free(ap_list);
  return err;
}

static void wifi_init_base(void) {
  if (s_wifi_initialized) {
    return;
  }

  s_wifi_event_group = xEventGroupCreate();
  s_scan_mutex = xSemaphoreCreateMutex();
  s_ap_state_mutex = xSemaphoreCreateMutex();
  ESP_ERROR_CHECK(s_wifi_event_group ? ESP_OK : ESP_ERR_NO_MEM);
  ESP_ERROR_CHECK(s_scan_mutex ? ESP_OK : ESP_ERR_NO_MEM);
  ESP_ERROR_CHECK(s_ap_state_mutex ? ESP_OK : ESP_ERR_NO_MEM);

  esp_err_t ret = esp_netif_init();
  if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
    ESP_ERROR_CHECK(ret);
  }

  // Create event loop if it doesn't exist
  ret = esp_event_loop_create_default();
  if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
    ESP_ERROR_CHECK(ret);
  }

  esp_event_handler_instance_t instance_any_id;
  esp_event_handler_instance_t instance_got_ip;
  ESP_ERROR_CHECK(esp_event_handler_instance_register(
      WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL, &instance_any_id));
  ESP_ERROR_CHECK(esp_event_handler_instance_register(
      IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL, &instance_got_ip));

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));
  ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

  // Create one-shot retry timer (no background task needed)
  const esp_timer_create_args_t timer_args = {
      .callback = retry_timer_callback,
      .name = "wifi_retry",
  };
  ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_retry_timer));

  s_wifi_initialized = true;
}

void wifi_init_apsta(const char *ap_ssid, const char *ap_password) {
  wifi_init_base();

  if (s_wifi_started) {
    ESP_LOGW(TAG, "WiFi is already started; ignoring duplicate init");
    return;
  }

  if (!s_sta_netif) {
    s_sta_netif = esp_netif_create_default_wifi_sta();
    char dev_name[65];
    settings_get_device_name(dev_name, sizeof(dev_name));
    wifi_set_hostname(dev_name);
  }
  if (!s_ap_netif) {
    s_ap_netif = esp_netif_create_default_wifi_ap();
  }

  // Configure STA
  char ssid[33] = {0};
  char password[65] = {0};
  bool has_credentials = false;

  if (settings_get_wifi_ssid(ssid, sizeof(ssid)) == ESP_OK &&
      settings_get_wifi_password(password, sizeof(password)) == ESP_OK &&
      strlen(ssid) > 0) {
    has_credentials = true;
  }

  wifi_config_t sta_config = {0};
  // The driver takes a full field as it is, with no terminator: a
  // 32-character name and a 64-character key are both valid, and a copy that
  // kept room for a terminator cut the last character off each.
  memcpy(sta_config.sta.ssid, ssid, strnlen(ssid, sizeof(sta_config.sta.ssid)));
  memcpy(sta_config.sta.password, password,
         strnlen(password, sizeof(sta_config.sta.password)));
  sta_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
  sta_config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;

  // Configure AP and save for later re-enable
  const char *default_ssid = ap_ssid ? ap_ssid : CONFIG_DEFAULT_AP_SSID;
  const char *default_password =
      ap_password ? ap_password : CONFIG_DEFAULT_AP_PASSWORD;

  memset(&s_ap_config, 0, sizeof(s_ap_config));
  strncpy((char *)s_ap_config.ap.ssid, default_ssid,
          sizeof(s_ap_config.ap.ssid) - 1);
  s_ap_config.ap.ssid_len = strlen(default_ssid);
  s_ap_config.ap.channel = 1;
  s_ap_config.ap.max_connection = 4;

  // WPA2 takes an 8-63 character passphrase or a 64-digit hex key; anything
  // else makes esp_wifi_set_config() fail with ESP_ERR_WIFI_PASSWORD. The AP
  // is the setup and recovery path, so a bad configured password must not
  // abort boot: fall back to an open AP and say why.
  size_t pw_len = strlen(default_password);
  bool pw_valid = pw_len >= 8 && pw_len <= 64;
  if (pw_len == 64) {
    for (size_t i = 0; i < pw_len && pw_valid; i++) {
      pw_valid = isxdigit((unsigned char)default_password[i]) != 0;
    }
  }
  if (pw_len > 0 && !pw_valid) {
    ESP_LOGE(TAG,
             "AP password must be 8-63 characters or 64 hex digits (got %u "
             "characters); starting an open AP instead",
             (unsigned)pw_len);
  }

  if (!pw_valid) {
    s_ap_config.ap.authmode = WIFI_AUTH_OPEN;
  } else {
    // Like the STA key above, the field is taken without a terminator, so a
    // 64-digit hex key needs all 64 bytes.
    memcpy(s_ap_config.ap.password, default_password, pw_len);
    s_ap_config.ap.authmode = WIFI_AUTH_WPA2_PSK;
  }

  s_retry_num = 0;
  s_sta_connected = false;
  s_bssid_set = false;
  s_fallback_ap_active = true;
  s_manual_ap_active = false;
  invalidate_connect_workers();
  xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);

  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_config));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &s_ap_config));
  s_wifi_started = true;
  esp_err_t start_err = esp_wifi_start();
  if (start_err != ESP_OK) {
    s_wifi_started = false;
    ESP_ERROR_CHECK(start_err);
  }

  ESP_LOGI(TAG, "AP+STA mode started: AP SSID=%s", default_ssid);
  if (has_credentials) {
    ESP_LOGI(TAG, "Connecting to WiFi: %s", ssid);
  }
}

bool wifi_wait_connected(uint32_t timeout_ms) {
  if (!s_wifi_event_group) {
    return false;
  }

  TickType_t timeout_ticks =
      timeout_ms > 0 ? pdMS_TO_TICKS(timeout_ms) : portMAX_DELAY;
  EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
                                         WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                         pdFALSE, pdFALSE, timeout_ticks);

  if (bits & WIFI_CONNECTED_BIT) {
    return true;
  }
  if (bits & WIFI_FAIL_BIT) {
    ESP_LOGE(TAG, "Failed to connect to WiFi");
  }
  return false;
}

void wifi_get_mac_str(char *mac_str, size_t len) {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(mac_str, len, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1],
           mac[2], mac[3], mac[4], mac[5]);
}

bool wifi_is_connected(void) {
  return s_sta_connected;
}

esp_err_t wifi_get_ip_str(char *ip_str, size_t len) {
  if (!s_sta_netif || !ip_str || len == 0) {
    return ESP_ERR_INVALID_ARG;
  }

  esp_netif_ip_info_t ip_info;
  esp_err_t err = esp_netif_get_ip_info(s_sta_netif, &ip_info);
  if (err == ESP_OK) {
    snprintf(ip_str, len, IPSTR, IP2STR(&ip_info.ip));
  }
  return err;
}

esp_err_t wifi_scan(wifi_ap_record_t **ap_list, uint16_t *ap_count) {
  if (!ap_list || !ap_count) {
    return ESP_ERR_INVALID_ARG;
  }
  if (!s_scan_mutex ||
      xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(10000)) != pdTRUE) {
    ESP_LOGW(TAG, "WiFi scan skipped: scan lock timeout");
    return ESP_ERR_TIMEOUT;
  }

  // Stop any pending retry while scanning. Do not disconnect STA here:
  // in AP+STA provisioning mode a forced STA disconnect can briefly disturb
  // the SoftAP/captive-portal session and make phones reopen the portal loop.
  bool resume_retry = !s_sta_connected && sta_config_has_ssid();
  esp_timer_stop(s_retry_timer);

  // Clear BSSID lock so next connect can use a fresh scan result
  wifi_clear_bssid_lock();

  wifi_scan_config_t scan_config = {
      .ssid = NULL,
      .bssid = NULL,
      .channel = 0,
      .show_hidden = true,
  };

  esp_err_t err = esp_wifi_scan_start(&scan_config, true);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "WiFi scan failed: %s", esp_err_to_name(err));
    resume_retry_after_user_scan(resume_retry);
    xSemaphoreGive(s_scan_mutex);
    return err;
  }

  uint16_t number = 0;
  err = esp_wifi_scan_get_ap_num(&number);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to get AP count: %s", esp_err_to_name(err));
    resume_retry_after_user_scan(resume_retry);
    xSemaphoreGive(s_scan_mutex);
    return err;
  }

  if (number == 0) {
    *ap_list = NULL;
    *ap_count = 0;
    resume_retry_after_user_scan(resume_retry);
    xSemaphoreGive(s_scan_mutex);
    return ESP_OK;
  }

  wifi_ap_record_t *aps = malloc(sizeof(wifi_ap_record_t) * number);
  if (!aps) {
    resume_retry_after_user_scan(resume_retry);
    xSemaphoreGive(s_scan_mutex);
    return ESP_ERR_NO_MEM;
  }

  err = esp_wifi_scan_get_ap_records(&number, aps);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to get AP records: %s", esp_err_to_name(err));
    free(aps);
    resume_retry_after_user_scan(resume_retry);
    xSemaphoreGive(s_scan_mutex);
    return err;
  }

  *ap_list = aps;
  *ap_count = number;
  resume_retry_after_user_scan(resume_retry);
  xSemaphoreGive(s_scan_mutex);
  return ESP_OK;
}

void wifi_stop(void) {
  if (s_wifi_initialized && s_wifi_started) {
    esp_timer_stop(s_retry_timer);
    s_wifi_started = false;
    invalidate_connect_workers();
    wifi_clear_bssid_lock();
    esp_wifi_stop();
    s_sta_connected = false;
    s_retry_num = 0;
    if (xSemaphoreTake(s_ap_state_mutex, pdMS_TO_TICKS(10000)) == pdTRUE) {
      s_fallback_ap_active = false;
      s_manual_ap_active = false;
      xSemaphoreGive(s_ap_state_mutex);
    }
    if (s_wifi_event_group) {
      xEventGroupClearBits(s_wifi_event_group,
                           WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
    }
  }
}
