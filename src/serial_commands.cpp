#include "serial_commands.h"
#include "buzzer.h"

#include <Arduino.h>

void pump_serial_commands() {
  if (Serial.available() <= 0) return;

  String command = Serial.readStringUntil('\n');
  command.trim();
  if (command.length() == 0) return;

  buzzer_command(command.c_str());
}
