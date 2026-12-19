# Use Heisha Panel on Linux or macOS

[Heisha Panel](../README.md) · [Try simulated readings](simulator.md) · [Connect a heat pump](setup.md#heishamon-and-mqtt)

Use your mouse to tap the controls. The app uses your computer's network
connection and can run its own MQTT broker on port **1884**. You can try
the interface without a board, ESP-IDF or heat pump.

## Build the app

Install the tools for your system. The first build also downloads dependencies.

| System | Command |
| --- | --- |
| macOS with Apple's command-line tools and Homebrew | `brew install cmake sdl2` |
| Ubuntu or Debian | `sudo apt install build-essential cmake git libsdl2-dev libcurl4-openssl-dev` |
| Rocky Linux 9 with EPEL | `sudo dnf install gcc gcc-c++ cmake git SDL2-devel libcurl-devel` |

If you need the source, run these commands first.

```bash
git clone https://github.com/derksen-it/heisha-panel.git
cd heisha-panel
```

From the project directory, run `./build.sh desktop`.

## Open the panel

**On a live broker the desktop app can take over heating control.**
To explore the controls separately, follow the [simulator guide](simulator.md)
before opening the app.

Run this command in a graphical session for a 720 × 720 window.

```bash
./build/desktop/heisha_panel_desktop --p4
```

Use `--s3` for 480 × 480. Open **Settings** to
[connect HeishaMon and MQTT](setup.md#heishamon-and-mqtt). The app
[remembers your settings](mqtt.md#local-storage) between sessions.
Closing the window also stops the built-in broker if you use it.

## Leave control to other panels

Use `--no-master` to let a running panel keep control when you open the
desktop app. Other panels can keep running.

```bash
./build/desktop/heisha_panel_desktop --no-master
```

The desktop app waits for seven seconds after connecting to MQTT. It can
become [CV master](mqtt.md#multiple-panels) only if it sees no other panel
on the same broker and HeishaMon prefix. It gives up control as soon as
another panel announces itself. If all other panels disappear, the desktop
can take over again seven seconds after the last live announcement.

Leave at least one panel in normal mode. If two desktops both use
`--no-master` and see each other, neither takes control. Shared settings
and manual commands such as `--offset` still work on a follower.
The option applies only to this launch and works with `--p4` or `--s3`.

## Automatic step intervals

To change how often [Auto](curve.md) may adjust the heating curve,
start the app with one or both options. Use whole minutes from 1 to 1440.

| Option | Default | Effect |
| --- | --- | --- |
| `--offset-up-minutes` | 30 | Minimum wait for a +1 K step |
| `--offset-down-minutes` | 15 | Minimum wait for a −1 K step |

For example, allow increases every 20 minutes and decreases every 8 minutes.

```bash
./build/desktop/heisha_panel_desktop --offset-up-minutes 20 --offset-down-minutes 8
```

These settings apply to **all panels on the same broker and prefix**.
They have no on-screen controls. An explicit option overrides the saved
broker value even on a follower. Each panel saves the change. Omit an
option to keep its current setting.

## Set the offset once

**This sends a request to your heat pump.** The example sets the absolute
zone 1 curve shift to −5 K. Choose a whole number from −5 to +5.

```bash
./build/desktop/heisha_panel_desktop --offset -5
```

Watch the terminal for the result. The app waits up to 30 seconds for MQTT
and feedback showing weather-compensated water control. If the shift already
matches, it skips the request. Otherwise it sends one command and checks for
fresh confirmation. Closing the window leaves the shift in place. If Auto
is on, it can adjust the shift again.

## Preview without opening a window

To save a screenshot, use a temporary settings file and a separate prefix.
The app starts its broker, writes `output.bmp` and exits.

```bash
HEISHA_SETTINGS_FILE="$(mktemp -d)/settings.conf" \
  SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software \
  ./build/desktop/heisha_panel_desktop --prefix test_heat_pump --screenshot output.bmp
```
