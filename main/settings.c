// SPDX-FileCopyrightText: 2026 airplay-esp32 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "settings.h"
#include "airplay_model.h"

#include "dac.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "driver/gpio.h"
#include "nvs.h"
#include "soc/soc_caps.h"
#include "sdkconfig.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "settings";

#define NVS_NAMESPACE  "airplay"
#define NVS_KEY_VOLUME "volume_db"
#ifdef CONFIG_BT_A2DP_ENABLE
#define NVS_KEY_BT_VOLUME "bt_vol"
#endif
#define NVS_KEY_WIFI_SSID        "wifi_ssid"
#define NVS_KEY_WIFI_PASSWORD    "wifi_pass"
#define NVS_KEY_DEVICE_NAME      "device_name"
#define NVS_KEY_AIRPLAY_MODEL    "ap_model"
#define NVS_KEY_LEGACY_EQ_GAINS "eq_gains"
#define NVS_KEY_LED_BRIGHTNESS   "led_bright"
#define NVS_KEY_METADATA_ENABLED "metadata_en"
#define NVS_KEY_WEB_LOG_ENABLED  "web_log_en"
#define NVS_KEY_GPIO_CFG         "gpio_cfg"
#define NVS_KEY_POWER_CYCLES     "pc_cycles"
#define NVS_KEY_POWER_PENDING    "pc_pending"
#define NVS_KEY_POWER_ARM        "pc_arm"
#define NVS_KEY_POWER_LEGACY     "boot_count"
#define NVS_KEY_CHANNEL_MODE   "chan_mode"
#define NVS_KEY_SUB_OFFSET     "sub_off"
#define NVS_KEY_AMP_GAIN       "amp_gain"
#define NVS_KEY_AMP_MUTE       "amp_mute"
#define NVS_KEY_AMP_MIX        "amp_mix"
#define NVS_KEY_OUT_DELAY      "out_delay"
#define NVS_KEY_FIRST_PBTL     "amp1_pbtl"
#define NVS_KEY_SECOND_PBTL    "amp2_pbtl"
#define NVS_KEY_USB_PD_VOLTS   "pd_volts"
#define NVS_KEY_FULL_VOLUME    "full_vol"
#define NVS_KEY_ANALOG_GAIN    "analog_gain"
#define NVS_KEY_USB_PD_AUTO    "pd_auto"
#define NVS_KEY_ANALOG_AUTO    "again_auto"
#define NVS_KEY_SOFTWARE_EQ_AB "sw_eq_ab"
#define NVS_KEY_AIRPLAY_V1     "ap_v1"
#define NVS_KEY_CH_TRIM        "ch_trim"
#define NVS_KEY_SENDSPIN       "ss_en"
#ifdef CONFIG_DLNA_EXPERIMENTAL
#define NVS_KEY_NETWORK_INPUTS "net_inputs"
#define NVS_KEY_NETWORK_FORMAT "net_format"
#endif

#define MAX_WIFI_SSID_LEN     32
#define MAX_WIFI_PASSWORD_LEN 64
#define MAX_DEVICE_NAME_LEN   64

// Cached values. Only ever used on a board that has never stored a volume,
// so err quiet: an amplified board at half scale is startlingly loud, and a
// sender that already agrees with the level we report never corrects it.
static float g_volume_db = -24.0f; /* default: 20 % */
static bool g_volume_loaded = false;
static bool g_volume_dirty = false;

#ifdef CONFIG_BT_A2DP_ENABLE
static uint8_t g_bt_volume = 25; /* default: 20 % */
static bool g_bt_volume_loaded = false;
#endif

static settings_gpio_config_t g_gpio_config;
static bool g_gpio_loaded = false;
static bool g_airplay_metadata_enabled = true;
static bool g_web_log_enabled = false;

// A fixed allowlist keeps Bonjour, /info and RTSP in agreement and avoids
// persisting malformed client-provided model strings. The active value is
// only changed during startup; a save takes effect after the next reboot.
static const char *const airplay_models[] = {
    "AirPlaySpeaker1,1", "AirPort10,115",
    "AudioAccessory5,1", "AudioAccessory1,1", "AudioAccessory6,1",
    "AppleTV6,2",
};
static const char *g_airplay_model_active = AIRPLAY_MODEL_ID;
static const char *g_airplay_model_configured = AIRPLAY_MODEL_ID;

static const char *canonical_airplay_model(const char *model) {
  if (!model) return NULL;
  for (size_t i = 0; i < sizeof(airplay_models) / sizeof(airplay_models[0]);
       ++i) {
    if (strcmp(model, airplay_models[i]) == 0) return airplay_models[i];
  }
  return NULL;
}

typedef struct {
  uint8_t completed_cycles;
  bool boot_pending;
  bool arm_next_boot;
} power_cycle_state_t;

static esp_err_t erase_key_if_exists(nvs_handle_t nvs, const char *key) {
  esp_err_t err = nvs_erase_key(nvs, key);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    return ESP_OK;
  }
  return err;
}

static esp_err_t clear_wifi_credentials_locked(nvs_handle_t nvs) {
  esp_err_t err = erase_key_if_exists(nvs, NVS_KEY_WIFI_SSID);
  if (err != ESP_OK) {
    return err;
  }

  return erase_key_if_exists(nvs, NVS_KEY_WIFI_PASSWORD);
}

static esp_err_t get_power_cycle_state_locked(nvs_handle_t nvs,
                                              power_cycle_state_t *state) {
  if (!state) {
    return ESP_ERR_INVALID_ARG;
  }

  state->completed_cycles = 0;
  state->boot_pending = false;
  state->arm_next_boot = false;

  uint8_t cycles = 0;
  esp_err_t err = nvs_get_u8(nvs, NVS_KEY_POWER_CYCLES, &cycles);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    err = ESP_OK;
  } else if (err != ESP_OK) {
    return err;
  }

  uint8_t pending = 0;
  esp_err_t pending_err = nvs_get_u8(nvs, NVS_KEY_POWER_PENDING, &pending);
  if (pending_err == ESP_ERR_NVS_NOT_FOUND) {
    pending_err = ESP_OK;
  }
  if (pending_err != ESP_OK) {
    return pending_err;
  }

  uint8_t arm = 0;
  esp_err_t arm_err = nvs_get_u8(nvs, NVS_KEY_POWER_ARM, &arm);
  if (arm_err == ESP_ERR_NVS_NOT_FOUND) {
    arm_err = ESP_OK;
  }
  if (arm_err != ESP_OK) {
    return arm_err;
  }

  state->completed_cycles = cycles;
  state->boot_pending = pending != 0;
  state->arm_next_boot = arm != 0;
  return ESP_OK;
}

