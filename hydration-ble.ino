// Mizu Hydration Scale — BLE weight sensor firmware
// -----------------------------------------------------------------------------
// Target : ESP32 + HX711 24-bit ADC + load cell
// Role   : Reads weight from the load cell and broadcasts it over BLE as a
//          notifying GATT characteristic that the Mizu Android app subscribes to.
//
// GATT layout (custom service):
//   Service  a8f3c1d0-2b4e-4f6a-9c1d-3e5f7a9b0c2d   "Mizu Weight Service"
//     Char   a8f3c1d1-2b4e-4f6a-9c1d-3e5f7a9b0c2d   "Weight Measurement"
//            Properties: READ | NOTIFY
//            Payload:    4 bytes, IEEE-754 float32, little-endian, kilograms
//
// The characteristic notifies once per second (1 Hz) — a standard, low-power
// cadence for a sensor. A client can also issue a plain READ at any time to get
// the latest value.
//
// BLE on the ESP32 runs on its own FreeRTOS task, so the blocking HX711 reads in
// loop() do not interfere with the radio or an active connection.
// -----------------------------------------------------------------------------

#include "HX711.h"

#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>

// ---- HX711 wiring -----------------------------------------------------------
const int LOADCELL_DT_PIN  = 5;   // HX711 DOUT
const int LOADCELL_SCK_PIN = 4;   // HX711 PD_SCK

// ---- Calibration ------------------------------------------------------------
// CALIBRATION_FACTOR converts raw ADC counts into kilograms:
//     weight_kg = (raw_reading - tare_offset) / CALIBRATION_FACTOR
//
// How to find it (one-time, per load cell):
//   1. Flash this sketch with CALIBRATION_FACTOR = 1.0 and an empty scale.
//   2. Place a known mass (e.g. a 1.000 kg weight) on the cell.
//   3. Read the "raw (counts/kg) ->" line printed over Serial.
//   4. Set CALIBRATION_FACTOR to that printed counts-per-kg value and reflash.
// The default below is a placeholder — replace it with your measured value.
const float CALIBRATION_FACTOR = 420.0f;

// ---- Sampling / reporting ---------------------------------------------------
const uint8_t  SAMPLE_COUNT       = 3;     // averaged HX711 reads per measurement (noise filtering)
const uint32_t NOTIFY_INTERVAL_MS = 1000;  // 1 Hz — standard BLE sensor notification cadence

// ---- BLE identifiers --------------------------------------------------------
#define DEVICE_NAME        "Mizu Hydration Scale"
#define SERVICE_UUID       "a8f3c1d0-2b4e-4f6a-9c1d-3e5f7a9b0c2d"
#define WEIGHT_CHAR_UUID   "a8f3c1d1-2b4e-4f6a-9c1d-3e5f7a9b0c2d"

// ---- State ------------------------------------------------------------------
HX711 scale;
BLEServer         *pServer         = nullptr;
BLECharacteristic *pWeightChar     = nullptr;
bool               deviceConnected     = false;
bool               oldDeviceConnected  = false;
uint32_t           lastNotifyMs        = 0;

// Track connection state so we can re-advertise after a client disconnects.
class ServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer *server) override {
    deviceConnected = true;
    Serial.println("BLE: client connected");
  }
  void onDisconnect(BLEServer *server) override {
    deviceConnected = false;
    Serial.println("BLE: client disconnected");
  }
};

// Encode kilograms as a little-endian float32 and push it to the characteristic.
static void publishWeight(float weightKg) {
  uint8_t payload[sizeof(float)];
  memcpy(payload, &weightKg, sizeof(float));   // ESP32 is little-endian
  pWeightChar->setValue(payload, sizeof(payload));
  if (deviceConnected) {
    pWeightChar->notify();
  }
}

static void initLoadCell() {
  scale.begin(LOADCELL_DT_PIN, LOADCELL_SCK_PIN);

  // Wait for the HX711 to come online (a missing/miswired cell hangs here).
  while (!scale.is_ready()) {
    Serial.println("HX711 not found. Check wiring.");
    delay(500);
  }

  scale.set_scale(CALIBRATION_FACTOR);  // counts -> kilograms
  scale.tare();                         // zero out the current (no-load) reading
  Serial.println("HX711 ready and tared.");
}

static void initBle() {
  BLEDevice::init(DEVICE_NAME);

  pServer = BLEDevice::createServer();
  pServer->setCallbacks(new ServerCallbacks());

  BLEService *pService = pServer->createService(SERVICE_UUID);

  pWeightChar = pService->createCharacteristic(
      WEIGHT_CHAR_UUID,
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  pWeightChar->addDescriptor(new BLE2902());   // CCCD: lets clients subscribe to notifications

  pService->start();

  BLEAdvertising *pAdvertising = BLEDevice::getAdvertising();
  pAdvertising->addServiceUUID(SERVICE_UUID);
  pAdvertising->setScanResponse(true);
  pAdvertising->setMinPreferred(0x06);  // preferred conn interval ~7.5ms (improves iOS connection)
  pAdvertising->setMaxPreferred(0x12);  // preferred conn interval ~22.5ms
  BLEDevice::startAdvertising();

  Serial.print("BLE advertising as \"");
  Serial.print(DEVICE_NAME);
  Serial.println("\". Waiting for a client...");
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("Mizu Hydration Scale starting...");

  initLoadCell();
  initBle();
}

void loop() {
  // --- Re-advertise after a disconnect so the next client can find us ---------
  if (!deviceConnected && oldDeviceConnected) {
    delay(500);                    // give the BLE stack time to finish the teardown
    pServer->startAdvertising();
    Serial.println("BLE: re-advertising");
    oldDeviceConnected = deviceConnected;
  }
  if (deviceConnected && !oldDeviceConnected) {
    oldDeviceConnected = deviceConnected;
  }

  // --- Sample + publish at a fixed 1 Hz cadence ------------------------------
  uint32_t now = millis();
  if (now - lastNotifyMs >= NOTIFY_INTERVAL_MS) {
    lastNotifyMs = now;

    if (scale.is_ready()) {
      float weightKg = scale.get_units(SAMPLE_COUNT);  // averaged, calibrated kilograms
      publishWeight(weightKg);

      Serial.print("weight: ");
      Serial.print(weightKg, 3);
      Serial.print(" kg  (counts/kg -> ");
      Serial.print(scale.get_value(SAMPLE_COUNT) / max(weightKg, 0.0001f), 1);
      Serial.println(")");
    } else {
      Serial.println("HX711 not ready, skipping sample");
    }
  }
}
