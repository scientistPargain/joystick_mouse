#pragma once
#include <Arduino.h>   // for uint8_t / pinMode / analogRead

/* Li-ion/LiPo battery ADC reader.
 *
 * Hardware: divider from the battery positive to GPIO36 (ADC1_CH0) with two
 * 100 kΩ resistors, i.e. V_pin = V_bat / 2. ADC full-scale at 11 dB attenuation
 * on the classic ESP32 is nominally 3.3 V, so:
 *
 *   v_bat = adc_raw * (3.3 / 4095) * 2
 *
 * Li-ion discharge curve is not linear, so we map the measured V_bat linearly
 * over the safe window [3.0 V .. 4.2 V] onto [0 % .. 100 %].
 */

void battery_init();

// Returns the battery level 0..100 (not linear in the middle of the curve,
// but close enough for a percentage meter). Returns 0 when the reading looks
// unreasonable (e.g. device powered from USB, divider unconnected).
uint8_t battery_read_percent();
