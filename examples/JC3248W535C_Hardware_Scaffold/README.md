# JC3248W535C Arduino hardware scaffold

This Arduino sketch brings up the verified onboard interfaces of the SpotPear/Guition JC3248W535C:

- LVGL touchscreen Wi-Fi setup: scan nearby networks, choose an SSID, enter its password, and connect.
- Wi-Fi credentials saved to ESP32 NVS after a successful connection and reused after reboot.
- User-started, time-limited secure BLE pairing with a displayed passkey and bonded access to a read-only Device Information service.
- ESP32-S3 Wi-Fi station connection and a read-only local status page.
- AXS15231B QSPI display and capacitive-touch controller.
- TF card over a one-bit SD_MMC bus; use serial command `s` to list the card root.
- I2S amplifier output; serial command `t` starts/stops a quiet 440 Hz test tone.
- Battery-voltage ADC readout from the onboard resistor divider.

The board has a speaker connector and amplifier, not an installed speaker. Connect a speaker only after checking the board documentation for its electrical rating. This scaffold does not decode or play MP3/MJPEG/JPEG files; it initializes the card and tests raw I2S output. No microphone, RTC, or weather sensor was identified on the board. The clock service is NTP-only and starts when Wi-Fi connects.

## Install and configure

1. Install Arduino IDE 1.8.19 or later and Espressif's **esp32** Arduino core 3.0.2 or newer.
2. Install **GFX Library for Arduino 1.7.0**, **LVGL 9.3.0**, and **NimBLE-Arduino 2.6.1** from Arduino Library Manager.
3. Open `JC3248W535C_Hardware_Scaffold.ino` in Arduino IDE.
4. Select **ESP32S3 Dev Module**. Set **Flash Size** to `16MB`, **Partition Scheme** to `16M Flash (3MB APP/9.9MB FATFS)`, **PSRAM** to `OPI PSRAM`, and enable **USB CDC On Boot**.
5. Connect USB-C and upload. Use the native USB serial port at 115200 baud. If upload mode does not start, hold BOOT, tap RESET, then release BOOT.
6. On the touchscreen, tap **Scan Wi-Fi**, choose a visible network, enter its password, then tap **Connect**. A successful connection saves the credentials in ESP32 NVS for later boots. The password is masked, with LVGL's default brief reveal of the newest character; it is not written to serial logs or shown elsewhere in the UI. NVS contents are not encrypted at rest unless ESP32 flash/NVS encryption is enabled.
7. For BLE, tap **Pair Bluetooth**. A six-digit, per-window passkey is shown for two minutes; enter it on a nearby BLE client when prompted. Pairing is bonded and requires authenticated encryption; NimBLE stores bond records in ESP32 NVS for reconnection after reboot. Use a GATT client to read the standard Device Information Service (`0x180A`); its Manufacturer Name (`0x2A29`), Model Number (`0x2A24`), and Firmware Revision (`0x2A26`) characteristics are read-only and protected by pairing. No Wi-Fi credentials, file transfer, or remote-control commands are exposed over BLE.
8. The local HTTP status server has no authentication; use it only on a trusted local network.
9. If using the speaker output, connect a suitable external speaker to the board's speaker connector. Start/stop the test tone with `t`; use a low volume or disconnect the speaker before first testing.

Serial commands:

| Key | Action |
|---|---|
| `?` | Show commands |
| `s` | List the mounted TF card's root directory |
| `t` | Toggle I2S speaker test tone |

Expected TF card paths for the manufacturer's media firmware are `/pic`, `/mjpeg`, and `/music`. This sketch does not assume or modify their contents.

## Confirmed wiring used by this sketch

The pin numbers below are transcribed from the manufacturer's JC3248W535 V1.0 I/O schematic. The touch controller is polled, so its interrupt pin is intentionally unused.

| Function | GPIO or setting |
|---|---|
| Display QSPI CS / SCK / D0-D3 | 45 / 47 / 21, 48, 40, 39 |
| Display backlight | 1, active high |
| Touch I2C SDA / SCL | 4 / 8 |
| Touch controller address | `0x3B` |
| TF SD_MMC CLK / CMD / D0 | 12 / 11 / 13 |
| I2S amplifier BCLK / LRCLK / data out | 42 / 2 / 41 |
| Battery ADC input | GPIO5, through a 33 kΩ / 100 kΩ divider |

The battery voltage is an approximate ADC reading derived from the schematic's divider ratio; verify/calibrate against a meter before using it for battery protection or charging decisions. Battery charging is handled by the board hardware and is not controlled by this sketch.

## Build from Arduino CLI

After installing the ESP32 core and GFX Library for Arduino, compile from the repository root with:

```sh
arduino-cli compile --fqbn "esp32:esp32:esp32s3:FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,PSRAM=opi,USBMode=hwcdc,CDCOnBoot=cdc" examples/JC3248W535C_Hardware_Scaffold
```

`build_opt.h` selects LVGL's default configuration for the ESP32 Arduino build. The landscape interface uses a full-screen framebuffer in PSRAM because this panel's QSPI path does not support independent partial-row updates. The board-specific source links and notes are in [`docs/ESP32-S3-3.5-LCD-REFERENCE.md`](../../docs/ESP32-S3-3.5-LCD-REFERENCE.md).

This sketch compiled locally with Arduino CLI 1.6.1, ESP32 Arduino core 3.3.12, GFX Library for Arduino 1.7.0, LVGL 9.3.0, and NimBLE-Arduino 2.6.1. On the tested board, the display, touch, Wi-Fi scan, network selection, and password-screen navigation worked. A FAT-formatted TF card mounted and its root directory was listed successfully, although an earlier initialization failure remains unexplained. Wi-Fi connection and persistence, BLE pairing, TF file reads and writes, and the remaining peripherals require further hardware verification.

## References

- [Spotpear board tutorial and resources](https://spotpear.com/wiki/ESP32-S3-3.5-inch-LCD-Captive-TouchScreen-Display-480x320-Tablet-MP3-Video-Weather-Clock.html)
- [Arduino_GFX library](https://github.com/moononournation/Arduino_GFX)
- [LVGL](https://github.com/lvgl/lvgl)
- [NimBLE-Arduino](https://github.com/h2zero/NimBLE-Arduino)
- [JC3248W535 driver reference (MIT), used for touch packet framing](https://github.com/me-processware/JC3248W535-Driver)
- [Espressif AXS15231B driver, archived in this repository under Apache-2.0](../../docs/esp_lcd_axs15231b/)

The exact touch interrupt/reset behavior and battery ADC calibration can vary between revisions. The sketch polls touch and reports ADC voltage as approximate, so it does not depend on either uncertain detail.
