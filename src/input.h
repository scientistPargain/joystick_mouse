#pragma once

/* Input pipeline — pure decision logic, no Arduino Serial and no BLE inside.
 * Reads the two pot values and the button state each tick and produces one
 * HID report (buttons, dx, dy, wheel). Matches the behaviour the Python port
 * had, ported to C++.
 */

#include "config.h"

struct InputState {
  Profile profile;          // current profile
  float last_frame_time;    // seconds
  float stick_held_start;   // seconds, -1 when stick is released
  float subX, subY;         // sub-pixel accumulators
  bool button_down;         // physical button state
  unsigned long button_pressed_at; // millis()
  bool mode_shifted_this_press;    // pressed-edge flag: cycle only once per hold
  float lastCooldownTime;    // seconds, last Media/Arrow/key action (with cooldown)
  // Boot calibration: average the resting reading so media/arrow deadzones
  // aren't eaten by an off-center stick (e.g. 1960/2000 instead of 2048)
  int center_x, center_y;      // raw ADC midpoint after calibration (x=pot X, y=pot Y)
  float calib_sum_x, calib_sum_y;
  int calib_count;
};

struct MoveResult {
  int8_t dx;
  int8_t dy;
  int8_t wheel;
  uint8_t buttons;           // HID bitmask
  bool sniper_active;
  uint8_t mode_shift_beeps;  // beeps to emit on a hold-shift, else 0
  uint8_t keyboard_modifier; // 0 = no key pressed
  uint8_t keyboard_key1;      // 0 = no key (we only need one key at a time)
  uint16_t consumer_code;     // 0 = no consumer key
};

void inputStateInit(InputState& s);
MoveResult inputStep(InputState& s, int rawX, int rawY, int swPressed, float now);
const char* profileName(Profile p);
