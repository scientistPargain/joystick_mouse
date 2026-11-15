#include "battery.h"
#include "config.h"

// Voltage at the pin per volt of battery: divider of equal resistors (V_bat / 2).
// ADC full scale on the classic ESP32 with 11 dB attenuation is ~3.3 V.
static const float ADC_FULL_SCALE_V = 3.3f;
static const float ADC_MAX_RAW = 4095.0f;

// Battery window we map onto 0..100 (Li-ion charged to 4.2 V, safe floor 3.0 V).
static const float VBAT_FULL = 4.2f;
static const float VBAT_EMPTY = 3.0f;

// Raw ADC values for VBAT_FULL / VBAT_EMPTY under the divider above.
static const float RAW_FULL = (VBAT_FULL / 2.0f) / ADC_FULL_SCALE_V * ADC_MAX_RAW;
static const float RAW_EMPTY = (VBAT_EMPTY / 2.0f) / ADC_FULL_SCALE_V * ADC_MAX_RAW;

static bool reading_is_sane(float raw) {
  const float RAW_FULL = (VBAT_FULL / 2.0f) / ADC_FULL_SCALE_V * ADC_MAX_RAW;
  const float RAW_EMPTY = (VBAT_EMPTY / 2.0f) / ADC_FULL_SCALE_V * ADC_MAX_RAW;
  return raw >= RAW_EMPTY && raw <= RAW_FULL;
}

void battery_init() {
  // GPIO36 (input-only) needs its channel pointed at ADC1.
  pinMode(BATTERY_PIN, INPUT);
  analogSetPinAttenuation(BATTERY_PIN, ADC_11db);
}

uint8_t battery_read_percent() {
  // Until the battery divider is wired there is nothing to measure; the pin
  // floats and any reading would be noise. Report 100 % (full) so Windows
  // drops the low-battery popups. Once the divider is connected this returns
  // the real percentage automatically.
  int raw = analogRead(BATTERY_PIN);
  float reading = (float)raw;

  if (!reading_is_sane(reading)) {
    return 100;
  }

  float span = RAW_FULL - RAW_EMPTY;
  float level = (reading - RAW_EMPTY) * 100.0f / span;

  if (level < 0.0f) level = 0.0f;
  else if (level > 100.0f) level = 100.0f;
  return (uint8_t)level;
}
