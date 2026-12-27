#pragma once
#include <Arduino.h>

/* Active buzzer driver (pin 25). */

#pragma once

#include <Arduino.h>

void buzzer_init();
void buzzer_beep(uint8_t count);

/* Shared "BEEP:<n>" handler for both links (USB serial and BLE write
 * characteristic). Ignores anything that isn't a BEEP command, clamps 1..10. */
void buzzer_command(const char* payload);