static esp_err_t
set_power_cycle_state_locked(nvs_handle_t nvs,
                             const power_cycle_state_t *state) {
  if (!state) {
    return ESP_ERR_INVALID_ARG;
  }

  esp_err_t err;
  if (state->completed_cycles == 0) {
    err = erase_key_if_exists(nvs, NVS_KEY_POWER_CYCLES);
  } else {
    err = nvs_set_u8(nvs, NVS_KEY_POWER_CYCLES, state->completed_cycles);
  }
  if (err != ESP_OK) {
    return err;
  }

  if (!state->boot_pending) {
    err = erase_key_if_exists(nvs, NVS_KEY_POWER_PENDING);
  } else {
    err = nvs_set_u8(nvs, NVS_KEY_POWER_PENDING, 1);
  }
  if (err != ESP_OK) {
    return err;
  }

  if (!state->arm_next_boot) {
    err = erase_key_if_exists(nvs, NVS_KEY_POWER_ARM);
  } else {
    err = nvs_set_u8(nvs, NVS_KEY_POWER_ARM, 1);
  }
  return err;
}

static esp_err_t clear_power_cycle_state_locked(nvs_handle_t nvs) {
  return erase_key_if_exists(nvs, NVS_KEY_POWER_LEGACY);
}

static bool is_countable_power_cycle_reset(esp_reset_reason_t reason) {
  return reason == ESP_RST_POWERON || reason == ESP_RST_BROWNOUT;
}

void settings_get_default_gpio_config(settings_gpio_config_t *config) {
  if (!config) {
    return;
  }

  *config = (settings_gpio_config_t){
      .i2s_sck = CONFIG_I2S_SCK_IO,
      .i2s_bck = CONFIG_I2S_BCK_IO,
      .i2s_ws = CONFIG_I2S_WS_IO,
      .i2s_do = CONFIG_I2S_DO_IO,
      .i2s_gnd = CONFIG_I2S_GND_IO,
      .i2s_vcc = CONFIG_I2S_VCC_IO,
      .dac_i2c_sda = CONFIG_DAC_I2C_SDA,
      .dac_i2c_scl = CONFIG_DAC_I2C_SCL,
      .jack = CONFIG_JACK_GPIO,
      .spkfault = CONFIG_SPKFAULT_GPIO,
      .mute = CONFIG_MUTE_GPIO,
      .led_status = CONFIG_LED_STATUS_GPIO,
      .led_error = CONFIG_LED_ERROR_GPIO,
      .led_rgb = CONFIG_LED_RGB_GPIO,
      .btn_play_pause = CONFIG_BTN_PLAY_PAUSE_GPIO,
      .btn_volume_up = CONFIG_BTN_VOLUME_UP_GPIO,
      .btn_volume_down = CONFIG_BTN_VOLUME_DOWN_GPIO,
      .btn_next = CONFIG_BTN_NEXT_GPIO,
      .btn_prev = CONFIG_BTN_PREV_GPIO,
  };
}

bool settings_is_valid_gpio(int gpio) {
  return gpio == -1 || (gpio >= 0 && gpio < SOC_GPIO_PIN_COUNT);
}

/* BCLK, WS and DOUT are mandatory for the I2S transmitter.  MCLK and the
 * convenience power pins are optional, but every configured I2S-side signal
 * must be output-capable and unique.  Rejecting this before NVS is important:
 * an invalid saved map otherwise makes audio_output_init() fail on every boot
 * and removes the web UI path that could repair it. */
static bool
settings_gpio_i2s_config_valid(const settings_gpio_config_t *config) {
  if (!config || !GPIO_IS_VALID_OUTPUT_GPIO(config->i2s_bck) ||
      !GPIO_IS_VALID_OUTPUT_GPIO(config->i2s_ws) ||
      !GPIO_IS_VALID_OUTPUT_GPIO(config->i2s_do)) {
    return false;
  }

  const int pins[] = {config->i2s_sck, config->i2s_bck, config->i2s_ws,
                      config->i2s_do,  config->i2s_gnd, config->i2s_vcc};
  for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i) {
    if (pins[i] >= 0 && !GPIO_IS_VALID_OUTPUT_GPIO(pins[i])) {
      return false;
    }
    for (size_t j = i + 1; pins[i] >= 0 && j < sizeof(pins) / sizeof(pins[0]);
         ++j) {
      if (pins[i] == pins[j]) {
        return false;
      }
    }
  }
  return true;
}

static bool settings_gpio_config_valid(const settings_gpio_config_t *config) {
  return config && settings_gpio_i2s_config_valid(config) &&
         settings_is_valid_gpio(config->i2s_sck) &&
         settings_is_valid_gpio(config->i2s_bck) &&
         settings_is_valid_gpio(config->i2s_ws) &&
         settings_is_valid_gpio(config->i2s_do) &&
         settings_is_valid_gpio(config->i2s_gnd) &&
         settings_is_valid_gpio(config->i2s_vcc) &&
         settings_is_valid_gpio(config->dac_i2c_sda) &&
         settings_is_valid_gpio(config->dac_i2c_scl) &&
         settings_is_valid_gpio(config->jack) &&
         settings_is_valid_gpio(config->spkfault) &&
         settings_is_valid_gpio(config->mute) &&
         settings_is_valid_gpio(config->led_status) &&
         settings_is_valid_gpio(config->led_error) &&
         settings_is_valid_gpio(config->led_rgb) &&
         settings_is_valid_gpio(config->btn_play_pause) &&
         settings_is_valid_gpio(config->btn_volume_up) &&
         settings_is_valid_gpio(config->btn_volume_down) &&
         settings_is_valid_gpio(config->btn_next) &&
         settings_is_valid_gpio(config->btn_prev);
}

