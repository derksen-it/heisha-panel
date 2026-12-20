# Install or update panel firmware

[Heisha Panel](../README.md) · [First setup](setup.md)

| Your panel | Installation method |
| --- | --- |
| New board or a board running different software | [Install the factory image over USB](#first-installation-over-usb). |
| Heisha Panel is running and connected to Wi-Fi | Use a browser and the matching application file below. |
| Heisha Panel is showing the setup wizard | [Finish setup](setup.md). You can skip the upload. |

## Choose the right file

Check the [model and display controller](../README.md#choose-your-board).
Open the [latest release](https://github.com/derksen-it/heisha-panel/releases/latest)
and download one file from **Assets**.

| Board | First installation over USB | Update over Wi-Fi |
| --- | --- | --- |
| Waveshare ESP32-P4-WIFI6-Touch-LCD-4B | `heisha_panel_p4_factory.bin` | `heisha_panel_p4.bin` |
| Waveshare ESP32-S3-Touch-LCD-4B | `heisha_panel_s3_factory.bin` | `heisha_panel_s3.bin` |

If you [build from source](build.md), both files are in `build/p4/` or
`build/s3/`. The release also includes `SHA256SUMS` to verify downloads.

## First installation over USB

The factory file includes the bootloader, partition table, initial OTA data
and application. **Writing it replaces the previous firmware and clears
saved panel settings.** For an existing installation, use the Wi-Fi update
below to keep your settings.

1. Install [esptool](https://docs.espressif.com/projects/esptool/en/latest/installation.html)
   version 5 or later. Open a terminal in your download folder.
2. Connect the board with a USB data cable. Close any serial monitor.
   Run `python -m serial.tools.list_ports` in the esptool environment and
   identify the port that appears when you connect the board.
3. Replace `YOUR_PORT` with that port. Run only the command for your board.
   Write the complete factory image at address `0x0` on either board.

| Board | Command |
| --- | --- |
| P4 | `esptool --chip esp32p4 --port YOUR_PORT write-flash 0x0 heisha_panel_p4_factory.bin` |
| S3 | `esptool --chip esp32s3 --port YOUR_PORT write-flash 0x0 heisha_panel_s3_factory.bin` |

Wait for verification and restart, then [complete the setup wizard](setup.md).
For Wi-Fi updates, always choose the smaller application file without
`_factory` in its name.

## Update over Wi-Fi

**P4 only:** If the Update page asks for `heisha_panel.bin`, install the new
P4 firmware [over USB](#first-installation-over-usb) once. The factory file
clears saved settings. After setup, the page will ask for
`heisha_panel_p4.bin` and you can use Wi-Fi for subsequent updates.

**Use a trusted local network.** Anyone who can reach the update page can
upload firmware without a password. Keep the panel powered throughout.

1. Open **Settings → Wi-Fi** and note the panel's IP address. You can also
   find it in your router's device list or the `Update page` line in the USB log.
2. On the same network, open the panel's address in a browser and select **Update**
   in the top bar, or open `/update` directly. Write down the active slot, `ota_0` or `ota_1`.
3. Wait for **Ready to update.** Select the application file and click
   **Install update**. The panel checks the file and restarts.
4. Reopen the page. Wait for **Ready to update** and confirm the other slot
   is active. Two builds can show the same version number.
5. [Check both connections](setup.md#check-the-connection) and confirm the
   heating and tank states on the home screen.

## If the update stops

Check the page again before retrying. If the slot changed and the page is
ready, the update succeeded. If the original slot is active, the transfer may
have failed or the panel may have returned to its last working firmware.
Check the filename, network connection and power supply. If the panel can
no longer start, use the [USB guide](build.md#install-on-your-board-over-usb).

For scripted uploads, see [Update from a terminal](deployment.md).
