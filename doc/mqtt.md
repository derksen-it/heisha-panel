# Connect panels and read MQTT data

[Heisha Panel](../README.md) · [First setup](setup.md#heishamon-and-mqtt) · [Shared settings](#shared-settings) · [Troubleshooting](#check-missing-readings)

Use **one broker and one HeishaMon topic prefix** for all panels controlling
the same pump. The examples use `panasonic_heat_pump`. Keep MQTT on a trusted
network. The panel uses plain TCP without a password or encryption.

## Internal MQTT broker

Choose **Settings → MQTT → Internal broker** on the device that will
stay on. Enter its LAN address in HeishaMon and on your other panels.

| Device hosting the broker | Port | What to check |
| --- | --- | --- |
| S3 or P4 | `1883` | Finish setup and reserve the panel's IP address on your router. |
| Desktop | `1884` | Allow incoming TCP connections on this port and keep the app open. |

Leave the username and password empty. To check for readings with the
Mosquitto command-line tools, replace `PANEL_IP` with the broker's address
and adjust the port and prefix if necessary.

```bash
mosquitto_sub -h PANEL_IP -p 1883 -t 'panasonic_heat_pump/#' -v
```

Look for messages under `panasonic_heat_pump/main/`. If the broker could
not start, check whether another program uses its port, then restart the
app or panel. Stopping the internal broker clears its retained messages.
Each panel keeps its own saved settings.

## External MQTT broker

Choose **Settings → MQTT → External broker**. On Android, open **MQTT**
and enter the address directly. Use a hostname or IP with an optional port,
such as `192.168.1.40:1884`. The default port is `1883`. Press Enter,
the checkmark or **Back** to save. Leave out credentials and URL paths.

Switching to an external broker stops the built-in broker immediately.
Point HeishaMon and all other clients at the new broker too.

## Multiple panels

By default, the newest panel to join becomes **CV master**. Look for orange details
and settings icons. Only the master can switch space heating and apply
automatic curve corrections. Followers have white icons and can still
change shared settings.

- A desktop started with [`--no-master`](desktop.md#leave-control-to-other-panels)
  can take control only when it is the sole panel. It yields to any other
  panel and waits seven seconds after the last live announcement.
- The number on **Settings** counts online panels including yours, up to 16.
  It appears from two panels onwards. A disconnected panel drops out after
  about seven seconds.
- If the master disappears and the broker stays online, a regular follower takes
  over after about 12–15 seconds. A routine reconnect leaves a healthy
  master in control.
- To monitor ownership, subscribe to `heisha_panel/<prefix>/cv_master`.
  The master announces itself every two seconds. CV switching requires
  a working broker connection.

## Current room temperature

For a dashboard, subscribe to `heisha_panel/panasonic_heat_pump/room_temperature`.
The master publishes the selected temperature in °C, such as `20.4`, when
it changes and on takeover. This works even with Auto or Bluetooth **Share**
off. The broker retains the reading. The master clears it when it expires,
becomes invalid or you select **None**. If the master is offline, a retained
reading may be old.

To supply a temperature or target to the panel, use the
[room sensor settings](setup.md#use-an-mqtt-room-sensor-or-target).

| Topic example | Purpose |
| --- | --- |
| `sensors/living_room/temperature` | Publish the measured temperature as a decimal in °C. |
| `sensors/living_room/target_temperature` | Publish the desired temperature. Panel edits also update the selected topic. |
| `sensors/switchbot_AABBCCDDEEFF/temperature` | Read an individual shared meter. Replace the example with its 12 uppercase MAC digits. |

For a SwitchBot meter, the panel prefers a direct reading for ten seconds.
After that it can use a newer live MQTT reading. Readings expire after
60 seconds. A retained meter reading can appear on screen while the
panel waits for a live reading for heating control.

## Shared settings

Use `heisha_panel/<prefix>/` before each suffix below. For example, the
default topic for the upward interval is `heisha_panel/panasonic_heat_pump/cv_up_minutes`.
Change [step intervals from the desktop app](desktop.md#automatic-step-intervals).

| Topic suffix | Value |
|---|---|
| `heishamon` | HTTP hostname or IP address, optional port, or `None` |
| `room_sensor` | Room temperature topic or `None` |
| `target_topic` | External room target topic or `None` |
| `room_target` | Panel room target in °C, e.g. `20.5` |
| `schedule` | [Weekly room schedule](controls.md#weekly-room-schedule), sent as a single retained message |
| `cv_up_minutes` | Minimum wait before an automatic +1 K step, 1–1440 whole minutes, default `30`. |
| `cv_down_minutes` | Minimum wait before an automatic −1 K step, 1–1440 whole minutes, default `15`. |
| `powerful_start_on` | Automatic Powerful start, 1 for On or 0 for Off |
| `powerful_stop_on` | Automatic Powerful stop, 1 for On or 0 for Off |
| `curve_auto` | Automatic curve shift and CV switching, 1 for On or 0 for Off |
| `powerful_delta` | Powerful start threshold in °C, e.g. `1.0` |
| `powerful_stop` | Powerful stop threshold in °C, default `0.2` |
| `tank_target` | Tank goal in whole °C |
| `tank_schedule` | [Weekly tank schedule](controls.md#weekly-tank-schedule), sent as a separate retained message |
| `prevent_tank_heating` | `1` for On or `0` for Off |

Changing a setting on any panel updates the others. At startup a valid
retained value takes precedence. If it is missing, empty or invalid, the
panel uses its local copy. After two seconds the master fills gaps on the
broker. Use `None` to clear a selection or the HTTP address.

The schedule starts with `0` (off) or `1` (on). Seven groups follow, Monday
through Sunday, each starting with `|`. Each entry has eleven characters `HHMMtttgPQH`.
The first four digits give the time and the next three give the target in
tenths of a degree Celsius. Use `000` to leave the target alone. The eighth character is `-` for an independent
entry or a shared letter (`A`–`Z`, `a`, `b`) for linked entries. Each letter
must appear on at least two days with the same time, target and options.
For example, `1|0700195A000|0700195A000|||||` links Monday and Tuesday at 07:00
and 19.5 °C. Letters are local to each schedule.

Each of the final three digits is zero for an unchecked setting.
For CV, `P` uses 1 for Off and 2–4 for 30, 60 or 90 minutes of Powerful.
`Q` uses 1 for Off and 2–4 for Quiet levels 1–3. Only one of `P` and `Q`
may exceed 1. `H` uses 1 for Comfort and 2 for Efficiency.
For TANK, keep `P` and `Q` at zero. Use `H` = 2 to request Force DHW or
0 to leave it unchanged. No other value is valid.
Each entry must set at least one value. For example, `1|0700000-002||||||`
on `tank_schedule` requests Force DHW every Monday at 07:00 without
changing the target.

Use up to eight unique times
per day in ascending order, on five-minute boundaries, with targets from
5 to 35 °C. For example, `1|0700195-0002230180-000||||||` sets Monday to 19.5 °C
at 07:00 and 18 °C at 22:30. The default is `0|||||||`.

The tank uses the same format and default. Use whole degrees from 40 to
75 °C, still encoded in tenths. For example, `1|0700550-000||||||` sets the
tank target to 55 °C on Mondays at 07:00. Leave `schedule_slot` and
`tank_slot` to the master. They record the last applied change for each
schedule so a master switch preserves manual adjustments.

Wi-Fi credentials, broker choice and address, and each meter's **Share**
permission stay local. The [warm-up timer](curve.md#timing-and-warm-up)
uses `heisha_panel/<prefix>/cv_warmup_until`. Its value is a 13-digit Unix
timestamp in milliseconds. The master clears it on stop or expiry.

The master shares the [offset before an automatic drop to −5 K](curve.md#stops-and-restarts)
on `heisha_panel/<prefix>/cv_before_brake`. The retained payload contains
the target in tenths of a degree and the previous offset in K. For example,
`200,2` means 20.0 °C and +2 K. A trailing `,r` means the panel is waiting
for the pump to confirm the return offset before restarting heating.
The master clears the message after use or cancellation.

## Fault reporting

HeishaMon supplies the code on `<prefix>/main/Error`. The master shares
the current [fault’s first observation](controls.md#heat-pump-faults) on
`heisha_panel/<prefix>/fault_since`, for example `H76,1797728400`. The
number is a UTC Unix timestamp in seconds. A new panel can recover the
time from the broker when the code matches. The master clears the retained
value on **No error**. If all panels restart and the broker loses its
retained value, the next observation starts a new timestamp.

## Pump commands

Enable the command subscription in HeishaMon. The panel sends commands
under `<prefix>/commands/` at QoS 0 without retention. Check the reported
pump state after a change. Confirmation requires fresh matching MQTT
feedback. A confirmed **Reset controller** sends `SetReset` with payload `1`
once. The fault display follows fresh HeishaMon readings over MQTT or HTTP.
Reconnecting does not repeat old commands, though [Auto](curve.md)
can act again when its conditions are met.

## Check missing readings

### Topic prefix and expiry

The default expiry is 360 seconds to allow for HeishaMon's 300-second
refresh. On desktop use `--prefix TOPIC` and `--stale-seconds SECONDS`.
On firmware, open [menuconfig](build.md#if-heishamon-uses-a-custom-mqtt-prefix)
and look under **Heisha Panel** for **HeishaMon MQTT topic prefix** and
**HeishaMon value expiry**.

Each reading expires separately. An explicit `LWT Offline` clears readings
immediately. After an abrupt disconnect the internal broker may need the
full expiry interval to detect missing data. Wait for fresh measurements
after `Online`.

### HTTP refresh

Tap **Reload** in **Settings**. The panel reads `/json` and can request
missing values individually, for example `/json?topic=TOP111` for the Zone 1
sensor. If a `.local` hostname fails, try the IP address. HTTP retrieves
HeishaMon's latest values. A successful read alone cannot confirm a command.

### Read the log

Check the desktop terminal or the board's USB log for `RX PUBLISH`
(incoming data), `TX COMMAND` (pump request), `TX TARGET` (room target)
and HTTP status codes. Review logs before sharing them because they can
include message contents from other devices.

## Local storage

Boards keep preferences in flash. On desktop, look for the settings file
in the following locations.

- macOS uses `~/Library/Application Support/Heisha Panel/settings.conf`.
- Linux uses `$XDG_CONFIG_HOME/heisha-panel/settings.conf` or
  `~/.config/heisha-panel/settings.conf` when `XDG_CONFIG_HOME` is unset.

Set `HEISHA_SETTINGS_FILE` to choose another path. For a separate test
configuration and topic prefix, follow the [simulator guide](simulator.md).