static bool g_airplay_v1;
static bool g_airplay_v1_configured;
#ifdef CONFIG_DLNA_EXPERIMENTAL
static uint8_t g_network_inputs_active, g_network_inputs_configured;
static uint32_t g_network_format;
#include "network_format.h"
#endif

#ifdef CONFIG_SENDSPIN_ENABLE
static bool g_sendspin_enabled;
static bool g_sendspin_enabled_configured;
#endif

esp_err_t settings_init(void) {
  settings_get_default_gpio_config(&g_gpio_config);
  g_gpio_loaded = true;

  // Load volume on init
#ifdef CONFIG_DLNA_EXPERIMENTAL
  g_network_inputs_active = settings_network_inputs_supported();
  __atomic_store_n(&g_network_format, 0, __ATOMIC_RELEASE);
#endif
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err == ESP_OK) {
    int32_t vol_fixed;
    err = nvs_get_i32(nvs, NVS_KEY_VOLUME, &vol_fixed);
    if (err == ESP_OK) {
      g_volume_db = (float)vol_fixed / 100.0f;
      g_volume_loaded = true;
      ESP_LOGI(TAG, "Loaded volume: %.2f dB", g_volume_db);
    }

    uint8_t airplay_v1;
    if (nvs_get_u8(nvs, NVS_KEY_AIRPLAY_V1, &airplay_v1) == ESP_OK) {
      g_airplay_v1 = airplay_v1 != 0;
      ESP_LOGI(TAG, "Loaded AirPlay mode: %s",
               g_airplay_v1 ? "v1 (classic RAOP)" : "v2");
    }

    char saved_model[32];
    size_t saved_model_size = sizeof(saved_model);
    if (nvs_get_str(nvs, NVS_KEY_AIRPLAY_MODEL, saved_model,
                    &saved_model_size) == ESP_OK) {
      const char *model = canonical_airplay_model(saved_model);
      if (model) {
        g_airplay_model_active = model;
        g_airplay_model_configured = model;
        ESP_LOGI(TAG, "Loaded AirPlay model: %s", model);
      } else {
        ESP_LOGW(TAG, "Ignoring unsupported saved AirPlay model");
      }
    }

    uint8_t metadata_enabled = 1;
    err = nvs_get_u8(nvs, NVS_KEY_METADATA_ENABLED, &metadata_enabled);
    if (err == ESP_OK) {
      g_airplay_metadata_enabled = metadata_enabled != 0;
      ESP_LOGI(TAG, "Loaded AirPlay metadata setting: %s",
               g_airplay_metadata_enabled ? "enabled" : "disabled");
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
      ESP_LOGW(TAG,
               "Failed to load AirPlay metadata setting: %s; using enabled",
               esp_err_to_name(err));
    }

    uint8_t web_log_enabled = 0;
    err = nvs_get_u8(nvs, NVS_KEY_WEB_LOG_ENABLED, &web_log_enabled);
    if (err == ESP_OK) {
      g_web_log_enabled = web_log_enabled != 0;
      ESP_LOGI(TAG, "Loaded Web log setting: %s",
               g_web_log_enabled ? "enabled" : "disabled");
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
      ESP_LOGW(TAG, "Failed to load Web log setting: %s; using disabled",
               esp_err_to_name(err));
    }

    size_t gpio_size = sizeof(g_gpio_config);
    err = nvs_get_blob(nvs, NVS_KEY_GPIO_CFG, &g_gpio_config, &gpio_size);
    if (err == ESP_OK && gpio_size == sizeof(g_gpio_config) &&
        settings_gpio_config_valid(&g_gpio_config)) {
      ESP_LOGI(TAG, "Loaded GPIO overrides from NVS");
    } else {
      settings_get_default_gpio_config(&g_gpio_config);
      if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "GPIO override blob missing or invalid, using defaults");
      }
    }

#ifdef CONFIG_SENDSPIN_ENABLE
    uint8_t sendspin;
    if (nvs_get_u8(nvs, NVS_KEY_SENDSPIN, &sendspin) == ESP_OK) {
      g_sendspin_enabled = sendspin != 0;
      ESP_LOGI(TAG, "Loaded Sendspin: %s",
               g_sendspin_enabled ? "enabled" : "disabled");
    }
#endif

    #ifdef CONFIG_DLNA_EXPERIMENTAL
    uint8_t network_inputs;
    if (nvs_get_u8(nvs, NVS_KEY_NETWORK_INPUTS, &network_inputs) == ESP_OK)
      g_network_inputs_active = network_inputs & settings_network_inputs_supported();
    uint32_t format;
    if (nvs_get_u32(nvs, NVS_KEY_NETWORK_FORMAT, &format) == ESP_OK &&
        network_format_valid(format & 0xfffffu, format >> 20))
      __atomic_store_n(&g_network_format, format, __ATOMIC_RELEASE);
    #endif
    nvs_close(nvs);
  }
#ifdef CONFIG_DLNA_EXPERIMENTAL
  g_network_inputs_configured = g_network_inputs_active;
#endif

  g_airplay_v1_configured = g_airplay_v1;
#ifdef CONFIG_SENDSPIN_ENABLE
  g_sendspin_enabled_configured = g_sendspin_enabled;
#endif

  return ESP_OK;
}

esp_err_t settings_get_volume(float *volume_db) {
  if (!volume_db) {
    return ESP_ERR_INVALID_ARG;
  }

  /* Hand back the default rather than failing, so a board that has never
   * stored a volume still applies one. Reporting not-found left every caller
   * to skip the DAC write entirely, which left the amplifier at its own
   * register default of full scale. */
  *volume_db = g_volume_db;
  return ESP_OK;
}

esp_err_t settings_set_volume(float volume_db) {
  // Skip if unchanged
  if (g_volume_loaded && volume_db == g_volume_db) {
    return ESP_OK;
  }

  dac_set_volume(volume_db);

  g_volume_db = volume_db;
  g_volume_loaded = true;
  g_volume_dirty = true;
  return ESP_OK;
}

