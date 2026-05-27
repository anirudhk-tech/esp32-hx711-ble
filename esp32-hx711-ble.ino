// Mizu Hydration Scale — BLE weight sensor firmware
// -----------------------------------------------------------------------------
// Target : ESP32 + HX711 24-bit ADC + load cell
// Role   : Reads weight from the load cell and broadcasts it over BLE using the
//          standard Bluetooth SIG Weight Scale Service, so the Mizu Android app
//          (and any generic BLE weight-scale client) can read it.
//
// GATT layout (Bluetooth SIG assigned 16-bit UUIDs):
//   Service  0x181D  Weight Scale
//     Char   0x2A9D  Weight Measurement    [NOTIFY]
//                    3 bytes: flags (0x00, SI) + weight uint16 LE @ 0.005 kg
//                    -> weight_kg = raw * 0.005
//     Char   0x2A9E  Weight Scale Feature  [READ]
//                    uint32 LE; weight-resolution field set to 0.005 kg
//
// The measurement notifies once per second (1 Hz) — a standard, low-power cadence
// for a sensor. Clients subscribe to the Weight Measurement characteristic to
// receive the stream.
//
// BLE on the ESP32 runs on its own FreeRTOS task, so the blocking HX711 reads in
// loop() do not interfere with the radio or an active connection.
// -----------------------------------------------------------------------------

#include "HX711.h"

#include <math.h>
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
//   3. Read the "counts/kg ->" line printed over Serial.
//   4. Set CALIBRATION_FACTOR to that printed counts-per-kg value and reflash.
// The default below is a placeholder — replace it with your measured value.
const float CALIBRATION_FACTOR = 420.0f;

// ---- Sampling / reporting ---------------------------------------------------
const uint8_t  SAMPLE_COUNT         = 3;       // averaged HX711 reads per measurement (noise filtering)
const uint32_t NOTIFY_INTERVAL_MS   = 1000;    // 1 Hz — standard BLE sensor notification cadence
const float    WEIGHT_RESOLUTION_KG = 0.005f;  // SIG SI weight resolution (kg per raw count)

// ---- BLE identifiers (Bluetooth SIG assigned numbers) -----------------------
#define DEVICE_NAME "Mizu Hydration Scale"
static const uint16_t WEIGHT_SCALE_SERVICE_UUID = 0x181D;  // Weight Scale Service
static const uint16_t WEIGHT_MEASUREMENT_UUID   = 0x2A9D;  // Weight Measurement
static const uint16_t WEIGHT_FEATURE_UUID       = 0x2A9E;  // Weight Scale Feature

// ---- State ------------------------------------------------------------------
HX711 scale;
BLEServer         *pServer        = nullptr;
BLECharacteristic *pWeightChar    = nullptr;
bool               deviceConnected    = false;
bool               oldDeviceConnected = false;
uint32_t           lastNotifyMs       = 0;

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

// Encode kilograms as the SIG Weight Measurement payload and push it out:
//   byte 0  : flags  (0x00 -> SI units, no timestamp / user id / BMI-height)
//   byte 1-2: weight, uint16 little-endian, raw = weight_kg / 0.005
static void publishWeight(float weightKg) {
  if (weightKg < 0.0f) weightKg = 0.0f;                       // uint16 carries no sign (noise/empty)
  uint32_t raw = (uint32_t) lroundf(weightKg / WEIGHT_RESOLUTION_KG);
  if (raw > 0xFFFF) raw = 0xFFFF;                             // clamp to field range (~327 kg)

  uint8_t frame[3];
  frame[0] = 0x00;                                            // flags
  frame[1] = (uint8_t)(raw & 0xFF);                           // weight LSB
  frame[2] = (uint8_t)((raw >> 8) & 0xFF);                    // weight MSB

  pWeightChar->setValue(frame, sizeof(frame));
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

  BLEService *pService = pServer->createService(BLEUUID(WEIGHT_SCALE_SERVICE_UUID));

  // Weight Measurement (0x2A9D) — notifies the weight stream.
  pWeightChar = pService->createCharacteristic(
      BLEUUID(WEIGHT_MEASUREMENT_UUID),
      BLECharacteristic::PROPERTY_NOTIFY);
  pWeightChar->addDescriptor(new BLE2902());   // CCCD: lets clients subscribe to notifications

  // Weight Scale Feature (0x2A9E) — read-only capabilities descriptor.
  // uint32 little-endian; weight-resolution field (bits 3-6) = 7 -> 0.005 kg.
  BLECharacteristic *pFeatureChar = pService->createCharacteristic(
      BLEUUID(WEIGHT_FEATURE_UUID),
      BLECharacteristic::PROPERTY_READ);
  uint8_t feature[4] = { 0x38, 0x00, 0x00, 0x00 };  // 0x00000038 -> resolution 0.005 kg
  pFeatureChar->setValue(feature, sizeof(feature));

  pService->start();

  BLEAdvertising *pAdvertising = BLEDevice::getAdvertising();
  pAdvertising->addServiceUUID(BLEUUID(WEIGHT_SCALE_SERVICE_UUID));
  pAdvertising->setScanResponse(true);
  pAdvertising->setMinPreferred(0x06);  // preferred conn interval ~7.5ms (improves iOS connection)
  pAdvertising->setMaxPreferred(0x12);  // preferred conn interval ~22.5ms
  BLEDevice::startAdvertising();

  Serial.print("BLE advertising as \"");
  Serial.print(DEVICE_NAME);
  Serial.println("\" (Weight Scale Service). Waiting for a client...");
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
