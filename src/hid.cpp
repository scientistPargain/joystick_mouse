#include "hid.h"
#include "config.h"
#include "telemetry.h"

#include <BLEDevice.h>
#include <BLEHIDDevice.h>
#include <BLEServer.h>
#include <BLE2902.h>
#include <BLESecurity.h>
#include <BLEUtils.h>

// Windows only consumes the HID input report after an encrypted bond, and the
// library's inputReport() flags the characteristic encrypted. Accept "Just Works".
class SecurityCallbacks : public BLESecurityCallbacks {
public:
  bool onSecurityRequest() override { return true; }
  bool onConfirmPIN(uint32_t pin) override { return true; }
  uint32_t onPassKeyRequest() override { return 0; }
  void onPassKeyNotify(uint32_t pass_key) override { (void)pass_key; }
  void onAuthenticationComplete(esp_ble_auth_cmpl_t cmpl) override { (void)cmpl; }
};

static SecurityCallbacks securityCallbacks;

const uint8_t REPORT_ID_KEYBOARD = 2;
const uint8_t REPORT_ID_CONSUMER = 3;

static const uint8_t reportMap[] = {
    0x05, 0x01,   // USAGE_PAGE (Generic Desktop)
    0x09, 0x02,   // USAGE (Mouse)
    0xA1, 0x01,   // COLLECTION (Application)
    0x85, REPORT_ID_MOUSE,  // REPORT_ID (1)
    0x09, 0x01,   //   USAGE (Pointer)
    0xA1, 0x00,   //   COLLECTION (Physical)
    0x05, 0x09,   //     USAGE_PAGE (Button)
    0x19, 0x01,   //     USAGE_MINIMUM (Button 1)
    0x29, 0x03,   //     USAGE_MAXIMUM (Button 3)
    0x15, 0x00,   //     LOGICAL_MINIMUM (0)
    0x25, 0x01,   //     LOGICAL_MAXIMUM (1)
    0x95, 0x03,   //     REPORT_COUNT (3)
    0x75, 0x01,   //     REPORT_SIZE (1)
    0x81, 0x02,   //     INPUT (Data, Variable, Absolute)
    0x95, 0x01,   //     REPORT_COUNT (1)
    0x75, 0x05,   //     REPORT_SIZE (5)
    0x81, 0x03,   //     INPUT (Constant, Variable, Absolute) - padding
    0x05, 0x01,   //     USAGE_PAGE (Generic Desktop)
    0x09, 0x30,   //     USAGE (X)
    0x09, 0x31,   //     USAGE (Y)
    0x09, 0x38,   //     USAGE (Wheel)
    0x15, 0x81,   //     LOGICAL_MINIMUM (-127)
    0x25, 0x7F,   //     LOGICAL_MAXIMUM (127)
    0x75, 0x08,   //     REPORT_SIZE (8)
    0x95, 0x03,   //     REPORT_COUNT (3)
    0x81, 0x06,   //     INPUT (Data, Variable, Relative)
    0xC0,         //   END_COLLECTION
    0xC0,         // END_COLLECTION

    // ---- Report ID 2: Keyboard ----
    // TLC usage must be Generic Desktop / Keyboard: Windows' keyboard.inf
    // matches only that pair. With Keyboard/Keypad (05 07) here, the collection
    // got bound to input.inf (raw HID) and no keystrokes were ever produced.
    0x05, 0x01,   // USAGE_PAGE (Generic Desktop)
    0x09, 0x06,   // USAGE (Keyboard)
    0xA1, 0x01,   // COLLECTION (Application)
    0x85, REPORT_ID_KEYBOARD,
    0x05, 0x07,   //   USAGE_PAGE (Keyboard/Keypad)
    0x19, 0xE0,   //   USAGE_MINIMUM (224)  left control
    0x29, 0xE7,   //   USAGE_MAXIMUM (231)  right GUI
    0x15, 0x00,   //   LOGICAL_MINIMUM (0)
    0x25, 0x01,   //   LOGICAL_MAXIMUM (1)
    0x75, 0x01,   //   REPORT_SIZE (1)
    0x95, 0x08,   //   REPORT_COUNT (8)  modifier byte
    0x81, 0x02,   //   INPUT (Data, Variable, Absolute)
    0x81, 0x01,   //   INPUT (Constant, Variable, Absolute)  reserved byte
    0x05, 0x07,   //   USAGE_PAGE (Keyboard/Keypad)
    0x19, 0x00,   //   USAGE_MINIMUM (0)
    0x29, 0x65,   //   USAGE_MAXIMUM (101)
    0x15, 0x00,   //   LOGICAL_MINIMUM (0)
    0x25, 0x65,   //   LOGICAL_MAXIMUM (101)
    0x75, 0x08,   //   REPORT_SIZE (8)
    0x95, 0x06,   //   REPORT_COUNT (6)  up to 6 keys
    0x81, 0x00,   //   INPUT (Data, Array)
    0xC0,         // END_COLLECTION

    // ---- Report ID 3: Consumer Control ----
    // TLC usage Consumer/Consumer Control is what Windows binds to its
    // consumer-control driver, which turns these usages into media keys.
    0x05, 0x0C,   // USAGE_PAGE (Consumer)
    0x09, 0x01,   // USAGE (Consumer Control)
    0xA1, 0x01,   // COLLECTION (Application)
    0x85, REPORT_ID_CONSUMER,
    0x19, 0x00,   //   USAGE_MINIMUM (0)
    0x29, 0xEA,   //   USAGE_MAXIMUM (234, volume down — highest usage we emit)
    0x15, 0x00,   //   LOGICAL_MINIMUM (0)
    0x25, 0xEA,   //   LOGICAL_MAXIMUM (234) — Array logical max must equal usage max
    0x75, 0x10,   //   REPORT_SIZE (16)
    0x95, 0x01,   //   REPORT_COUNT (1)
    0x81, 0x00,   //   INPUT (Data, Array)
    0xC0          // END_COLLECTION
};

