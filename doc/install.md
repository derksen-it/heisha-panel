# Install or update panel firmware

[Heisha Panel](../README.md) · [First setup](setup.md)

| Your panel | Installation method |
| --- | --- |
| New board or a board running different software | [Build and flash over USB](build.md). This installs everything the board needs to start Heisha Panel. |
| Heisha Panel is running and connected to Wi-Fi | Use a browser and the matching application file below. |
| Heisha Panel is showing the setup wizard | [Finish setup](setup.md). You can skip the upload. |

## Choose the right file

Check the [model and display controller](../README.md#choose-your-board).
On the update page, compare the expected filename with the file you have.

| Board | Application file |
| --- | --- |
| Waveshare ESP32-P4-WIFI6-Touch-LCD-4B | `heisha_panel.bin` |
| Waveshare ESP32-S3-Touch-LCD-4B | `heisha_panel_s3.bin` |

If you built the firmware yourself, look in `build/p4/` or `build/s3/`.
Only upload the application. Keep the bootloader and partition table for
[USB installation](build.md#install-on-your-board-over-usb).

## Update over Wi-Fi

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
