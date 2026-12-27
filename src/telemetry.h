#pragma once

#include <Arduino.h>

/* BLE custom control service (0x2000-class, custom 128-bit UUIDs).
 * Carries the exact same `rawX,rawY,button\n` wire format as USB telemetry and
 * accepts `BEEP:<n>` on the write characteristic, so the PC dashboard can tune
 * the device completely over Bluetooth.
 *
 *   service / telemetry notify char: 00002a02-0000-1000-8000-00805f9b34fb
 *   write (control) char:            00002a03-0000-1000-8000-00805f9b34fb
 */

class BLEServer;

extern const char* TELEMETRY_SERVICE_UUID;

void telemetry_init(BLEServer* server);
void telemetry_send_frame(const char* frame, size_t len);