class ServerCallbacks : public BLEServerCallbacks {
public:
  void onConnect(BLEServer* server) override {
    connected = true;
    // Keep advertising while connected: a connected peripheral that goes dark
    // is invisible to other centrals (PC dashboard, phone). The HID connection
    // stays up; advertising just shares the radio's idle slots.
    server->getAdvertising()->start();
  }
  void onDisconnect(BLEServer* server) override {
    connected = false;
    server->getAdvertising()->start();
  }
  bool connected = false;
};

static ServerCallbacks serverCallbacks;
static BLEHIDDevice* hid = nullptr;
static BLECharacteristic* mouseInput = nullptr;
static BLECharacteristic* keyboardInput = nullptr;
static BLECharacteristic* consumerInput = nullptr;

bool hid_is_connected() {
  return serverCallbacks.connected;
}

// Create an input report characteristic without the library's encrypted-permit
// coating; on this board's precompiled SDK, encrypted characteristics become
// unreadable after every reboot (no bond keys persisted in NVS) and Windows
// lines up the stack silently with nothing subscribed.
static BLECharacteristic* create_input_report(BLEService* service, uint16_t reportId, uint8_t reportType) {
  BLECharacteristic* ch = service->createCharacteristic(
      BLEUUID((uint16_t)0x2a4d),
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  BLE2902* ccc = new BLE2902();
  ccc->setNotifications(true);
  ch->addDescriptor(ccc);
  BLEDescriptor* reportRef = new BLEDescriptor(BLEUUID((uint16_t)0x2908));
  uint8_t reportRefVal[] = { (uint8_t)reportId, reportType };
  reportRef->setValue(reportRefVal, sizeof(reportRefVal));
  ch->addDescriptor(reportRef);
  return ch;
}

void hid_init(const char* deviceName) {
  BLEDevice::init(deviceName);
  BLEDevice::setEncryptionLevel(ESP_BLE_SEC_ENCRYPT);
  BLEDevice::setSecurityCallbacks(&securityCallbacks);

  BLESecurity *security = new BLESecurity();
  security->setAuthenticationMode(ESP_LE_AUTH_REQ_SC_BOND);
  security->setKeySize(16);

  BLEServer* server = BLEDevice::createServer();
  server->setCallbacks(&serverCallbacks);

  hid = new BLEHIDDevice(server);
  hid->reportMap((uint8_t*)reportMap, sizeof(reportMap));
  hid->pnp(0x02, 0x046D, 0xC03E, 0x0100);
  hid->hidInfo(0x00, 0x02);               // country 0, flags: Normally Connectable

  BLEService* hidService = hid->hidService();
  mouseInput = create_input_report(hidService, REPORT_ID_MOUSE, 0x01);
  keyboardInput = create_input_report(hidService, REPORT_ID_KEYBOARD, 0x01);
  consumerInput = create_input_report(hidService, REPORT_ID_CONSUMER, 0x01);

  hid->startServices();
  telemetry_init(server);            // custom control service alongside HID
  hid->setBatteryLevel(100);

  BLEAdvertising* advertising = server->getAdvertising();
  advertising->addServiceUUID(hid->hidService()->getUUID());
  advertising->addServiceUUID(BLEUUID(TELEMETRY_SERVICE_UUID));
  advertising->setAppearance(0x03C2);      // General HID Device / Mouse
  advertising->setScanResponse(true);
  advertising->setMinPreferred(0x06);
  advertising->setMinPreferred(0x12);
  advertising->start();
}

void hid_set_battery_level(uint8_t percent) {
  if (hid) hid->setBatteryLevel(percent);
}

void hid_send_mouse_report(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel) {
  if (!serverCallbacks.connected) return;
  uint8_t report[4] = { (uint8_t)(buttons & 0x07), (uint8_t)dx, (uint8_t)dy, (uint8_t)wheel };
  mouseInput->setValue(report, sizeof(report));
  mouseInput->notify();
}

void hid_send_keyboard_report(uint8_t modifier, uint8_t key1) {
  if (!serverCallbacks.connected) return;
  uint8_t report[8] = { modifier, 0x00, key1, 0x00, 0x00, 0x00, 0x00, 0x00 };
  keyboardInput->setValue(report, sizeof(report));
  keyboardInput->notify();
}

void hid_send_consumer_report(uint16_t usage) {
  if (!serverCallbacks.connected) return;
  uint8_t report[2] = { (uint8_t)(usage & 0xFF), (uint8_t)((usage >> 8) & 0xFF) };
  consumerInput->setValue(report, sizeof(report));
  consumerInput->notify();
}
