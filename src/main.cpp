#include <Arduino.h>
#include <BluetoothSerial.h>

const int X_PIN = 34;
const int Y_PIN = 35;
const int SW_PIN = 32;
const int BUZZER_PIN = 25; // Connect active buzzer pin here

constexpr const char* BT_DEVICE_NAME = "JoystickMouse";
constexpr size_t CMD_LINE_MAX = 64;

BluetoothSerial SerialBT;
String usbLine, btLine;

void handle_beep_command(const String &command) {
  if (command.startsWith("BEEP:")) {
    int count = command.substring(5).toInt();
    for (int i = 0; i < count; i++) {
      digitalWrite(BUZZER_PIN, HIGH);
      delay(80); // Short, crisp beep
      digitalWrite(BUZZER_PIN, LOW);
      if (i < count - 1) delay(80); // Gap between multi-beeps
    }
  }
}

// Drains one link into its line buffer and dispatches complete lines.
// Non-blocking on purpose: a partial command is held until its newline arrives,
// so a stray byte without a '\n' can never freeze the loop.
void pump_commands(Stream &stream, String &line) {
  while (stream.available() > 0) {
    char c = (char)stream.read();
    if (c == '\n') {
      line.trim();
      if (line.length() > 0) handle_beep_command(line);
      line = "";
    } else if (line.length() < CMD_LINE_MAX) {
      line += c;
    }
  }
}

// One frame, both links. The device never has to know which link the PC picked.
void send_frame(int rawX, int rawY, int swValue) {
  char buf[32];
  snprintf(buf, sizeof buf, "%d,%d,%d\n", rawX, rawY, swValue);
  Serial.print(buf);
  if (SerialBT.hasClient()) SerialBT.write((uint8_t*)buf, strlen(buf));
}

void setup() {
  Serial.begin(115200);
  pinMode(SW_PIN, INPUT_PULLUP);
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW); // Start with buzzer silent

  analogSetAttenuation(ADC_11db);

  // SPP slave: Windows pairs with it once and exposes an incoming COM port.
  // Pairing auto-accepts any host.
  SerialBT.begin(BT_DEVICE_NAME);
}

void loop() {
  // --- READ SENSORS ---
  int rawX = analogRead(X_PIN);
  int rawY = analogRead(Y_PIN);
  int swValue = digitalRead(SW_PIN); // 0 = Pressed, 1 = Released

  send_frame(rawX, rawY, swValue);

  // --- LISTEN FOR PC COMMANDS (BUZZER AUDIO) ON BOTH LINKS ---
  pump_commands(Serial, usbLine);
  pump_commands(SerialBT, btLine);

  delay(8);
}
