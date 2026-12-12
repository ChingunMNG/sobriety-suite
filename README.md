# Sobriety Suite

A portable impairment-screening prototype built on an Arduino UNO R4 WiFi. It runs three short tests (breathalyser, reaction time, heart rate), shows them on an OLED menu with audio cues, combines them into a single **ALL CLEAR / CAUTION / DO NOT DRIVE** verdict, and serves the results live to a phone over its own WiFi network. It is intended as a first-line screen before further medical assistance is needed (student events, bars, concerts, festivals).

> **Not a medical device.** This is a university prototype. It makes no claim to medical accuracy or certification.

University team project (Trinity College Dublin). Rev 2 firmware is in `rev2/`; the earlier Rev 1 firmware is archived in `rev1/`.

## What it does

| Test | Sensor | Method | Result |
|---|---|---|---|
| Breathalyser | MQ-3 gas sensor | 10-minute warm-up, blow for ~2 s, 30 s settling, 10 averaged ADC readings converted to BAC % | PASS < 0.02%, WARN 0.02-0.05%, FAIL > 0.05% |
| Reaction time | Push button + OLED | Random 1-3 s delay, then GO prompt; 3 s timeout | PASS if within 500 ms |
| Heart rate | MAX30102 (DFRobot SEN0344) | 30 s average of readings in the 30-250 BPM range | PASS if average is 130 BPM or below |

Verdict: all three pass = ALL CLEAR, one fails = CAUTION, two or more fail = DO NOT DRIVE.

**Web interface:** the board runs as a WiFi access point (SSID `SobrietySuite`, `192.168.4.1`). A page served from flash polls a `/data` JSON endpoint every 3 s, so results appear as each test finishes. No internet connection is needed.

**Audio:** square-wave melodies through an LM386 amplifier with an adjustable volume.

**Power:** two supplies, a USB power bank for the Arduino and a separate 9 V battery for the speaker amplifier, to remove speaker hum and noise on the ground rail.

**Enclosure:** CAD-designed, 3D-printed case sized to the components, with a breathalyser mouthpiece adaptor and a heart-rate sensor mount.

## My contribution

- WiFi web interface (circuit and software)
- MQ-3 calibration
- System block diagram
- Wiring of the speaker and battery

## Repository layout

```
rev2/sobriety_suite_rev2/   Rev 2 firmware (UNO R4 WiFi, 3 tests)  <- current
rev1/sobriety_suite_rev1/   Rev 1 firmware (Nano 33 IoT, 4 tests incl. IMU balance) <- archive
docs/                       Datasheet and user manual (Rev 2)
```

## Building

Arduino IDE, then install via Library Manager: `Adafruit SSD1306`, `Adafruit GFX`, `DFRobot_BloodOxygen_S`. `WiFiS3` ships with the UNO R4 core. Rev 1 additionally needs `WiFiNINA` and `Arduino_LSM6DS3`.

Before uploading, set your own access-point password in `apPass` (the published value is a placeholder). The OLED shows it on the "Show IP" screen.

Pin map: MQ-3 on A0, OLED (SPI) MOSI 11 / CLK 13 / DC 6 / CS 7 / RST 8, buttons D3 / D4 / D15, speaker D2, MAX30102 on I2C.

## Rev 1 to Rev 2

- Arduino Nano 33 IoT to UNO R4 WiFi (its 5 V pin powers the MQ-3 directly, so the noisy buck converter was removed).
- Dual-supply power design; speaker hum removed.
- IMU balance test dropped (the new board has no IMU, and the test was the least reliable).
- Per the datasheet, MQ-3 stabilisation improved from 30-45 minutes to about 10.

## Calibration and sensor characterisation

The MQ-3 warm-up measurement and the Rev 1 calibration curves are in the datasheet (`docs/`, section "Characteristics and Sensor Behavior").

## Known limitations

- **Calibration:** the BAC conversion is a cubic fit made during Rev 1 testing. Rev 2 firmware reuses the same curve; the Rev 2 datasheet says Rev 2-specific calibration curves had not yet been released.
- The reaction test includes a 30 ms software debounce, so it is a relative indicator, not a precise measurement.
- Heart-rate readings depend heavily on finger placement and ambient light.
- The MQ-3 also responds to other volatile compounds such as hand sanitiser.
