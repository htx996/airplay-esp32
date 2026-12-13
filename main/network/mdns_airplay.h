// SPDX-FileCopyrightText: 2026 airplay-esp32 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "esp_err.h"
#include <stdbool.h>

/**
 * Initialize mDNS and advertise AirPlay 2 services
 *
 * This publishes:
 * - _airplay._tcp service (AirPlay 2)
 * - _raop._tcp service (Remote Audio Output Protocol)
 *
 * With all required TXT records for iOS to recognize the device
 */
void mdns_airplay_init(void);

/** Update the advertised HomeKit pairing state after enrollment/removal. */
esp_err_t mdns_airplay_update_homekit(void);

/** Publish the active sender's AirPlay group, or NULL when idle. */
esp_err_t mdns_airplay_update_group(const char *group_id, bool has_leader);

/** Update the advertised AirPlay and RAOP instance names. */
esp_err_t mdns_airplay_update_name(const char *device_name);
