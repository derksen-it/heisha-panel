# Read the panel screen over HTTP

S3, P4 and the native Android tablet app expose `GET /api/screenshot` on the
local network. The response is a lossless, top-down RGB565 BMP of the current
LVGL screen, including open settings and dialogs. It does not change settings
or send pump commands. Images are generated on demand and are not saved on
the panel or cached by the API.

## S3 and P4

Replace `<panel-ip>` with the panel's address. Use the same HTTP port as
graphs and firmware updates.

```sh
curl --fail --show-error "http://<panel-ip>/api/screenshot" -o screenshot.bmp
```

S3 images are 480 × 480 pixels (460,866 bytes). P4 images are 720 × 720
(1,036,866 bytes). The temporary image uses PSRAM. Only capture holds the LVGL
lock; downloading uses the independent image after releasing the lock.
A busy display or failed allocation returns HTTP 503; retry the request later.
The firmware HTTP server must be enabled in the build.

## Android tablet

While the native tablet app's foreground service is running, use port 8080:

```sh
curl --fail --show-error http://TABLET_IP:8080/api/screenshot -o tablet.bmp
```

The image is the 720 × 720 panel content, without Android system bars or the
black margins around the panel. Capture runs on the Android UI thread; socket
handling and downloading use a separate worker. The listener stops with the
service. An unavailable display or a two-second capture timeout returns 503.
Headers and request lifetimes are bounded; unsupported paths return 404 and
methods other than GET return 405. No application update is installed by
requesting an image.

These are local HTTP endpoints without authentication, like the existing
firmware web interface. Screenshots include whatever is visible, including a
pairing QR code when one is open. Keep access within your trusted local network.

## Development checks

After building the desktop LVGL dependency:

```sh
python3 tests/test_screenshot.py
python3 tests/test_screenshot_tablet.py
```

The first test renders real LVGL images and verifies BMP colors, orientation,
row padding, interrupted writes and repeated cleanup. The second runs the
production tablet HTTP handler with host UI-thread stubs and tests success and
error responses. Neither contacts a panel or heat pump.
