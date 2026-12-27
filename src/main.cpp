#include "config.h"
#include "buzzer.h"
#include "battery.h"
#include "hid.h"
#include "input.h"
#include "serial_commands.h"
#include "telemetry.h"

/* Wiring for the two input paths:
 *
 *   USB cable  -> telemetry (rawX,rawY,button\n) and BEEP commands
 *   Bluetooth  -> BLE HID (mouse/keyboard/consumer), the same telemetry and
 *                 BEEP commands via the custom control service
 *
 * main.cpp only ties those together; the input decision logic lives in
 * input.cpp, the HID service in hid.cpp, the custom service in telemetry.cpp.
 */

static InputState inputState;

void setup() {
  Serial.begin(115200);
  pinMode(SW_PIN, INPUT_PULLUP);
  buzzer_init();
  pinMode(BATTERY_PIN, INPUT);
  battery_init();
  analogSetAttenuation(ADC_11db);

  inputStateInit(inputState);
  hid_init("JoystickMouse");
  Serial.print("[MODE] ");
  Serial.println(profileName(inputState.profile));
}

void loop() {
  int rawX = analogRead(X_PIN);
  int rawY = analogRead(Y_PIN);
  int swRaw = digitalRead(SW_PIN); // 0 = pressed, 1 = released

  // USB telemetry: rawX,rawY,button\n — unchanged wire format, always printed
  // (the Python side ignores any line whose comma-split isn't exactly 3 fields,
  // so our [MODE]/[KEY]/[MEDIA] debug lines are dropped harmlessly).
  char frame[24];
  snprintf(frame, sizeof(frame), "%d,%d,%d\n", rawX, rawY, swRaw);
  Serial.print(frame);

  // BLE telemetry: identical bytes on the notify characteristic, throttled to
  // 20 Hz — the dashboard emits at most 50 Hz and this keeps the BLE tx queue
  // free for the HID reports.
  static unsigned long lastBleTx = 0;
  if (millis() - lastBleTx >= 50 && hid_is_connected()) {
    lastBleTx = millis();
    telemetry_send_frame(frame, strlen(frame));
  }

  // Bluetooth HID report
  float now = millis() / 1000.0f;
  int swPressed = (swRaw == LOW) ? 1 : 0;

  MoveResult mv = inputStep(inputState, rawX, rawY, swPressed, now);
  // Skip queueing the mouse report when nothing changed: idle identical reports
  // just overflow the BLE tx queue and spew rc=-1 from the stack. Motion keeps
  // the full rate — a dropped motion delta is lost cursor travel.
  static int lastDx = 127, lastDy = 127, lastWheel = -2, lastBtns = -1;
  if (mv.dx != lastDx || mv.dy != lastDy || mv.wheel != lastWheel || mv.buttons != lastBtns) {
    hid_send_mouse_report(mv.buttons, mv.dx, mv.dy, mv.wheel);
    lastDx = mv.dx; lastDy = mv.dy; lastWheel = mv.wheel; lastBtns = mv.buttons;
  }
  // Keyboards/consumer controls must not stream reports every 8 ms — BLE
  // notification bandwidth is finite and the mouse report already saturates it.
  // Send only on change.
  static uint8_t lastMod = 0, lastKey = 0;
  if (mv.keyboard_modifier != lastMod || mv.keyboard_key1 != lastKey) {
    Serial.print("[KEY] mod=");
    Serial.print(mv.keyboard_modifier);
    Serial.print(" key=");
    Serial.println(mv.keyboard_key1);
    hid_send_keyboard_report(mv.keyboard_modifier, mv.keyboard_key1);
    lastMod = mv.keyboard_modifier;
    lastKey = mv.keyboard_key1;
  }
  static uint16_t lastConsumer = 0;
  if (mv.consumer_code != lastConsumer) {
    Serial.print("[MEDIA] code=");
    Serial.println(mv.consumer_code);
    hid_send_consumer_report(mv.consumer_code);
    lastConsumer = mv.consumer_code;
  }

  // Profile switch beeps
  if (mv.mode_shift_beeps) {
    Serial.print("[MODE] ");
    Serial.println(profileName(inputState.profile));
    buzzer_beep(mv.mode_shift_beeps);
  }

  // Report battery level every 5 s so Windows shows a moving percentage
  static unsigned long lastBattery = 0;
  if (millis() - lastBattery >= 5000) {
    lastBattery = millis();
    hid_set_battery_level(battery_read_percent());
  }

  pump_serial_commands();
  delay(8);
}
