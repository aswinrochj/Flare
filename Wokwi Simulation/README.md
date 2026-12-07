# Fail-Safe Gas and Fire Safety Node: Wokwi Simulation

**Team NEXUS | Team ID: M2026-133 | VConnecTech Engineering Marathon 2026 | Track: Embedded Software**

A simulation of one sensor node from our project *Fail-Safe Real-Time Gas and Fire Safety Network: An RTOS-Based Embedded System with Self-Diagnostics and Fault Recovery*. It runs on an ESP32 in [Wokwi](https://wokwi.com) and prints live ADC values to the serial monitor. When you change a sensor input during the simulation, the output changes immediately.

> **Status:** simulation of the node's decision and recovery logic only. Real sensors, calibration, LoRa/ESP-NOW, a real gateway and the dashboard are planned, not included.

## Idea

A safety alarm is dangerous if it fails silently. This node alarms locally, checks whether its own readings can be trusted, recovers from a frozen task, and treats silence as unsafe.

## Files

| File | Purpose |
|---|---|
| `sketch.ino` | ESP32 firmware (Arduino framework + FreeRTOS) |
| `diagram.json` | Wokwi circuit |
| `libraries.txt` | Libraries for Wokwi (DHT sensor library, Adafruit Unified Sensor) |

## Run it

1. Go to [wokwi.com](https://wokwi.com) and create a new **ESP32** (Arduino) project.
2. Replace `sketch.ino` with the file in this repo.
3. Replace the contents of the `diagram.json` tab with the file in this repo.
4. Add `libraries.txt` (or install the two libraries from Library Manager).
5. Press **Play**. The serial monitor opens under the circuit.

## Circuit (pins from the project report, Table II)

| Signal | ESP32 pin | Simulation part |
|---|---|---|
| Gas sensor output | GPIO32 (ADC1) | Slide potentiometer |
| Flame sensor output | GPIO33 (ADC1) | Slide potentiometer |
| DHT22 data | GPIO4 | DHT22 + 10 kΩ pull-up |
| Buzzer | GPIO13 | Buzzer |
| Red / green / yellow LED | GPIO14 / 16 / 17 | LEDs + 220 Ω each |

## Live use

Move a slider or click the DHT22 while the simulation is running. A line prints every 0.5 s, and immediately when the state changes:

```
t=  12.5s | GAS 2048 (1.65 V) | FLAME    0 (0.00 V) | T  24.0 C  RH 40.0 % | DANGER  | R=ON  buzzer=ON [GAS LEAK]
```

The 12-bit ADC gives 0 to 4095 for about 0 to 3.3 V. Each value is the average of 16 readings. Gas and flame are sampled every 100 ms and the DHT22 every 2 s.

## Decision rules

| State | Condition | Output |
|---|---|---|
| NORMAL | No hazard, no fault | Green |
| WARNING | Gas ADC ≥ 1200 | Yellow |
| DANGER | Gas ADC ≥ 1800 for 3 samples | Red + buzzer |
| DANGER | Flame ADC ≥ 1800 for 2 samples | Red + buzzer |
| DANGER | Gas ADC ≥ 4013 (98 % of full scale, fails toward alarm) | Red + buzzer |
| DANGER | Temperature ≥ 50 °C, or rise ≥ 8 °C within 60 s | Red + buzzer |
| FAULT | Gas ADC < 62 (about 0.05 V, open wire) for 3 samples | Yellow blinks |
| FAULT | DHT22 read error | Yellow blinks |

Priority: DANGER, then FAULT, then WARNING, then NORMAL. A level must fall 100 counts below its limit to clear (hysteresis), and brief spikes are ignored until confirmed.

## Serial commands

Type a letter in the serial monitor and press Enter.

| Key | Action |
|---|---|
| `l` | Latch mode on/off. When on, DANGER stays after the hazard clears |
| `a` | Operator acknowledge. Clears a latched alarm only after 10 s with no hazard |
| `h` | Test command: hang the sensor task. The watchdog resets the board, and the boot line shows the reason and reset count |
| `m` | Test command: mute/restore the heartbeat. About 9 s of silence reports the node OFFLINE (UNSAFE) |

`h` and `m` inject faults on purpose to demonstrate recovery.

## Self-diagnostics

- **Watchdog:** 3 s task watchdog. The health task feeds it only if both the sensor and alarm tasks have reported alive. Latch mode, a latched alarm and the reset count survive the reset.
- **Heartbeat:** a status line every 3 s. `GATEWAY-SIM` flags the node OFFLINE after 9.15 s of silence.

## FreeRTOS tasks

| Task | Priority | Core | Job |
|---|---|---|---|
| Sensor | 5 | 1 | Sample, filter, classify |
| Alarm | 5 | 1 | LEDs and buzzer |
| Health | 4 | 0 | Alive check, watchdog feeding |
| Heartbeat | 3 | 0 | Status line every 3 s |
| Gateway stand-in | 2 | 0 | Detects heartbeat silence |
| Logger | 1 | 0 | Serial output and commands |

## Differences from the project report

- Sliders replace the MQ-2 and flame outputs, and the 12 kΩ/10 kΩ gas divider is not modelled.
- Thresholds are raw ADC counts for simulation (1800 from firmware v0.1; 1200 for warning is a placeholder), not calibrated % LEL.
- The buzzer is driven directly from GPIO13, without the 2N2222 and 1 kΩ base resistor.
- `GATEWAY-SIM` runs on the same ESP32. It is not a real gateway and would not survive real node power loss.
- Not included: stuck-sensor check, battery monitoring, LoRa, ESP-NOW, real gateway, dashboard, SMS.
- The report's earlier runs used LabWired; this version targets Wokwi.

## Testing so far

- The firmware compiles for ESP32.
- The decision logic passed host-side unit tests.
- The watchdog, reboot report and heartbeat steps were checked in an ESP32 emulator (QEMU) with fixed sensor values.
- Not yet verified: a full run inside Wokwi. Please check the `h` and `m` commands there.

## Roadmap

Real MQ-2 and flame sensors with divider and calibration, LoRa with ESP-NOW fallback, a separate gateway ESP32, MQTT/SQLite/Flask dashboard, SMS alerts, battery monitoring, stuck-sensor detection, bench tests.

## Team

Dharshini R (Team Lead, Firmware), Dheekshitha R (Hardware), Aswin Roch J (Communication), Anto Prisin D (Dashboard). St. Joseph's College of Engineering, Chennai.
