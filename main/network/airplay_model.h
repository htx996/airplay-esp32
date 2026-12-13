// SPDX-FileCopyrightText: 2026 airplay-esp32 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Apple Home enrolls generic AirPlay speakers. The former HomePod identity
// remains selectable for users who prefer its icon over Home enrollment.
#ifdef CONFIG_AIRPLAY_HOMEKIT_SPEAKER_MODEL
#define AIRPLAY_MODEL_ID "AirPlaySpeaker1,1"
#else
#define AIRPLAY_MODEL_ID "AudioAccessory1,1"
#endif