esp_err_t settings_persist_volume(void) {
  if (!g_volume_loaded || !g_volume_dirty) {
    return ESP_OK;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  int32_t vol_fixed = (int32_t)(g_volume_db * 100.0f);
  err = nvs_set_i32(nvs, NVS_KEY_VOLUME, vol_fixed);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }

  nvs_close(nvs);

  if (err == ESP_OK) {
    g_volume_dirty = false;
    ESP_LOGI(TAG, "Persisted volume: %.2f dB", g_volume_db);
  } else {
    ESP_LOGE(TAG, "Failed to persist volume: %s", esp_err_to_name(err));
  }

  return err;
}

#ifdef CONFIG_BT_A2DP_ENABLE
esp_err_t settings_get_bt_volume(uint8_t *volume) {
  if (!volume) {
    return ESP_ERR_INVALID_ARG;
  }
  if (!g_bt_volume_loaded) {
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
    if (err != ESP_OK) {
      return err;
    }
    err = nvs_get_u8(nvs, NVS_KEY_BT_VOLUME, &g_bt_volume);
    nvs_close(nvs);
    if (err != ESP_OK) {
      return err;
    }
    g_bt_volume_loaded = true;
  }
  *volume = g_bt_volume;
  return ESP_OK;
}

esp_err_t settings_set_bt_volume(uint8_t volume) {
  if (g_bt_volume_loaded && volume == g_bt_volume) {
    return ESP_OK;
  }

  g_bt_volume = volume;
  g_bt_volume_loaded = true;
  return ESP_OK;
}

esp_err_t settings_persist_bt_volume(void) {
  if (!g_bt_volume_loaded) {
    return ESP_OK;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_u8(nvs, NVS_KEY_BT_VOLUME, g_bt_volume);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Persisted BT volume: %d/127", g_bt_volume);
  } else {
    ESP_LOGE(TAG, "Failed to persist BT volume: %s", esp_err_to_name(err));
  }
  return err;
}
#endif

esp_err_t settings_get_wifi_ssid(char *ssid, size_t len) {
  if (!ssid || len == 0) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  size_t required_size = len;
  err = nvs_get_str(nvs, NVS_KEY_WIFI_SSID, ssid, &required_size);
  nvs_close(nvs);

  if (err == ESP_OK && required_size > len) {
    return ESP_ERR_NVS_INVALID_LENGTH;
  }

  return err;
}

esp_err_t settings_get_wifi_password(char *password, size_t len) {
  if (!password || len == 0) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  size_t required_size = len;
  err = nvs_get_str(nvs, NVS_KEY_WIFI_PASSWORD, password, &required_size);
  nvs_close(nvs);

  if (err == ESP_OK && required_size > len) {
    return ESP_ERR_NVS_INVALID_LENGTH;
  }

  return err;
}

esp_err_t settings_set_wifi_credentials(const char *ssid,
                                        const char *password) {
  if (!ssid || strlen(ssid) == 0 || strlen(ssid) > MAX_WIFI_SSID_LEN) {
    return ESP_ERR_INVALID_ARG;
  }
  if (!password || strlen(password) > MAX_WIFI_PASSWORD_LEN) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_str(nvs, NVS_KEY_WIFI_SSID, ssid);
  if (err == ESP_OK) {
    err = nvs_set_str(nvs, NVS_KEY_WIFI_PASSWORD, password);
  }
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }

  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved WiFi credentials: SSID=%s", ssid);
  } else {
    ESP_LOGE(TAG, "Failed to save WiFi credentials: %s", esp_err_to_name(err));
  }

  return err;
}

esp_err_t settings_clear_wifi_credentials(void) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = clear_wifi_credentials_locked(nvs);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }

  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Cleared saved WiFi credentials");
  } else {
    ESP_LOGE(TAG, "Failed to clear WiFi credentials: %s", esp_err_to_name(err));
  }

  return err;
}

esp_err_t settings_record_power_cycle_boot(bool *wifi_reset_triggered) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS for boot counter: %s",
             esp_err_to_name(err));
    return err;
  }

  if (wifi_reset_triggered) {
    *wifi_reset_triggered = false;
  }

  power_cycle_state_t state = {0};
  err = get_power_cycle_state_locked(nvs, &state);
  if (err != ESP_OK) {
    nvs_close(nvs);
    ESP_LOGE(TAG, "Failed to read power-cycle state: %s", esp_err_to_name(err));
    return err;
  }

  esp_reset_reason_t reason = esp_reset_reason();
  if (!is_countable_power_cycle_reset(reason)) {
    power_cycle_state_t baseline = {0};
    baseline.arm_next_boot = true;
    err = set_power_cycle_state_locked(nvs, &baseline);
    if (err == ESP_OK) {
      err = clear_power_cycle_state_locked(nvs);
    }
    if (err == ESP_OK) {
      err = nvs_commit(nvs);
    }
    if (err == ESP_OK) {
      ESP_LOGI(TAG, "Cleared power-cycle sequence after non-power reset (%d)",
               reason);
    }
    nvs_close(nvs);
    return err;
  }

  if (state.boot_pending && state.completed_cycles < UINT8_MAX) {
    state.completed_cycles++;
    state.boot_pending = false;
    ESP_LOGI(TAG, "Completed rapid power-cycle round: %u/%d",
             state.completed_cycles, SETTINGS_POWER_CYCLE_WIFI_RESET_THRESHOLD);
  }

  if (state.completed_cycles >= SETTINGS_POWER_CYCLE_WIFI_RESET_THRESHOLD) {
    err = clear_wifi_credentials_locked(nvs);
    if (err == ESP_OK) {
      power_cycle_state_t baseline = {0};
      baseline.arm_next_boot = true;
      err = set_power_cycle_state_locked(nvs, &baseline);
    }
    if (err == ESP_OK) {
      err = clear_power_cycle_state_locked(nvs);
    }
    if (err == ESP_OK) {
      err = nvs_commit(nvs);
    }
    if (err == ESP_OK) {
      if (wifi_reset_triggered) {
        *wifi_reset_triggered = true;
      }
      ESP_LOGW(TAG,
               "Detected %d completed power-cycle rounds; cleared WiFi "
               "credentials",
               SETTINGS_POWER_CYCLE_WIFI_RESET_THRESHOLD);
    }
  } else if (state.arm_next_boot || state.completed_cycles > 0) {
    state.boot_pending = true;
    state.arm_next_boot = false;
    err = set_power_cycle_state_locked(nvs, &state);
    if (err == ESP_OK) {
      err = clear_power_cycle_state_locked(nvs);
    }
    if (err == ESP_OK) {
      err = nvs_commit(nvs);
    }
    if (err == ESP_OK) {
      ESP_LOGI(TAG, "Power-cycle sequence armed: %u/%d rounds completed",
               state.completed_cycles,
               SETTINGS_POWER_CYCLE_WIFI_RESET_THRESHOLD);
    }
  } else {
    power_cycle_state_t baseline = {0};
    baseline.arm_next_boot = true;
    err = set_power_cycle_state_locked(nvs, &baseline);
    if (err == ESP_OK) {
      err = clear_power_cycle_state_locked(nvs);
    }
    if (err == ESP_OK) {
      err = nvs_commit(nvs);
    }
    if (err == ESP_OK) {
      ESP_LOGI(TAG,
               "Ignoring current power-on state; next power-on -> power-off "
               "starts round 1");
    }
  }

  nvs_close(nvs);
  return err;
}

