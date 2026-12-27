#include "telemetry.h"
#include "buzzer.h"

#include <BLEServer.h>
#include <BLEService.h>
#include <BLECharacteristic.h>
#include <BLE2902.h>
#include <BLEUUID.h>

const char* TELEMETRY_SERVICE_UUID = "00002a02-0000-1000-8000-00805f9b34fb";
static const char* CONTROL_UUID = "00002a03-0000-1000-8000-00805f9b34fb";

static BLECharacteristic* telemetryChar = nullptr;

class ControlCallbacks : public BLECharacteristicCallbacks {
public:
  void onWrite(BLECharacteristic* ch) override {
    std::string v = ch->getValue();
    if (!v.empty()) buzzer_command(v.c_str());
  }
};
static ControlCallbacks controlCallbacks;

void telemetry_init(BLEServer* server) {
  BLEService* service = server->createService(BLEUUID(TELEMETRY_SERVICE_UUID), 8);

  telemetryChar = service->createCharacteristic(
      BLEUUID(TELEMETRY_SERVICE_UUID),
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  BLE2902* ccc = new BLE2902();
  ccc->setNotifications(true);   // CCCD default on: subscriber needs no explicit write first
  telemetryChar->addDescriptor(ccc);

  BLECharacteristic* control = service->createCharacteristic(
      BLEUUID(CONTROL_UUID),
      BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  control->setCallbacks(&controlCallbacks);

  service->start();
}

void telemetry_send_frame(const char* frame, size_t len) {
  if (!telemetryChar) return;
  telemetryChar->setValue((uint8_t*)frame, len);
  telemetryChar->notify();
}
