#pragma once

#include <windows.h>

#include <stdbool.h>
#include <stdint.h>

/* Native Linux evdev FFB bridge.

   Wine 11's dinput HID-PID path cannot upload effects to a Logitech G29 (the
   wheel has no USB PID collection).  This client sends the same small command
   set used by the 838-15069 FFB board to a native helper which drives the
   wheel through Linux evdev. */

void ffp_bridge_set_strengths(
        uint8_t constant_strength,
        uint8_t damper_strength,
        uint8_t rumble_strength);

/* Enables the bridge and makes a first connection attempt.  Even if this
   returns false the bridge stays enabled and will retry periodically, so the
   helper may be started after the game. */
bool ffp_bridge_start(const wchar_t *host, uint16_t port);
void ffp_bridge_stop(void);
bool ffp_bridge_is_connected(void);

void ffp_bridge_toggle(bool active);
void ffp_bridge_constant_force(uint8_t direction, uint8_t force);
void ffp_bridge_rumble(uint8_t force, uint8_t period);
void ffp_bridge_damper(uint8_t force);