esp_err_t settings_clear_power_cycle_counter(void) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS for clearing boot counter: %s",
             esp_err_to_name(err));
    return err;
  }

  power_cycle_state_t state = {0};
  err = get_power_cycle_state_locked(nvs, &state);
  if (err == ESP_OK && (state.completed_cycles != 0 || state.boot_pending ||
                        state.arm_next_boot)) {
    power_cycle_state_t baseline = {0};
    baseline.arm_next_boot = true;
    err = set_power_cycle_state_locked(nvs, &baseline);
    if (err == ESP_OK) {
      err = clear_power_cycle_state_locked(nvs);
    }
    if (err == ESP_OK) {
      err = nvs_commit(nvs);
    }
    if (err == ESP_OK) {
      ESP_LOGI(TAG,
               "Power-cycle round timed out; cleared sequence and re-armed "
               "next boot as round 1");
    }
  }

  nvs_close(nvs);
  return err;
}

bool settings_has_wifi_credentials(void) {
  char ssid[MAX_WIFI_SSID_LEN + 1];
  return settings_get_wifi_ssid(ssid, sizeof(ssid)) == ESP_OK;
}

esp_err_t settings_get_device_name(char *name, size_t len) {
  if (!name || len == 0) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err == ESP_OK) {
    size_t required_size = len;
    err = nvs_get_str(nvs, NVS_KEY_DEVICE_NAME, name, &required_size);
    nvs_close(nvs);

    if (err == ESP_OK && required_size <= len) {
      return ESP_OK;
    }
  }

  // Return default if not found or error
  strncpy(name, SETTINGS_DEFAULT_DEVICE_NAME, len - 1);
  name[len - 1] = '\0';
  return ESP_OK;
}

esp_err_t settings_set_device_name(const char *name) {
  if (!name || strlen(name) == 0 || strlen(name) > MAX_DEVICE_NAME_LEN) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_str(nvs, NVS_KEY_DEVICE_NAME, name);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }

  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved device name: %s", name);
  } else {
    ESP_LOGE(TAG, "Failed to save device name: %s", esp_err_to_name(err));
  }

  return err;
}

const char *settings_get_airplay_model(void) {
  return g_airplay_model_active;
}

const char *settings_get_airplay_model_configured(void) {
  return g_airplay_model_configured;
}

esp_err_t settings_set_airplay_model(const char *model) {
  const char *canonical = canonical_airplay_model(model);
  if (!canonical) return ESP_ERR_INVALID_ARG;
  if (strcmp(canonical, g_airplay_model_configured) == 0) return ESP_OK;

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) return err;
  err = nvs_set_str(nvs, NVS_KEY_AIRPLAY_MODEL, canonical);
  if (err == ESP_OK) err = nvs_commit(nvs);
  nvs_close(nvs);
  if (err == ESP_OK) {
    g_airplay_model_configured = canonical;
    ESP_LOGI(TAG, "Saved AirPlay model for next restart: %s", canonical);
  }
  return err;
}

void settings_device_name_to_hostname(const char *name, char *out,
                                      size_t out_len) {
  if (!out || out_len < 2) {
    return;
  }

  size_t j = 0;
  for (size_t i = 0; name && name[i] && j < out_len - 1; i++) {
    char c = name[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9')) {
      out[j++] = c;
    } else if (j > 0 && out[j - 1] != '-') {
      out[j++] = '-';
    }
  }
  while (j > 0 && out[j - 1] == '-') {
    j--;
  }

  if (j == 0) {
    // No ASCII survived (e.g. an all-Cyrillic name). Suffix the MAC so two
    // such devices do not both answer to the same hostname.
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(out, out_len, "esp32-airplay-%02x%02x%02x", mac[3], mac[4],
             mac[5]);
    return;
  }

  out[j] = '\0';
}

/* ================================================================== */
/*  LED Brightness                                                     */
/* ================================================================== */

esp_err_t settings_get_led_brightness(uint8_t *brightness) {
  if (!brightness) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  err = nvs_get_u8(nvs, NVS_KEY_LED_BRIGHTNESS, brightness);
  nvs_close(nvs);
  return err;
}

esp_err_t settings_set_led_brightness(uint8_t brightness) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    return err;
  }

  err = nvs_set_u8(nvs, NVS_KEY_LED_BRIGHTNESS, brightness);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved LED brightness: %u", brightness);
  }
  return err;
}

bool settings_airplay_metadata_enabled(void) {
  return g_airplay_metadata_enabled;
}

esp_err_t settings_set_airplay_metadata_enabled(bool enabled) {
  if (enabled == g_airplay_metadata_enabled) {
    return ESP_OK;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS for AirPlay metadata setting: %s",
             esp_err_to_name(err));
    return err;
  }

  err = nvs_set_u8(nvs, NVS_KEY_METADATA_ENABLED, enabled ? 1 : 0);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    g_airplay_metadata_enabled = enabled;
    ESP_LOGI(TAG, "Saved AirPlay metadata setting: %s",
             enabled ? "enabled" : "disabled");
  } else {
    ESP_LOGE(TAG, "Failed to save AirPlay metadata setting: %s",
             esp_err_to_name(err));
  }
  return err;
}

