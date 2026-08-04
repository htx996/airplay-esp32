#pragma once

#include <stdbool.h>
#include <stdint.h>

uint32_t wifi_reconnect_delay_ms(uint32_t attempt, uint32_t jitter_ms);
bool wifi_reconnect_should_enable_fallback(uint32_t attempt);
bool wifi_reconnect_should_refresh_bssid(uint32_t attempt);
