// SPDX-FileCopyrightText: 2026 airplay-esp32 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Default identity used until a model has been saved in NVS. Keep this
// compatible with previously built firmware and existing Home pairings.
#ifdef CONFIG_AIRPLAY_HOMEKIT_SPEAKER_MODEL
#define AIRPLAY_MODEL_ID "AirPlaySpeaker1,1"
#else
#define AIRPLAY_MODEL_ID "AudioAccessory1,1"
#endif