bool settings_web_log_enabled(void) {
  return g_web_log_enabled;
}

esp_err_t settings_set_web_log_enabled(bool enabled) {
  if (enabled == g_web_log_enabled) {
    return ESP_OK;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS for Web log setting: %s",
             esp_err_to_name(err));
    return err;
  }

  err = nvs_set_u8(nvs, NVS_KEY_WEB_LOG_ENABLED, enabled ? 1 : 0);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    g_web_log_enabled = enabled;
    ESP_LOGI(TAG, "Saved Web log setting: %s",
             enabled ? "enabled" : "disabled");
  } else {
    ESP_LOGE(TAG, "Failed to save Web log setting: %s",
             esp_err_to_name(err));
  }
  return err;
}

esp_err_t settings_get_gpio_config(settings_gpio_config_t *config) {
  if (!config) {
    return ESP_ERR_INVALID_ARG;
  }

  if (!g_gpio_loaded) {
    settings_get_default_gpio_config(&g_gpio_config);
    g_gpio_loaded = true;
  }

  *config = g_gpio_config;
  return ESP_OK;
}

esp_err_t settings_set_gpio_config(const settings_gpio_config_t *config) {
  if (!settings_gpio_config_valid(config)) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_blob(nvs, NVS_KEY_GPIO_CFG, config, sizeof(*config));
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }

  nvs_close(nvs);

  if (err == ESP_OK) {
    g_gpio_config = *config;
    g_gpio_loaded = true;
    ESP_LOGI(TAG, "Saved GPIO overrides");
  } else {
    ESP_LOGE(TAG, "Failed to save GPIO overrides: %s", esp_err_to_name(err));
  }

  return err;
}

/* ================================================================== */
/*  Output channel mode                                                */
/* ================================================================== */

esp_err_t settings_get_channel_mode(uint8_t *mode) {
  if (!mode) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  err = nvs_get_u8(nvs, NVS_KEY_CHANNEL_MODE, mode);
  nvs_close(nvs);
  return err;
}

esp_err_t settings_set_channel_mode(uint8_t mode) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_u8(nvs, NVS_KEY_CHANNEL_MODE, mode);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved channel mode: %d", mode);
  } else {
    ESP_LOGE(TAG, "Failed to save channel mode: %s", esp_err_to_name(err));
  }
  return err;
}

esp_err_t settings_get_legacy_eq_gains(
    float gain_db[SETTINGS_LEGACY_EQ_BANDS]) {
  if (!gain_db) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  size_t len = sizeof(float) * SETTINGS_LEGACY_EQ_BANDS;
  err = nvs_get_blob(nvs, NVS_KEY_LEGACY_EQ_GAINS, gain_db, &len);
  nvs_close(nvs);
  if (err == ESP_OK && len != sizeof(float) * SETTINGS_LEGACY_EQ_BANDS) {
    return ESP_ERR_INVALID_SIZE;
  }
  return err;
}

/* ================================================================== */
/*  Sub level offset                                                   */
/* ================================================================== */

esp_err_t settings_get_sub_offset(float *offset_db) {
  if (!offset_db) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  int32_t fixed;
  err = nvs_get_i32(nvs, NVS_KEY_SUB_OFFSET, &fixed);
  nvs_close(nvs);
  if (err == ESP_OK) {
    *offset_db = (float)fixed / 100.0f;
  }
  return err;
}

esp_err_t settings_set_sub_offset(float offset_db) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_i32(nvs, NVS_KEY_SUB_OFFSET, (int32_t)(offset_db * 100.0f));
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved sub offset: %.1f dB", offset_db);
  } else {
    ESP_LOGE(TAG, "Failed to save sub offset: %s", esp_err_to_name(err));
  }
  return err;
}

/* ================================================================== */
/*  Level trim                                                         */
/* ================================================================== */

esp_err_t settings_get_amp_gain(float gain_db[SETTINGS_AMP_OUTPUTS]) {
  if (!gain_db) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  size_t len = sizeof(float) * SETTINGS_AMP_OUTPUTS;
  err = nvs_get_blob(nvs, NVS_KEY_AMP_GAIN, gain_db, &len);
  nvs_close(nvs);
  if (err == ESP_OK && len != sizeof(float) * SETTINGS_AMP_OUTPUTS) {
    return ESP_ERR_INVALID_SIZE;
  }
  return err;
}

esp_err_t settings_set_amp_gain(const float gain_db[SETTINGS_AMP_OUTPUTS]) {
  if (!gain_db) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_blob(nvs, NVS_KEY_AMP_GAIN, gain_db,
                     sizeof(float) * SETTINGS_AMP_OUTPUTS);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved amp levels: %+.1f %+.1f %+.1f %+.1f dB", gain_db[0],
             gain_db[1], gain_db[2], gain_db[3]);
  } else {
    ESP_LOGE(TAG, "Failed to save amp levels: %s", esp_err_to_name(err));
  }
  return err;
}

esp_err_t settings_get_channel_trim(float trim_db[SETTINGS_CHANNELS]) {
  if (!trim_db) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  size_t len = sizeof(float) * SETTINGS_CHANNELS;
  err = nvs_get_blob(nvs, NVS_KEY_CH_TRIM, trim_db, &len);
  nvs_close(nvs);
  if (err == ESP_OK && len != sizeof(float) * SETTINGS_CHANNELS) {
    return ESP_ERR_INVALID_SIZE;
  }
  return err;
}

esp_err_t settings_set_channel_trim(const float trim_db[SETTINGS_CHANNELS]) {
  if (!trim_db) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_blob(nvs, NVS_KEY_CH_TRIM, trim_db,
                     sizeof(float) * SETTINGS_CHANNELS);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved channel trim: A %+.1f dB, B %+.1f dB", trim_db[0],
             trim_db[1]);
  } else {
    ESP_LOGE(TAG, "Failed to save channel trim: %s", esp_err_to_name(err));
  }
  return err;
}

