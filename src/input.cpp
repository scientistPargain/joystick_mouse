#include "input.h"
#include "config.h"   // profile names, constants

#include <math.h>

const char* profileName(Profile p) {
  switch (p) {
    case Profile::Mouse: return "Mouse Mode";
    case Profile::Scroll: return "Scroll Mode";
    case Profile::Media: return "Media Mode";
    case Profile::Arrow: return "Arrow Keys Mode";
  }
  return "Unknown";
}

void inputStateInit(InputState& s) {
  s.profile = Profile::Mouse;
  s.last_frame_time = -1.0f;      // -1 = first frame contributes nothing
  s.stick_held_start = -1.0f;
  s.subX = 0.0f;
  s.subY = 0.0f;
  s.button_down = false;
  s.button_pressed_at = 0;
  s.mode_shifted_this_press = false;
  s.lastCooldownTime = -100.0f;    // far enough in the past that the first stick trigger fires
  s.center_x = CENTER;
  s.center_y = CENTER;
  s.calib_sum_x = 0.0f;
  s.calib_sum_y = 0.0f;
  s.calib_count = 0;
}

static int8_t clampI8(float v) {
  if (v > 127) return 127;
  if (v < -127) return -127;
  return (int8_t)lroundf(v);
}

// HID consumer page (0x0C) usage codes we use
const uint16_t CONSUMER_PLAYPAUSE = 0x00CD;
const uint16_t CONSUMER_NEXT_TRACK = 0x00B5;
const uint16_t CONSUMER_PREV_TRACK = 0x00B6;
const uint16_t CONSUMER_VOLUME_UP = 0x00E9;
const uint16_t CONSUMER_VOLUME_DOWN = 0x00EA;
const uint16_t CONSUMER_MUTE = 0x00E2;

// HID keyboard page (0x07) usage codes
const uint8_t KEY_RIGHT = 0x4F;
const uint8_t KEY_LEFT = 0x50;
const uint8_t KEY_DOWN = 0x51;
const uint8_t KEY_UP = 0x52;
const uint8_t KEY_ENTER = 0x28;
const uint8_t KEY_TAB = 0x2B;

// Keyboard modifier bitmask (HID 0x07): left ctrl = bit0, left shift = bit1
const uint8_t MOD_LCTRL = 0x01;
const uint8_t MOD_LSHIFT = 0x02;

