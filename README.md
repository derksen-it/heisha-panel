# Heisha Panel

Use a touchscreen, computer or Android tablet to control your **Panasonic Aquarea**
heat pump through **HeishaMon**. Set the room and hot water temperatures, see
when the compressor is running and check power use on your local network.

[See the panel in action](https://heishapanel.net/)

## Get started

| What do you have? | What to do next |
| --- | --- |
| A new Waveshare board | [Download the latest release](https://github.com/derksen-it/heisha-panel/releases/latest) and [install a factory image over USB](doc/install.md#first-installation-over-usb) |
| The source code | [Build the firmware on Linux or macOS](doc/build.md) |
| A panel running Heisha Panel and a `.bin` file | [Check the file and update over Wi-Fi](doc/install.md) |
| A panel connected to Wi-Fi | [Browse heat pump graphs](doc/graphs.md) |
| A panel showing the setup wizard | [Connect Wi-Fi, HeishaMon and a room sensor](doc/setup.md) |
| A Mac or Linux computer | [Run the desktop app](doc/desktop.md) or [try it with simulated readings](doc/simulator.md) |
| An Android tablet | [Install the app and connect to your broker](doc/android.md) |

## Choose your board

Both boards have a 4-inch touchscreen, Wi-Fi and Bluetooth. For a standalone
setup, connect the panel and HeishaMon to your home network and place a
SwitchBot Meter Plus in the room. The panel can run the MQTT broker that
passes readings and commands between the devices.

| Board | Build profile | Screen | Firmware updates | Amazon (affiliate links) |
| --- | --- | --- | --- | --- |
| Waveshare ESP32-P4-WIFI6-Touch-LCD-4B (31416) | `p4` | 720 × 720 | USB and Wi-Fi | [Shop P4](https://link.amazon/B0f25p6a7) |
| Waveshare ESP32-S3-Touch-LCD-4B (32052) | `s3` | 480 × 480 | USB and Wi-Fi | [Shop S3](https://link.amazon/B0bBhgbmp) |

**Check the P4 before ordering.** Choose chip revision **1.x** with the
**ST7703** display controller. The P4 firmware runs at 360 MHz and does
not support revision 3.x or the JD9365DA display.

## Choose a room sensor

Automatic heating control needs a temperature reading from the room you want
to heat. Choose a sensor that fits your setup.

| Sensor | Wireless protocol | How the panel receives the temperature | Amazon (affiliate links) |
| --- | --- | --- | --- |
| SwitchBot Meter Plus | Bluetooth Low Energy (BLE) | [Connects directly over Bluetooth](doc/setup.md#use-a-switchbot-meter-plus) on the S3 and P4 without pairing or a hub. | [Shop SwitchBot](https://link.amazon/B07oia3e0) |
| SONOFF SNZB-02D | Zigbee | Use a Zigbee hub such as [Homey Pro (2026)](https://link.amazon/B0gAaNfcT) to [publish to MQTT](doc/setup.md#use-an-mqtt-room-sensor-or-target). | [Shop SONOFF](https://link.amazon/B07mCVgOZ) |

Purchases through the Amazon links above may earn the project maintainer a commission.

## Use your panel

- [Set the room target, use Powerful mode or set the hot water temperature](doc/controls.md)
- [Let the panel adjust the heating curve and stop or restart heating](doc/curve.md)
- [Check missing readings and connection problems](doc/setup.md#check-the-connection)
- [Connect several panels and look up MQTT topics](doc/mqtt.md)

## Maintain your installation

- [Download a screenshot from S3, P4 or an Android tablet](doc/screenshots.md)
- [Reset S3 settings or check the serial log](doc/s3.md)
- [Upload from a terminal or automate updates](doc/deployment.md)

## License and credits

This project is based on Waveshare's
[P4 LVGL example](https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-4B/tree/642bb78010b6a5782d3ee88fefcb08206391db9e/examples/esp-idf/lvgl-v9)
and [S3 LVGL example](https://github.com/waveshareteam/ESP32-S3-Touch-LCD-4B/tree/main/examples/esp-idf/02_lvgl_demo_v9).
The firmware uses Waveshare's official board support packages for
[P4 3.0.2](https://components.espressif.com/components/waveshare/esp32_p4_wifi6_touch_lcd_4b/versions/3.0.2)
and [S3 2.0.0](https://components.espressif.com/components/waveshare/esp32_s3_touch_lcd_4b/versions/2.0.0).

See [LICENSE](LICENSE) for the Apache-2.0 license. Third-party components retain
their own licenses.

For QR pairing and encrypted remote readings on the Flutter app, see
[Encrypted remote access](doc/relay.md).
