#include "wifi_reconnect_policy.h"

#define WIFI_RECONNECT_MAX_JITTER_MS          1000U
#define WIFI_RECONNECT_MAX_DELAY_MS           31000U
#define WIFI_RECONNECT_FALLBACK_ATTEMPT       5U
#define WIFI_RECONNECT_BSSID_REFRESH_INTERVAL 4U

uint32_t wifi_reconnect_delay_ms(uint32_t attempt, uint32_t jitter_ms) {
  static const uint32_t delays_ms[] = {1000U, 2000U,  4000U,
                                       8000U, 15000U, 30000U};
  const uint32_t delay_count = sizeof(delays_ms) / sizeof(delays_ms[0]);
  uint32_t index = attempt > 0 ? attempt - 1U : 0U;
  if (index >= delay_count) {
    index = delay_count - 1U;
  }
  if (jitter_ms > WIFI_RECONNECT_MAX_JITTER_MS) {
    jitter_ms = WIFI_RECONNECT_MAX_JITTER_MS;
  }

  uint32_t delay_ms = delays_ms[index] + jitter_ms;
  return delay_ms > WIFI_RECONNECT_MAX_DELAY_MS ? WIFI_RECONNECT_MAX_DELAY_MS
                                                : delay_ms;
}

bool wifi_reconnect_should_enable_fallback(uint32_t attempt) {
  return attempt >= WIFI_RECONNECT_FALLBACK_ATTEMPT;
}

bool wifi_reconnect_should_refresh_bssid(uint32_t attempt) {
  return attempt > 0 && attempt % WIFI_RECONNECT_BSSID_REFRESH_INTERVAL == 0;
}