MoveResult inputStep(InputState& s, int rawX, int rawY, int swPressed, float now) {
  MoveResult out{};

  // Boot calibration: average the resting reading for the first ~50 samples.
  // The stick must be untouched at power-on, otherwise the center is skewed
  // (same assumption as the dashboard's recenter, applied automatically).
  if (s.calib_count < 50) {
    s.calib_sum_x += rawX;
    s.calib_sum_y += rawY;
    s.calib_count++;
    if (s.calib_count == 50) {
      s.center_x = (int)lroundf(s.calib_sum_x / 50.0f);
      s.center_y = (int)lroundf(s.calib_sum_y / 50.0f);
    }
    return out;   // silent output while calibrating
  }

  // Axes are swapped in this mounting: pot Y drives the pointer X axis.
  float pushX = (float)(rawY - s.center_y);   // horizontal
  float pushY = (float)(rawX - s.center_x);   // vertical

  bool buttonIsDown = swPressed != 0;   // 0 = released, any other = pressed

  // --- button state machine ---
  if (buttonIsDown && !s.button_down) {
    s.button_down = true;
    s.button_pressed_at = millis();
    s.mode_shifted_this_press = false;
  } else if (!buttonIsDown && s.button_down) {
    float held = (millis() - s.button_pressed_at) / 1000.0f;
    if (held <= TAP_THRESHOLD) {
      // short tap: hand off to the profile-specific click action
      if (s.profile == Profile::Mouse) {
        out.buttons |= HID_LEFT;
      } else if (s.profile == Profile::Scroll) {
        out.buttons |= HID_MIDDLE;
      } else if (s.profile == Profile::Media) {
        out.consumer_code = CONSUMER_PLAYPAUSE;
      } else if (s.profile == Profile::Arrow) {
        out.keyboard_key1 = KEY_ENTER;
      }
    }
    s.button_down = false;
    s.button_pressed_at = 0;
    s.stick_held_start = -1.0f;
  }

  bool sniper = false;
  if (s.button_down) {
    float held = (millis() - s.button_pressed_at) / 1000.0f;
    if (held > MODE_HOLD_THRESHOLD) {
      // profile switch: one cycle per hold, regardless of how long it stays held
      if (!s.mode_shifted_this_press) {
        s.profile = (Profile)(((uint8_t)s.profile + 1) % PROFILE_COUNT);
        out.mode_shift_beeps = (uint8_t)((uint8_t)s.profile + 1);
        s.mode_shifted_this_press = true;
      }
      sniper = (s.profile == Profile::Mouse);
    } else if (held > TAP_THRESHOLD) {
      sniper = (s.profile == Profile::Mouse);
    }
  }
  out.sniper_active = sniper;

  // --- pointer motion: only in Mouse Mode; other modes are keys-only for BLE ---
  if (s.profile == Profile::Mouse) {
    bool stickActive = fabs(pushX) > MOUSE_DEADZONE || fabs(pushY) > MOUSE_DEADZONE;

    float modifier;
    if (stickActive && !sniper) {
      if (s.stick_held_start < 0.0f) {
        s.stick_held_start = now;
      }
      float held = now - s.stick_held_start;
      float factor = 1.0f + (MAX_SPEED_MULT - 1.0f) * fminf(held / RAMP_TIME, 1.0f);
      modifier = BASE_SPEED * factor;
    } else if (sniper) {
      s.stick_held_start = -1.0f;
      modifier = BASE_SPEED * SNIPER_MULT;
    } else {
      s.stick_held_start = -1.0f;
      modifier = BASE_SPEED;
    }

    float dt = (s.last_frame_time < 0.0f) ? 0.0f : (now - s.last_frame_time);
    s.last_frame_time = now;
    if (dt <= 0.0f || dt > MAX_FRAME_GAP) dt = MAX_FRAME_GAP;

    float mx = (fabs(pushX) > MOUSE_DEADZONE) ? (pushX * modifier * dt) : 0.0f;
    float my = (fabs(pushY) > MOUSE_DEADZONE) ? (pushY * modifier * dt) : 0.0f;

    s.subX += mx;
    s.subY += my;
    int wholeX = (int)s.subX;
    int wholeY = (int)s.subY;
    s.subX -= wholeX;
    s.subY -= wholeY;
    out.dx = clampI8(wholeX);
    out.dy = clampI8(wholeY);
  } else {
    s.stick_held_start = -1.0f;
    s.subX = 0.0f;
    s.subY = 0.0f;
  }

  // --- keyboard/consumer key dispatch by profile ---
  if (s.profile == Profile::Scroll) {
    // Vertical axis drives the wheel: push up scrolls up (+1), no cooldown
    if (fabs(pushY) > SCROLL_DEADZONE) out.wheel = (pushY > 0) ? -1 : 1;
    // Horizontal axis cycles tabs: right = ctrl+tab, left = ctrl+shift+tab
    if (fabs(pushX) > SCROLL_DEADZONE && (now - s.lastCooldownTime) > SCROLL_COOLDOWN) {
      out.keyboard_key1 = KEY_TAB;
      out.keyboard_modifier = (pushX > 0) ? MOD_LCTRL : (MOD_LCTRL | MOD_LSHIFT);
      s.lastCooldownTime = now;
    }
    // Tap = middle click on release (handled above); hold = cycle profile.
    // Do NOT emit a held middle button here — it would engage Windows autoscroll.
  } else if (s.profile == Profile::Media) {
    if (now - s.lastCooldownTime > MEDIA_COOLDOWN) {
      uint16_t usage = 0;
      if (fabs(pushY) > MEDIA_DEADZONE) {
        usage = (pushY > 0) ? CONSUMER_VOLUME_DOWN : CONSUMER_VOLUME_UP;
      } else if (fabs(pushX) > MEDIA_DEADZONE) {
        usage = (pushX > 0) ? CONSUMER_NEXT_TRACK : CONSUMER_PREV_TRACK;
      }
      if (usage) {
        out.consumer_code = usage;
        s.lastCooldownTime = now;
      }
    }
  } else if (s.profile == Profile::Arrow) {
    if (now - s.lastCooldownTime > ARROW_COOLDOWN) {
      uint8_t key = 0;
      if (fabs(pushX) > ARROW_DEADZONE) {
        key = (pushX > 0) ? KEY_RIGHT : KEY_LEFT;
      } else if (fabs(pushY) > ARROW_DEADZONE) {
        key = (pushY > 0) ? KEY_DOWN : KEY_UP;
      }
      if (key) {
        out.keyboard_key1 = key;
        s.lastCooldownTime = now;
      }
    }
  }

  // --- buttons pass through by profile ---
  if (buttonIsDown) {
    if (s.profile == Profile::Mouse) out.buttons |= HID_LEFT;
    // Scroll / Media / Arrow need key press semantics, not continuous buttons
  }

  return out;
}
