# esp32-hx711-ble

BLE weight-sensor firmware for the [Mizu](../README.md) hydration tracker.

An ESP32 reads weight from a load cell via an HX711 24-bit ADC and broadcasts it
over Bluetooth Low Energy as a notifying GATT characteristic. The Mizu Android
app subscribes to it and turns the stream of weights into hydration tracking.

## Hardware

| Part | Notes |
|------|-------|
| ESP32 dev board | Any ESP32 with BLE (the default Arduino `esp32:esp32:esp32` target) |
| HX711 module | 24-bit ADC amplifier for the load cell |
| Load cell | Strain-gauge cell sized for your expected weight range |

### Wiring

| HX711 pin | ESP32 pin |
|-----------|-----------|
| `DOUT` (DT) | GPIO 5 |
| `PD_SCK` (SCK) | GPIO 4 |
| `VCC` | 3V3 |
| `GND` | GND |

The load cell's four wires connect to the HX711's `E+ / E- / A+ / A-` pads (color
mapping varies by cell — check your datasheet). Pins are configurable at the top
of `esp32-hx711-ble.ino`.

## BLE interface

The firmware implements the standard **Bluetooth SIG Weight Scale Service**, so
the Mizu app and any generic BLE weight-scale client can read it:

| | UUID | Properties | Payload |
|---|------|-----------|---------|
| **Weight Scale** (service) | `0x181D` | — | — |
| **Weight Measurement** | `0x2A9D` | `NOTIFY` | 3 bytes: flags (`0x00`, SI) + weight `uint16` little-endian @ 0.005 kg |
| **Weight Scale Feature** | `0x2A9E` | `READ` | `uint32` little-endian; weight-resolution field = 0.005 kg |

Clients **subscribe** to the Weight Measurement characteristic, which notifies once
per second (1 Hz) — a standard, low-power cadence for a sensor. The device
advertises as **`Mizu Hydration Scale`** and re-advertises automatically after a
client disconnects.

Decoding the 3-byte payload (Kotlin) — this is exactly what the app's
`HydrationRepository` does:

```kotlin
val raw = ((bytes[2].toInt() and 0xFF) shl 8) or (bytes[1].toInt() and 0xFF)
val weightKg = raw * 0.005
```

## Build & flash

This sketch uses [arduino-cli](https://arduino.github.io/arduino-cli/) with the
profile defined in `sketch.yaml`.

```bash
# from the esp32-hx711-ble/ directory
arduino-cli compile --profile esp32
arduino-cli upload  --profile esp32
arduino-cli monitor --profile esp32   # 115200 baud — watch readings + BLE status
```

Dependencies (resolved automatically from `sketch.yaml`):

- `esp32:esp32` platform `3.3.8`
- `HX711 Arduino Library` `0.7.5`

The BLE stack is the `BLEDevice` library bundled with the ESP32 core, so no extra
library install is needed.

> If the binary doesn't fit, select a partition scheme with more app space
> (e.g. *Huge APP*) — BLE pulls in a sizable stack.

## Calibration

Out of the box `CALIBRATION_FACTOR` in `esp32-hx711-ble.ino` is a placeholder, so
reported weights will be wrong until you calibrate (one-time, per load cell):

1. Set `CALIBRATION_FACTOR = 1.0`, flash, and leave the scale empty.
2. Place a known mass (e.g. a 1.000 kg weight) on the cell.
3. Read the `counts/kg ->` value printed over Serial.
4. Set `CALIBRATION_FACTOR` to that value and reflash.

The scale auto-tares (zeroes) on every boot, so power it up unloaded.

## Status

Production-ready firmware: standards-compliant SIG Weight Scale Service, 1 Hz
notifications, noise filtering via multi-sample averaging, auto-tare, and
connection-aware re-advertising. Battery/Device-Information services and persisted
calibration are possible future additions.