esp_err_t settings_get_amp_mute(uint8_t mute[SETTINGS_AMP_OUTPUTS]) {
  if (!mute) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  size_t len = SETTINGS_AMP_OUTPUTS;
  err = nvs_get_blob(nvs, NVS_KEY_AMP_MUTE, mute, &len);
  nvs_close(nvs);
  if (err == ESP_OK && len != SETTINGS_AMP_OUTPUTS) {
    return ESP_ERR_INVALID_SIZE;
  }
  return err;
}

esp_err_t settings_set_amp_mute(const uint8_t mute[SETTINGS_AMP_OUTPUTS]) {
  if (!mute) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_blob(nvs, NVS_KEY_AMP_MUTE, mute, SETTINGS_AMP_OUTPUTS);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to save amp mutes: %s", esp_err_to_name(err));
  }
  return err;
}

esp_err_t settings_get_amp_mix(uint8_t mix[SETTINGS_AMPS]) {
  if (!mix) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  size_t len = SETTINGS_AMPS;
  err = nvs_get_blob(nvs, NVS_KEY_AMP_MIX, mix, &len);
  nvs_close(nvs);
  if (err == ESP_OK && len != SETTINGS_AMPS) {
    return ESP_ERR_INVALID_SIZE;
  }
  return err;
}

esp_err_t settings_set_amp_mix(const uint8_t mix[SETTINGS_AMPS]) {
  if (!mix) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_blob(nvs, NVS_KEY_AMP_MIX, mix, SETTINGS_AMPS);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved amp input routing: 1 %u, 2 %u", mix[0], mix[1]);
  } else {
    ESP_LOGE(TAG, "Failed to save amp input routing: %s", esp_err_to_name(err));
  }
  return err;
}

esp_err_t settings_get_output_delay_us(uint16_t us[SETTINGS_DELAY_OUTPUTS]) {
  if (!us) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  size_t len = SETTINGS_DELAY_OUTPUTS * sizeof(uint16_t);
  err = nvs_get_blob(nvs, NVS_KEY_OUT_DELAY, us, &len);
  nvs_close(nvs);
  if (err == ESP_OK && len != SETTINGS_DELAY_OUTPUTS * sizeof(uint16_t)) {
    return ESP_ERR_INVALID_SIZE;
  }
  return err;
}

esp_err_t
settings_set_output_delay_us(const uint16_t us[SETTINGS_DELAY_OUTPUTS]) {
  if (!us) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_blob(nvs, NVS_KEY_OUT_DELAY, us,
                     SETTINGS_DELAY_OUTPUTS * sizeof(uint16_t));
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to save output delays: %s", esp_err_to_name(err));
  }
  return err;
}

/* ================================================================== */
/*  Primary amplifier wiring                                           */
/* ================================================================== */

esp_err_t settings_get_first_pbtl(bool *pbtl) {
  if (!pbtl) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  uint8_t stored;
  err = nvs_get_u8(nvs, NVS_KEY_FIRST_PBTL, &stored);
  nvs_close(nvs);
  if (err == ESP_OK) {
    *pbtl = stored != 0;
  }
  return err;
}

esp_err_t settings_set_first_pbtl(bool pbtl) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_u8(nvs, NVS_KEY_FIRST_PBTL, pbtl ? 1 : 0);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved primary amplifier: %s", pbtl ? "PBTL mono" : "stereo");
  } else {
    ESP_LOGE(TAG, "Failed to save primary amplifier wiring: %s",
             esp_err_to_name(err));
  }
  return err;
}

/* ================================================================== */
/*  Dual DAC (second amplifier) wiring                                 */
/* ================================================================== */

esp_err_t settings_get_second_pbtl(bool *pbtl) {
  if (!pbtl) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  uint8_t stored;
  err = nvs_get_u8(nvs, NVS_KEY_SECOND_PBTL, &stored);
  nvs_close(nvs);
  if (err == ESP_OK) {
    *pbtl = stored != 0;
  }
  return err;
}

esp_err_t settings_set_second_pbtl(bool pbtl) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_u8(nvs, NVS_KEY_SECOND_PBTL, pbtl ? 1 : 0);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved second amplifier: %s", pbtl ? "PBTL mono" : "stereo");
  } else {
    ESP_LOGE(TAG, "Failed to save second amplifier wiring: %s",
             esp_err_to_name(err));
  }
  return err;
}

/* Held in half-dB steps. */
static esp_err_t get_half_db(const char *key, float *db) {
  if (!db) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  int8_t half_db;
  err = nvs_get_i8(nvs, key, &half_db);
  nvs_close(nvs);
  if (err == ESP_OK) {
    *db = (float)half_db / 2.0f;
  }
  return err;
}

static esp_err_t set_half_db(const char *key, const char *what, float db) {
  if (!(db >= -60.0f && db <= 0.0f)) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_i8(nvs, key, (int8_t)lroundf(db * 2.0f));
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved %s: %.1f dB", what, db);
  } else {
    ESP_LOGE(TAG, "Failed to save %s: %s", what, esp_err_to_name(err));
  }
  return err;
}

esp_err_t settings_get_full_volume_db(float *db) {
  return get_half_db(NVS_KEY_FULL_VOLUME, db);
}

esp_err_t settings_set_full_volume_db(float db) {
  return set_half_db(NVS_KEY_FULL_VOLUME, "digital gain", db);
}

esp_err_t settings_get_analog_gain_db(float *db) {
  return get_half_db(NVS_KEY_ANALOG_GAIN, db);
}

esp_err_t settings_set_analog_gain_db(float db) {
  return set_half_db(NVS_KEY_ANALOG_GAIN, "analog gain", db);
}

esp_err_t settings_get_usb_pd_volts(int *volts) {
  if (!volts) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err != ESP_OK) {
    return ESP_ERR_NOT_FOUND;
  }

  uint8_t stored;
  err = nvs_get_u8(nvs, NVS_KEY_USB_PD_VOLTS, &stored);
  nvs_close(nvs);
  if (err == ESP_OK) {
    *volts = stored;
  }
  return err;
}

esp_err_t settings_set_usb_pd_volts(int volts) {
  if (volts < 0 || volts > UINT8_MAX) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_u8(nvs, NVS_KEY_USB_PD_VOLTS, (uint8_t)volts);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved USB-PD voltage: %d V", volts);
  } else {
    ESP_LOGE(TAG, "Failed to save USB-PD voltage: %s", esp_err_to_name(err));
  }
  return err;
}

/* Both automatic choices default to on: a board that has never been told
 * otherwise picks its own supply and gain. One that saved a value by hand
 * before the choice existed keeps it. */
static bool get_auto(const char *key, const char *manual_key) {
  nvs_handle_t nvs;
  if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) {
    return true;
  }
  uint8_t stored;
  bool on;
  if (nvs_get_u8(nvs, key, &stored) == ESP_OK) {
    on = stored != 0;
  } else {
    on = nvs_find_key(nvs, manual_key, NULL) != ESP_OK;
  }
  nvs_close(nvs);
  return on;
}

static esp_err_t set_auto(const char *key, const char *what, bool on) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_u8(nvs, key, on ? 1 : 0);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved %s: %s", what, on ? "automatic" : "set by hand");
  } else {
    ESP_LOGE(TAG, "Failed to save %s: %s", what, esp_err_to_name(err));
  }
  return err;
}

bool settings_get_usb_pd_auto(void) {
  return get_auto(NVS_KEY_USB_PD_AUTO, NVS_KEY_USB_PD_VOLTS);
}

esp_err_t settings_set_usb_pd_auto(bool on) {
  return set_auto(NVS_KEY_USB_PD_AUTO, "USB-PD voltage", on);
}

bool settings_get_analog_auto(void) {
  return get_auto(NVS_KEY_ANALOG_AUTO, NVS_KEY_ANALOG_GAIN);
}

esp_err_t settings_set_analog_auto(bool on) {
  return set_auto(NVS_KEY_ANALOG_AUTO, "analog gain", on);
}

bool settings_get_software_eq_ab(void) {
  nvs_handle_t nvs;
  if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) {
    return false;
  }
  uint8_t stored = 0;
  nvs_get_u8(nvs, NVS_KEY_SOFTWARE_EQ_AB, &stored);
  nvs_close(nvs);
  return stored != 0;
}

esp_err_t settings_set_software_eq_ab(bool on) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }
  err = nvs_set_u8(nvs, NVS_KEY_SOFTWARE_EQ_AB, on ? 1 : 0);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);
  if (err == ESP_OK) {
    ESP_LOGI(TAG, "Saved EQ engine: %s", on ? "ESP32" : "amplifier DSP");
  } else {
    ESP_LOGE(TAG, "Failed to save EQ engine: %s", esp_err_to_name(err));
  }
  return err;
}

/* ================================================================== */
/*  AirPlay protocol mode                                             */
/* ================================================================== */

bool settings_airplay_v1(void) {
  return g_airplay_v1;
}

bool settings_airplay_v1_configured(void) {
  return g_airplay_v1_configured;
}

esp_err_t settings_set_airplay_v1(bool v1) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_u8(nvs, NVS_KEY_AIRPLAY_V1, v1 ? 1 : 0);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    // Deliberately not applied to g_airplay_v1: the running services were
    // built around the old value and only a restart can rebuild them.
    g_airplay_v1_configured = v1;
    ESP_LOGI(TAG, "Saved AirPlay mode: %s", v1 ? "v1 (classic RAOP)" : "v2");
  } else {
    ESP_LOGE(TAG, "Failed to save AirPlay mode: %s", esp_err_to_name(err));
  }
  return err;
}

#ifdef CONFIG_SENDSPIN_ENABLE
/* ================================================================== */
/*  Sendspin                                                          */
/* ================================================================== */

bool settings_sendspin_enabled(void) {
  return g_sendspin_enabled;
}

bool settings_sendspin_enabled_configured(void) {
  return g_sendspin_enabled_configured;
}

esp_err_t settings_set_sendspin_enabled(bool enabled) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_u8(nvs, NVS_KEY_SENDSPIN, enabled ? 1 : 0);
  if (err == ESP_OK) {
    err = nvs_commit(nvs);
  }
  nvs_close(nvs);

  if (err == ESP_OK) {
    // Not applied to g_sendspin_enabled: the endpoint, the mDNS record and
    // the timeline are all built at startup.
    g_sendspin_enabled_configured = enabled;
    ESP_LOGI(TAG, "Saved Sendspin: %s", enabled ? "enabled" : "disabled");
  } else {
    ESP_LOGE(TAG, "Failed to save Sendspin: %s", esp_err_to_name(err));
  }
  return err;
}
#endif

#ifdef CONFIG_DLNA_EXPERIMENTAL
uint32_t settings_network_format(void) {
  return __atomic_load_n(&g_network_format, __ATOMIC_ACQUIRE);
}
esp_err_t settings_set_network_format(uint32_t rate, unsigned bits) {
  if (!network_format_valid(rate, bits)) return ESP_ERR_INVALID_ARG;
  uint32_t format = rate | ((uint32_t)bits << 20);
  if (format == settings_network_format()) return ESP_OK;
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) return err;
  err = nvs_set_u32(nvs, NVS_KEY_NETWORK_FORMAT, format);
  if (err == ESP_OK) err = nvs_commit(nvs);
  nvs_close(nvs);
  if (err == ESP_OK) __atomic_store_n(&g_network_format, format, __ATOMIC_RELEASE);
  return err;
}
uint8_t settings_network_inputs_supported(void) {
#ifdef CONFIG_MIPLAY_EXPERIMENTAL
  return NETWORK_INPUT_DLNA | NETWORK_INPUT_MIPLAY;
#else
  return NETWORK_INPUT_DLNA;
#endif
}
uint8_t settings_network_inputs_active(void) { return g_network_inputs_active; }
uint8_t settings_network_inputs_configured(void) { return g_network_inputs_configured; }
esp_err_t settings_set_network_inputs(uint8_t mask) {
  if (mask & ~settings_network_inputs_supported()) return ESP_ERR_INVALID_ARG;
  if (mask == g_network_inputs_configured) return ESP_OK;
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err != ESP_OK) return err;
  err = nvs_set_u8(nvs, NVS_KEY_NETWORK_INPUTS, mask);
  if (err == ESP_OK) err = nvs_commit(nvs);
  nvs_close(nvs);
  if (err == ESP_OK) g_network_inputs_configured = mask;
  return err;
}
#endif
