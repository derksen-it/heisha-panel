# Heisha Panel — development guidelines

Always read `AGENTS.local.md` next to this file before starting any task
in this directory or its subdirectories if the file exists.

Use **Heisha Panel** for the product and Panasonic Aquarea for the heat pumps.
Use `heisha_panel_p4` (P4) and `heisha_panel_s3` (S3) as ESP-IDF project names.
Panel coordination and preferences use `heisha_panel/<prefix>/`. Keep the
HeishaMon prefix and external sensor topics independent of the product name.
The Android application ID is `org.heisha.panel`.

## Screenshot API — December 23, 2026

- The user requested `/api/screenshot` on S3, P4 and the native Android tablet,
  with only S3 flashing authorized for this change.
- `main/panel_screenshot.c` captures RGB565 through LVGL's maintained snapshot
  API, with aligned PSRAM on ESP. Capture requires the display lock or Android
  UI thread; release that lock before streaming the independent BMP.
- Firmware uses the existing HTTP server. Android uses a bounded read-only
  listener on port 8080 during its foreground service, with UI-thread capture.
  Never route screenshot requests into controls or MQTT.
- Keep LV_USE_SNAPSHOT enabled for both board profiles and the shared host/
  tablet LVGL configuration. Test BMP orientation, colors, stride and cleanup
  with tests/test_screenshot.py; test tablet HTTP with test_screenshot_tablet.py.
- Screenshots contain the visible screen, including any open pairing QR code;
  do not publish captured private screens or retain them in Git.
- S3 USB application-only flash verified with startup ready=true. Real HTTP
  captures decoded as 480 × 480 BMP (460,866 bytes), in 1.37–1.50 seconds.
  Repeated requests and an interrupted download followed by a new request passed.
  P4 firmware and the arm64 tablet APK built; neither device was flashed.

## Encrypted relay — December 23, 2026

- The user authorized QR pairing, encrypted relay access on desktop and ESP32,
  flashing the S3 connected to mac-mini, and testing three dummy phones.
- `main/relay/` owns shared Noise-C sessions and snapshots. Desktop and ESP
  transports are adapters; Flutter vendors the same C wrapper. Use established
  Noise-C/libsodium APIs. Do not add a plaintext fallback or pump command path.
- No relay worker without a stored phone or active invitation/approval. USB
  administration is opt-in via CONFIG_HEISHA_REMOTE_CONSOLE.
- Remote access defaults disabled; Settings explicitly enables and persists a
  private local profile. Keep private keys, channels and invitations out of
  MQTT synchronization, Git and diagnostics. USB pairing output is sensitive.
- Up to three approved phone identities, each with a separate encrypted session,
  plus one bounded transient reconnect slot. Preserve expiry and local approval.
- Keep `heisha-panel.cv` version 1 aligned with the Flutter parser and doc/relay.md.
  Unknown/null readings and selected room sensor/target semantics must survive.
- ESP crypto callers require 16 KiB PSRAM task stacks, including LVGL and the
  local USB console. Use verified WSS, certificate bundles and bounded buffers.
- Native Android tablet remote access is not yet included. S3 hardware tests
  send encrypted keepalives only; they must never publish pump commands.

## Keep wall-mount files out of Git

Do not stage or commit the original `wall-mount/` files or their renamed equivalents `prints/wall-mount.py` and `prints/wall-mount.stl` until the user
explicitly authorizes including that directory or specific files from it.
General requests to commit all changes do not grant this permission.

## Firmware build profiles

Keep exactly one firmware build profile per board, `s3` for the ESP32-S3
and `p4` for the ESP32-P4. Create an additional profile for either board
only if the user explicitly requests it.

## S3 Bluetooth — December 17, 2026

- The S3 uses consecutive 80 ms active scan windows. P4 keeps 80 ms per
  100 ms. A weak Meter Plus sometimes delivers only the manufacturer frame.
  For a selected or locally shared meter, accept the 11-byte SwitchBot
  payload when its embedded MAC matches the sender. Validate temperature
  and humidity as usual and show missing battery data as `Bat --`.
  Discovery still requires the model identifier. Keep the two-second
  fragment limit, 60-second expiry and per-panel sharing permissions.
- Refresh HTTP-only TOP111 five seconds before expiry for freshness
  intervals of at least one minute. Waiting until expiry interrupted
  eligibility and restarted the step timer during the HTTP read.
  Keep the original expiry if the refresh fails.
- S3 OTA verified on ota_0. From 08:09 to 09:55 the USB log showed
  674 direct readings with a maximum gap of 54.1 seconds. Live MQTT
  confirmed consecutive five-minute steps, a stop at 19.3 °C and restart
  at 18.8 °C for a 19.0 °C target. Missing confirmations were simulated
  in host tests. No P4 hardware test was performed.

## MQTT ownership handover

- A live offline will for the current master's own ID revokes the lease.
  Discard that connection even if its socket still reports ready. Test
  telemetry arriving before socket disconnection in tests/test_master.py
  and private room output across handover in tests/test_mqtt_service.py.

## S3 MQTT master takeover — December 16, 2026

- Use `CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192` on S3, including in existing
  local sdkconfig files. The 3584-byte main stack overflowed during startup.
  Increasing it alone left insufficient internal memory to start the OTA
  HTTP server (`ESP_ERR_HTTPD_TASK`). Both builds rolled back. Keep the
  8192-byte MQTT service task stack in PSRAM alongside the client stacks.
  Pair FreeRTOS task creation and deletion with the matching WithCaps APIs.
  The combined fix passed the S3 update from ota_0 to ota_1. USB confirmed
  startup and the master role, and live MQTT announcements matched the S3 ID.
- Keep ESP-MQTT task stacks in PSRAM on S3, including existing sdkconfig
  files. With Bluetooth enabled, telemetry connected but the second client
  logged `Error create mqtt task` every two seconds. The S3 stayed a follower.
- After the S3 OTA update from ota_1 to ota_0, startup checks passed and
  the S3 took over from the running desktop. Verify a new live cv_master ID
  while both panels still publish presence. The desktop should retain only
  its telemetry connection. OTA readiness alone cannot confirm takeover.

## OTA hardware test — December 16, 2026

- Both S3 and P4 revision 1.3 switched from ota_0 to ota_1, passed the
  startup checks and reconnected to MQTT. Both still report version 0.2.0.
  Verify slot and readiness after an update when the version is unchanged.
- The first P4 image retained an incompatible 400 MHz clock setting.
  It passed upload verification but the panel returned to ota_0. The clean
  360 MHz build succeeded. Use `./build.sh p4` and
  `./tools/upload.sh p4 <address>` for this board.

## P4 hardware test — December 15, 2026

- The physical Waveshare ESP32-P4-WIFI6-Touch-LCD-4B had chip revision 1.3,
  an ST7703 display and a GT911 touch controller.
  Keep `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y`, `CONFIG_ESP32P4_REV_MIN_100=y`
  and `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360=y` in the hardware defaults.
  ESP-IDF 6.1.1 rejects 400 MHz at startup on this chip.
- USB flashing and boot succeeded. The serial log confirmed display and
  touch initialization. Wi-Fi worked and reconnected using saved settings
  after an application-only USB update and restart. ESP-Hosted reported a
  C6 version mismatch and RPC timeouts. The C6 firmware was unchanged.
  These tests did not verify Bluetooth, HeishaMon HTTP reads or OTA on P4.

## Fault reporting and manual reset

- TOP44 carries a code without an occurrence time. Track one incident in RAM
  from the first non-replayed observation. Keep it through expiry and transport
  loss. A different code or confirmed No error ends that incident.
- The master shares retained runtime metadata on
  `heisha_panel/<prefix>/fault_since` as code,comma,10-digit UTC Unix seconds.
  Clear on confirmed No error. Metadata never authorizes or confirms a reset.
- Show a new incident once on the dashboard. Bind the explicit reset confirmation
  to the incident and MQTT session. Send SetReset=1 once, QoS 0, non-retained.
  Never retry or persist reset requests. Do not clear the code on publication,
  compressor activity, stale telemetry or a retained No error replay.
  Keep automatic fault guards active until a valid non-replayed clear.
  Reset requires fresh valid non-replayed MQTT telemetry in this session,
  even when the fault code is available over HTTP.

## Default for all current and future settings

- Settings may be hidden. A hidden setting has no panel UI control and follows
  the same validation, local persistence, startup, retained MQTT sync and
  pending-edit rules as visible settings. Document its key, default, units
  and scope here. Keep the same key if a UI control is added later.
- Apply this rule to every new setting on desktop, Android, P4 and S3. If you identify
  a concrete problem with synchronizing a setting, explain the problem and ask
  the user before deciding how to handle it. The MQTT broker mode
  and address (`mqtt`), Wi-Fi credentials (`wifi`) and per-meter Bluetooth
  publishing permissions (`ble_share`) are explicit local-only exceptions.
- At startup, prefer each valid retained MQTT value. For a missing, empty or
  invalid value use that panel's NVS preference (desktop settings file).
  Only the master publishes fallback values to fill gaps in MQTT.
- Every panel, including a follower, must save manual changes locally and
  publish them as retained MQTT messages. All panels adopt valid changes
  and persist changed values without echoing them. Do not add version numbers.
- While a local preference awaits publication, ignore incoming values for
  that key, including delayed live echoes. Clear the pending edit only if
  publication succeeds and the current value still matches the sent value.
  Then accept live peer updates again. See test_delayed_echo_cannot_cancel_next_edit.
- Use the existing broker and HeishaMon prefix. Test startup precedence,
  fallback, edits from a follower and persistence across restarts.

## SwitchBot Meter Plus — December 14, 2026

- The December 16 P4 Bluetooth fix switched ota_1 to ota_0 and passed startup
  checks with Wi-Fi and MQTT connected. The original C6 advertised BLE and
  HCI over SDIO but reported firmware 0 and no RPC version. Its controller
  was already running and ignored FeatureControl (387). For that combination
  bind NimBLE directly with bring_up_controller=false. Keep normal controller
  setup for versioned firmware. USB logs confirmed a direct SwitchBot Meter
  Plus reading at -72 dBm without flashing the C6.
- December 16 S3 USB test: active scanning for 25 ms per 100 ms yielded
  one valid Meter Plus reading in about 95 seconds. An 80 ms window yielded
  six in the next 95 seconds. Use the wider window on both targets and keep
  the 60-second expiry and two-second fragment limit. This short comparison
  does not establish long-term reliability or P4 reception with the new window.
- Use NimBLE discovery on S3 and P4. P4 uses ESP-Hosted 3.0.10 and checks
  the C6 BLE and HCI-over-SDIO flags after Wi-Fi initialization. Its NimBLE
  central role supplies the ACL handler required by the hosted adapter.
  No pairing, connection or C6 firmware update is needed by the scanner.
  Existing local sdkconfig files with Bluetooth disabled must pick up the
  Bluetooth options from the corresponding board defaults.
- Decode Meter Plus service data and manufacturer data per the
  [SwitchBot BLE meter specification](https://github.com/OpenWonderLabs/SwitchBotAPI-BLE/blob/latest/devicetypes/meter.md).
  Pair fragments only for the same address within two seconds. Reserve 16
  discovery slots for meters and 16 for ordinary MQTT room sensors. Both
  use the shared `room_sensor` selection. Prioritize saved publishers when
  meter slots fill. Remove expired rows unless shared or selected.
  Humidity, battery and RSSI stay local. The selected meter also supplies
  these readings to the local history when received directly.
- Settings → Bluetooth lists detected meters. Share is a per-panel boolean
  for each meter, default Off. Save enabled MAC addresses as one validated
  CSV of up to 16 uppercase 12-digit hex IDs in NVS `ble_share` (host test
  file `.ble`). Never synchronize these permissions. Invalid data disables
  sharing. Keep saved meters visible so sharing can be revoked out of range.
  Use changes the existing shared `room_sensor` topic on all panels, including
  when edited on a follower. Only one sensor can be used. Clearing Use selects
  None. Neither action implicitly changes the other.
- Each panel publishes only explicitly shared, directly received meters on
  `sensors/switchbot_<12 uppercase MAC digits>/temperature` as decimal °C
  via the retained broker path, including followers and unselected meters.
  Never forward an MQTT observation on a meter topic. Show retained replay
  in the normal display format for up to 60 seconds after receipt, without
  overriding live measurements. Keep replay out of CV, Powerful and the
  master room output even when selection arrives later. Expire live readings
  after 60 seconds, including at control dispatch. Prefer a direct reading for
  ten seconds to suppress echoes, then show newer live MQTT readings in
  both the Bluetooth list and room control. On broker loss, fall back to
  fresh direct observations without extending their lifetime. Ordinary room topics retain
  their change-only, no-expiry behavior.
- Only the master publishes the selected room reading as retained decimal °C
  with one fractional digit on `heisha_panel/<prefix>/room_temperature`.
  This output follows the shared room model, including MQTT and direct BLE
  with Share off. Publish on value changes and ownership changes. Clear it
  with an empty retained payload when unknown. Never consume it as a sensor
  or preference. Keep individual meter publishing opt-in.
- Run tests/test_heishamon.py, tests/test_heishamon_gui.py and
  tests/test_mqtt_service.py for decoding, selection and distribution.
  Physical radio reception and coexistence need separate board tests.

## First start on S3 and P4

- The wizard requires saved Wi-Fi with an IP address, a successful HTTP read
  from the entered HeishaMon address and a valid saved MQTT choice, in order.
  Keep the dashboard and MQTT service inactive until Finish setup saves the
  choice, including the default internal mode. Broker availability is optional.
  Desktop and Android skip the wizard.
- The existing local `mqtt` key also accepts the in-progress value `setup`
  before saving a wizard host. This distinguishes an interrupted setup from a
  legacy host with an implicit internal broker. An explicit valid broker profile
  completes setup. Keep normal HeishaMon address synchronization unchanged.
- Only request HeishaMon `/getsettings` when the user taps **Use HeishaMon broker**
  in step 3. Use the settings worker and keep the result separate from the
  pump status and saved broker. Only copy a validated plain MQTT endpoint from
  `mqtt_server` and `mqtt_port`. Never log the body or import credentials.
  Edits and navigation supersede late responses. Save only on Finish setup.
- Test both display sizes with simulated radios in tests/test_heishamon_gui.py,
  startup gating in tests/test_panel_mqtt.py and migration in tests/test_settings.py.

## Touchscreen Wi-Fi setup — December 14, 2026

- The user approved local-only Wi-Fi on S3 and P4. Store one `wifi` blob in
  the `panel_settings` NVS namespace, empty by default. It contains two
  NUL-terminated fields for SSID (1–32 bytes) and WPA2/WPA3 Personal
  password (8–63 bytes or a 64-digit hexadecimal PSK). Never send these
  over MQTT or include them in firmware. Desktop and Android use host networking.
- Show setup at startup without a valid saved network and via Settings.
  Typing has no time limit. Only Connect starts a 30-second DHCP trial.
  Save only after receiving an IP address. On timeout restore the previous
  network or return to offline setup. Keep MQTT waiting during setup and
  require Wi-Fi and GUI heartbeat for pending OTA confirmation.
- Use tests/test_wifi.py for simulated station events, NVS and retries,
  tests/test_heishamon_gui.py for both sizes and tests/test_panel_mqtt.py
  for broker startup. Verify scanning and reconnect on both physical radios.

## Weekly room and tank schedules

- All platforms store and sync `schedule` (desktop and Android `.schedule`)
  as one retained preference. Default `0|||||||` means disabled and empty.
  Seven Monday-first groups each start with | and contain up to eight
  sorted HHMMtttgPQH entries, five-minute resolution, 50–350 tenths of a degree
  Celsius. Use the same 0.5 °C button step as the manual room target.
- Each target is optional (000 skips it). PQH uses one decimal digit per
  setting, zero for unchecked and pump value plus one for checked. CV uses
  Powerful, Quiet and heating control. Reject simultaneous active Quiet and
  Powerful. TANK allows only 000 (unchanged) or 002 (start Force DHW).
  Never schedule a Force DHW stop. Reject empty entries.
  Run mode commands only on the live master at the due minute. Never replay
  them on startup or takeover. Preserve the automatic Powerful stop.
  Keep unsent CV and TANK commands separate. Cancel them on a change
  to their schedule or loss of ownership. A mode-only slot must not hide a
  missed target newer than the last recorded occurrence.
  Force DHW uses SetForceDHW and TOP2 feedback. Require active DHW and
  normal fault and defrost guards. Never gate Force DHW on temperature.
  Require known inactive Sterilization_State (TOP69) for manual and timed
  starts. Ignore TOP69 subscription replay and allow fresh HTTP or MQTT
  feedback. Discard pending Force DHW timers even if a sterilization cycle
  starts and ends between control ticks. Preserve
  manual cancellation and independent tank target changes.
- Each slot includes a required copy group marker. Use `-` for independent
  entries or one of `A`–`Z`, `a`, `b` for two or more linked days with
  identical times, targets and options. Never infer links from matching values.
  Copy links belong to individual slots, persist in the same preference
  and stay separate between CV and TANK. Validate all days before applying
  a group edit. A single edit or deletion detaches only that occurrence.
  Copy day resets all links on both the source and destination days, even
  for unchanged entries. Preserve links among the remaining days and
  unlink any remaining singleton.
- All platforms store and sync `tank_schedule` (desktop and Android
  `.tank-schedule`) independently, with the same encoding and disabled
  default. Accept 400–750 tenths in whole °C steps. Its retained runtime
  key `tank_slot` (local `.tank-slot`, default 0) uses the same format as
  `schedule_slot`. Apply changes through the shared tank goal, preserving
  manual edits, tank control guards and DHW power state. Publish the slot
  after the goal. The editor, preview, timing and codec serve both schedules.
- Only the master applies due targets after replay and clock synchronization.
  P4 and S3 use Dutch CET/CEST. Host applications use system local time.
  Retained runtime state `schedule_slot` (local `.schedule-slot`, default 0)
  concatenates local minutes since Monday 1970-01-05 with three target digits
  to preserve manual changes across restarts and handover. Catch-up must
  not start Powerful. Test with test_schedule.py, test_heishamon_gui.py
  and test_mqtt_service.py.

## Shared preferences

- Store the selected target topic and last valid target in integer tenths
  together in target_topic (desktop .listen). Accept older topic-only entries.
  Keep the panel room target separate from the selected sensor target.
  Sync both. Keep measurements in RAM and clear them on transport loss.
  Restoring a target must never trigger Powerful.
- Tank prevention uses the existing dhw_delay setting and retained ASCII 0 or 1
  on heisha_panel/<prefix>/prevent_tank_heating. Any panel may edit it.
  On reconnect prefer broker state unless an explicit edit is pending. Only
  the master supplies a missing value after a two-second wait. Persist changes
  on the settings worker and apply them using the existing tank control guards.

## Automatic curve shift

- Share `curve_auto` (default Off) through local preferences and retained
  MQTT. Wait for the two-second replay window. Only the master controls TOP27
  automatically under weather-compensated water control.
  Require a valid room sensor and effective target, live MQTT, valve on
  CV, defrost Off and no known fault. Regular steps require active Heat
  or Heat + Tank. The one-time return may also run before a CV restart.
  Recheck at dispatch and require fresh matching MQTT feedback. Disable manual curve
  edits during Auto. Manual CV and tank switches remain independent.
- Compare the full room reading to the target T and T + 0.2 °C.
  At or below T − 0.5 °C save the live offset locally on the master and
  immediately request +5 K even during CV warm-up. Never share or persist
  this recovery state. A new master evaluates current conditions afresh.
  After live +5 K confirmation, wait for T − 0.2 °C or higher, then decrease
  immediately by 1 K and repeat every five minutes down to the saved value.
  Abort the descent below T − 0.2 °C and resume normal control. Preserve
  braking and stop priority. Returning to a saved −5 K must not create
  a cv_before_brake record. Test with test_tank_control.py and test_mqtt_service.py.
  Otherwise below T increase by 1 K. On a live drop from above to exactly T,
  allow one increase only if already due. Hold on steady or rising
  readings at T. Above T and below T + 0.2 °C decrease by 1 K.
  At exactly T + 0.2 °C request −5 K immediately, even from −4 K.
  Allow at most three sends 30 seconds apart per continuous braking
  demand. Check drop eligibility at sample time. A pending Quiet
  acknowledgement must never delay braking or a stop.
  Above that boundary stop CV regardless of compressor state. In
  Heat + Tank switch to Tank only. In Heat switch power off.
  Restart at or below T using the current offset unless Auto reduced it
  to −5 K. On live confirmation of an automatic reduction to −5 K, share
  the target in tenths and the prior offset as retained runtime state on
  `heisha_panel/<prefix>/cv_before_brake` (e.g. `200,2`). Only the master
  publishes it. At or below T restore the previous offset minus 1 K once,
  bypassing the regular interval. From −4 K keep −5 K without a write.
  If CV is off, require live off feedback and confirm any offset change
  before starting CV. Append `,r` while waiting for this confirmation.
  A mismatched live offset during this wait must never authorize a restart,
  even after takeover. Recheck demand before retrying after 30 seconds.
  Otherwise a different live offset cancels the saved value. Clear it after
  use, a target or sensor change or disabling Auto. Never infer it from −5 K alone.
- Hidden shared preferences `cv_up_minutes` (default 30) and `cv_down_minutes`
  (default 15) control regular Auto steps on all platforms. Use 1–1440
  whole minutes as decimal strings in NVS and retained MQTT under
  `heisha_panel/<prefix>/`. Desktop and Android use `.cvupminutes` and
  `.cvdownminutes`. Desktop arguments `--offset-up-minutes` and
  `--offset-down-minutes` each count as an explicit edit even when equal
  to local storage. Keep elapsed time on edits and recheck before dispatch.
  Count from eligibility or the last dispatch. The next direction
  determines the interval. Require live matching TOP27 only for offset
  writes. CV switches still require weather compensation, water control
  and valid pump state. Ignore the previous interval keys and learned
  values, including retained MQTT messages.
- Block regular increases for 30 minutes after a CV off-to-on transition,
  including manual starts. Track mode and power independently of Auto
  and master role. Compressor cycles must never change this timer.
  A first observation of already active CV does not establish a start.
  Share the running timer as retained runtime state, not a preference.
  Only the master publishes `heisha_panel/<prefix>/cv_warmup_until`
  as 13 decimal UTC Unix milliseconds. Clear with an empty retained
  payload on stop or expiry. Convert valid future deadlines within
  30 minutes to monotonic time. Until clock synchronization, defer
  conversion and block increases for at most 30 minutes from receipt.
  Replayed on-state feedback must never restart the full interval.
  After a missed stop and restart, a newer valid deadline supersedes
  the old running timer. Ignore delayed older deadlines.
  Recheck at dispatch. Preserve decreases and manual controls.
  Only live MQTT feedback can confirm commands.
- Keep each CV and TANK detail card identical to its home screen card.
  Always use the same LVGL constructor and refresh logic for both locations.
  Match dimensions, icon, title, arc, temperatures, status, round power button,
  target controls and the next scheduled time or "Schedules paused" footer.
  Omit the "Room temperature" and "Hot water" subtitles on both screens.
  Only the home card opens the detail page. Verify both card pairs at 480
  and 720 pixels in tests/test_heishamon_gui.py.
  Use the shared LVGL slide switch elsewhere. All power controls show
  confirmed state. Keep multi-option duration and level selectors as buttons.

## Automatic Powerful control

- Sync powerful_start_on and powerful_stop_on independently as retained
  0 or 1 values. Both default to On. Disabling start discards pending edits.
  Disabling stop removes its overlap guard. Preserve thresholds and manual
  control when either rule is off.

- Compare the new panel target with the selected room reading at the time of
  a local edit or changed live MQTT target. Use a strict difference above the
  saved threshold (default 1 °C). Never trigger from retained replay, startup,
  room fluctuations, a threshold edit or the rounded Panasonic setpoint.
- The master can hold one qualifying edit for up to 20 seconds while normal
  room control runs. Use SetPowerfulMode=3 for 90 minutes and require fresh
  Powerful_Mode_Time feedback. Skip the request if already at 90 minutes.
  The pump manages the timer.
- In Heat or Heat + Tank, the master requests SetPowerfulMode=0 for any
  active duration once the measured room temperature reaches or exceeds the
  effective CV target minus the shared powerful_stop preference (default
  0.2 °C, adjustable in 0.1 °C steps). This includes manual and external starts. No target edit is
  required to stop. Stop takes priority when the thresholds overlap.
  If both Powerful and CV need to stop, send Powerful Off first while Heat is
  active. Recheck CV demand after confirmation or the 15-second timeout.
  Recheck before dispatch and require fresh Powerful_Mode_Time feedback.
  Test with test_panel_control.py and test_mqtt_service.py.

## Zone 1 internal thermostat

- TOP111=2 displays the reported TOP27 room target (10–30 °C) read-only.
  In active Heat or Heat + Tank the master compares the selected
  room sensor with the effective panel target. Request TOP33 plus 2 °C below
  target or TOP33 minus 2 °C above target. Hold at equality or without a
  fresh, valid Panasonic internal thermostat reading (TOP33).
  Compare before rounding half up and clamping to 10–30 °C. Require a valid
  room reading, live MQTT TOP27, defrost Off and no known fault. Recheck at
  dispatch. Keep Powerful thresholds relative to the panel target. Curve Auto
  and automatic CV switching apply only to weather-compensated water control.

## Control and settings review — December 12, 2026

- Configure HeishaMon before loading preferences on all platforms. Configuration
  clears the model, including its tank goal. Read room and tank state directly
  from their shared models instead of caching copies in settings snapshots.
- Check autonomous tank writes at scheduling, queuing and dispatch, including
  restoring the UI goal with independent regulation disabled. Require a live
  session, DHW enabled, a known pump target, confirmed defrost Off and no known
  fault. Direct manual tank requests remain a separate API.
- Serialize the settings worker's tank revision read and save with local edits.
  Pending local goals win on reconnect. An external retained snapshot can arrive
  after subscription acknowledgement and the first local publication. Ignore
  that stale snapshot for this connection while accepting later live updates.
  Internal broker retain flags describe live writes, not subscription replay.
- Regression coverage includes tests/test_tank_control.py, tests/test_master.py,
  tests/test_settings.py and tests/test_mqtt_service.py. Host tests use isolated
  settings files and local brokers. They do not validate physical boards.

## Code review follow-up — December 11, 2026

- Removed the unused thermostat interaction option, redundant room snapshots,
  and the GUI's cached target integer. Target edits read the shared effective
  target directly, preserving MQTT selection and None/local-save semantics.
- Desktop application and adapter sources passed Clang static analysis. Host
  model, settings, control, GUI and broker tests do not validate physical boards.

## Saved HeishaMon address — December 10, 2026

- The home screen has two independent connection indicators: `MQTT connected`
  follows fresh incoming MQTT feedback, while `HeishaMon connected` follows a
  successful HTTP refresh. Each expires using the configured freshness interval.
  HTTP failure does not change MQTT status; MQTT Offline/broker failure does not
  change HTTP status. HTTP recovery must not clear the MQTT Offline gate.
  Track only transport timestamps/flags alongside the shared parameter model.
  Show pump faults separately below the title so both indicators stay visible.
- Heat pump details has an Installation settings section for the fetched zone 1
  sensor and MQTT heating mode/curve correction. The CV subtitle uses the fetched
  sensor. With confirmed water control and fresh weather-compensation feedback,
  its main readout shows received curve correction (K), with flow temperature
  still shown below it and the reported water target in the footer. Direct or
  unknown mode retains the flow readout. No commands were added.
- The user's latest decision explicitly permits hardcoded -5/+5 K correction
  bounds from the HeishaMon documentation, superseding the earlier requirement
  to read these bounds from the pump. Show `Min -5` / `Max +5` at the bottom
  left/right of the CV arc in correction mode, and scale the arc accordingly.
  The current offset and control mode still come from the shared live model.
  HeishaMon exposes no separate correction min/max readings; these are fixed
  documented bounds, not retrieved installation settings or curve endpoints.
- Read-only follow-up on heishamon.local (192.168.8.223) returned TOP111=0,
  TOP76=0 and TOP27=-4. The actual configured heating curve returned TOP29=52,
  TOP30=25, TOP31=15 and TOP32=-10 (water at cold/warm outside endpoints).
  These are curve points, not minimum/maximum allowable correction settings.

- Settings now has a shared auto-saving IP/hostname text field, Reload and a touch
  keyboard. Desktop also connects SDL keyboard input through an LVGL group.
- The latest user instruction supersedes the earlier installer-only HTTP scope:
  fetch all parameters used by the app on startup, address changes and Reload. Use `/json`
  to retrieve available readings together, ignoring unrelated values. Request
  missing used parameters individually through `/json?topic=TOP...` or XTOP.
  An absent extra-power block does not trigger six unsupported channel queries.
  Never change pump settings or enable topic groups. Keep the address screen
  general: no sensor result, read status or explanatory text; show only errors.
- `panel_heishamon.c` owns the single canonical topic/TOP definition registry
  and current-value model. MQTT and HTTP use the same scalar validation and
  value slots, exact uint32 counters, timestamps and expiry. Settings stores no
  parameter copies. JSON and temporary update batches exist only during reads.
  Installation sensor data also arrives through MQTT in the same model.
- `panel_settings.c` owns host validation, JSON parsing and the background
  worker. Load the address before GUI startup; start the worker after networking
  initialization. Empty disables reads. Re-fetch values with no update during
  the configured stale interval (default 360 s), batching multiple due values
  into one JSON request. A single due value uses its individual endpoint.
  Unsupported values have the same retry interval; network failures back off
  5–30 s. Reload forces a full refresh while retaining still-fresh live readings.
- Commit HTTP batches under the model mutex. Per-parameter revisions prevent a
  slow response overwriting newer MQTT data. Availability/host generations reject
  responses begun before Offline, configuration changes or transport loss.
  Concurrent mode/valve updates exclude HTTP power from the preceding cycle.
  HTTP mode/valve updates in the same fetch cycle must not exclude that cycle's
  individually fetched power values. Only MQTT revisions trigger this guard.
  Broker failure clears only MQTT-owned readings; fresh HTTP data can still work.
  HTTP reads recover independently but return HeishaMon's cached decoded data,
  not proof of a new heat-pump measurement or confirmation of a future command.
  No network calls or GUI mutations cross into the wrong thread.
- Log every GET URL before execution, and its status/failure and elapsed time
  afterwards, on all platforms. Do not log full JSON documents.
  Only a successful, readable JSON response can mark HTTP connected. All-404
  responses and queries skipped because MQTT refreshed the values cannot do so.
  Only 404 means an unsupported parameter; other HTTP errors use failure backoff.
- Platform adapters use ESP HTTP client/NVS on both firmware targets and
  libcurl/atomic private configuration files on desktop. HTTP is GET-only with
  redirects disabled, bounded body size (64 KiB), timeouts and cancellation.
  macOS resolves `.local` with the native Bonjour DNSService API, then passes
  the address to libcurl without changing the Host header. Linux uses system
  resolution; IDF uses lwIP mDNS queries. Confirm firmware resolution on hardware.
- Persist only the configured address, never fetched settings, logs or history.
  Desktop uses macOS Application Support or Linux XDG config. Tests must set
  `HEISHA_SETTINGS_FILE` to an isolated temporary file.
  Reject embedded NUL, extra lines and oversized saved configuration instead of
  accepting a truncated hostname prefix. Validate integer/range constraints
  before JSON decimal formatting or float conversion can round invalid values.
- JSON uses cJSON 1.7.19 (IDF component revision ~2), pinned source/hash on
  desktop and manager-generated locks for IDF. Shared parsing rejects excessive
  nesting before calling cJSON. No firmware compilation was requested: both
  IDF profiles were reconfigured only to update dependency metadata.
- Preserve esp_lvgl_port 2.9.2 on S3. The P4 migration to Waveshare BSP 3.0.2
  removed the camera dependency that previously required esp_sccb_intf.
- Test persistence, bulk/missing-value reads, stale-data fallback, MQTT/HTTP
  precedence, console requests, disabled state, errors and host-change races with
  `python3 tests/test_settings.py`. `tests/test_heishamon.py` additionally checks
  HTTP recovery, Offline races and power-cycle changes.
  `tests/test_heishamon_gui.py` covers editing/saving/reopening in both sizes.

## Project language

- Use English throughout the project, as requested by the user: documentation
  (including `README.md` and `AGENTS.md`), application UI, logs, error messages,
  configuration menus, scripts, source comments, and tests.
- Apply this rule to future additions and changes unless the user explicitly
  requests otherwise. Keep documentation examples consistent with the English UI
  and diagnostic messages. Preserve identifiers, commands, and source references.

## Final goal and user context

**Heisha Panel** is a standalone touchscreen for monitoring and controlling
Panasonic Aquarea heat pumps through HeishaMon. The starting point is the
project description the user pasted
from ChatGPT, supplemented by the later decisions below. Use these notes as
context in future sessions; later user instructions take precedence.

### Final decisions and changes to the original description

- Hardware: **Waveshare ESP32-P4-WIFI6-Touch-LCD-4B**, product number **31416**,
  4-inch IPS, **720 × 720**, capacitive touch, P4 main processor, and C6 Wi-Fi
  coprocessor. The previously mentioned **7B** was a mistake and has been replaced
  by the 4B. Also distinguish it from the separate 86-Panel-ETH-2RO variant.
- Added at the user's request on December 7, 2026: a build for the
  **ESP32-S3-Touch-LCD-4B**, product number **32052**, 480 × 480, 16 MB flash,
  8 MB PSRAM, and native Wi-Fi. Use the same application code. **The S3 now has OTA**
  (user decision, December 10, 2026), with rollback and a password-free upload page.
  P4 build artifacts may be removed if needed,
  but this is not an instruction to remove P4 support.
- The panel must communicate with HeishaMon independently over Wi-Fi, without
  depending on Home Assistant, Homey, a Raspberry Pi, or an external server.
- The panel must contain its own **MQTT broker**, allowing HeishaMon to connect
  directly to it. Other MQTT clients must also be able to connect. An external
  broker is not required. The earlier proposal to use an external broker by
  default has been superseded by the supplied project description.
- The December 20 request for web graphs supersedes previous no-history
  notes. S3 and P4 record locally regardless of master role. Keep graphs
  independent of Homey, external sensors and control logic. No SD card.
- Custom firmware lives in the **standalone Git repository `heisha-panel`**,
  alongside the other repositories under `${HOME}/Projects/git/esp32/`.
  The project does not need to remain part of Waveshare or ESP-Brookesia.
- The user first wanted a working sample as a starting point, without immediately
  developing the full thermostat application. The official Waveshare
  **LVGL benchmark example** was therefore copied. Brookesia has been investigated
  but is not currently used by this firmware; a launcher or app store is not an
  agreed requirement.
- **OTA is wanted and has been implemented without an OTA password**, at the
  user's explicit request. The initially added OTA password check and input field
  have been removed. Home network Wi-Fi credentials remain configurable.
- For firmware profiles, `build.sh` uses the ESP-IDF installation selected by `IDF_PATH`, or an
  `esp-idf` directory next to this project when `IDF_PATH` is unset. It sources
  that installation's `export.sh` and runs `idf.py build`. Do not depend on the
  maintainer's home directory or personal checkout layout.
- Write README.md and doc/ for the current implementation. No version of
  Heisha Panel has been released. Describe first installation and updates
  from local builds. Omit migration instructions for development versions.
  Keep README.md as the entry point for firmware files and source builds.
  Keep affiliate links there and detailed English guides in doc/. Keep
  internal architecture and development history in AGENTS.md.
- `./build.sh` or `./build.sh desktop` builds the desktop in `build/desktop/`
  without activating ESP-IDF. `./build.sh p4` builds the P4 in `build/p4/`;
  `./build.sh s3` builds the S3 in `build/s3/`. The IDF projects live in
  `targets/p4/` and `targets/s3/`, each with its own sdkconfig, dependency lock,
  and managed components. Both profiles use managed Waveshare BSPs. P4 uses
  `waveshare/esp32_p4_wifi6_touch_lcd_4b` 3.0.2 with ST7703 at 720 × 720
  and 200 MHz PSRAM. Verify the panel controller before flashing. The former
  Board Manager setup also detected JD9365DA, which this BSP does not support.
  The repository root contains only shared files and
  directories. Do not mix these configurations or use `set-target` to switch chips
  within the same build directory.
- `tools/upload.sh [p4|s3] <ip-address|url>` uses curl to upload only the selected build
  (`build/p4/heisha_panel_p4.bin` or `build/s3/heisha_panel_s3.bin`); omitted profile
  defaults to P4 for backward compatibility. **This script must not build firmware** or activate
  ESP-IDF. No automatic retries; check an uncertain outcome before trying again.

## Functional requirements for the final panel

- Create a modern, clear interface for the square display: current key readings
  on the dashboard, with details and settings on separate screens.
- Where available, show outdoor/room/flow/return temperatures, delta T, target
  flow temperature, actual/target tank temperature, water flow rate, compressor
  frequency, electrical and thermal power, and current COP.
- Show compressor, circulation pump, space heating, domestic hot water, and
  defrost status, connection status, and fault codes.
- Energy consumption and average COP were also part of the original request.
  Agree with the user how these fit into version 1; do not silently reintroduce
  the deferred local history feature.
- Provide controls for space heating and domestic hot water, heating curve
  correction from **-5 to +5**, target tank temperature, forced domestic hot water
  heating, and any other settings that are actually supported.
- Use the official HeishaMon MQTT topics and commands. Check which values are
  available and valid for each heat pump model, firmware, and configuration.
  Missing or invalid values must remain visibly unknown.
- After a change, verify that it was applied through **fresh feedback from the
  heat pump**. Sending an MQTT message is not confirmation.
- Room control and setpoint meanings must match the actual installation. The
  user has not yet supplied the exact Aquarea model, HeishaMon version, current
  control mode, zones, or available room temperature source.
- A settings menu is wanted for Wi-Fi, DHCP/static IP, MQTT configuration and
  authentication, HeishaMon topic prefix, brightness/dimming/display sleep,
  timezone/NTP server, measurement interval, firmware version, and system
  information. Removing the **OTA** password does not automatically remove the
  original requirement for configurable **MQTT** authentication.

## Architecture and reliability

- Prefer C/C++, ESP-IDF, FreeRTOS, LVGL, and existing open-source components.
  Investigate official Waveshare drivers and existing libraries before writing
  new infrastructure.
- Keep hardware/display/touch, Wi-Fi, broker/client, HeishaMon, data model, GUI,
  configuration, and OTA modular. NVS is for persistent settings.
- Espressif's Mosquitto port (`espressif/mosquitto`, in `esp-protocols`) is the
  embedded broker; ESP-MQTT remains a candidate for a future local client.
  Do not implement the MQTT protocol from scratch.
- The panel must run 24/7. Account for reconnects, timeouts, watchdogs, bounded
  memory use, resource cleanup, power loss, and stale or missing data. The heat
  pump must keep operating normally when the panel is off.
- Do not bypass heat pump protections or send unintended commands on startup,
  reconnect, or recovery. Align controls with the existing control strategy.
- Keep user setup and build instructions in doc/ and internal development,
  architecture, and hardware notes in AGENTS.md, in English. Investigate an LVGL
  desktop simulator for the custom GUI; a simulator does not replace board validation.

## Recorded status — December 6, 2026

- Development on an Apple Silicon Mac with ESP-IDF **v6.1.1**, a working P4
  compiler, and an ESP-IDF Python environment created with Python **3.13**.
  The environment is activated per shell; the installed ESP-IDF environment does
  not need a permanent Python PATH change.
- The standalone baseline contains the copied Waveshare BSP, LVGL 9.3.0,
  LVGL adapter 0.6.3, and board package 0.3.9. Origins and licenses are in README.md.
- Firmware **0.2.0** contains the benchmark, P4/C6 Wi-Fi through ESP-Hosted 3.0.10
  and ESP-WiFi-Remote 1.6.5, a local HTTP upload page, and rollback startup checks.
  Without a configured Wi-Fi SSID, the graphical demo still works and OTA is
  unavailable.
- The OTA layout has two **8 MiB** application slots, otadata, NVS, and 15.875 MiB
  of graph storage. First installation requires USB with the new bootloader/partition table.
  Normal OTA updates send only the application binary to the inactive slot.
- Uploads are bounded and fully validated before slot selection. Firmware
  confirmation waits for a working GUI heartbeat and, if Wi-Fi is configured,
  an IP address. Startup and rollback behavior is implemented in
  `main/panel_ota.c`; the upload flow is in `main/ota_upload.c`.
- ESP-IDF builds with and without dummy Wi-Fi settings have passed. Upload flow
  host tests, curl script tests, and Chrome tests with a simulated HTTP API have
  passed. **No physical board validation** has been performed; display/touch,
  C6 compatibility, real Wi-Fi/OTA, and rollback still need testing.
- The MQTT broker/client, HeishaMon integration, thermostat dashboard, and final
  settings menu have not yet been implemented. The current display is the benchmark.
- First local commit: `4a6c0ff` with local OTA updates.
  Nothing was pushed or flashed to a device in that session.

## Addition — S3 build profile, December 7, 2026

- Both profiles use `main/main.c` and `main/panel_wifi.c`. `main/panel_ota.c`,
  `main/ota_upload.c`, and the upload page were initially P4-only. This restriction
  was superseded by the user's S3 OTA decision on December 10, 2026.
- S3 uses Waveshare BSP 2.0.0 and LVGL 9.5.0 from the official example. The P4
  retains its existing BSP and LVGL 9.3.0. Check both builds after shared GUI
  changes, because not every new LVGL API exists in both minor versions.
- The initial S3 layout had an 8 MiB factory application slot and 7 MiB SPIFFS,
  without OTA. Superseded by the December 10, 2026 OTA layout described below.
- The Xtensa tools for S3 have been added to the existing ESP-IDF installation.
  Both profiles compile with ESP-IDF 6.1.1. The S3 ELF has been checked: the
  shared application is present, OTA/HTTP server functions are absent, and
  rollback is disabled. Display, touch, power supply, and networking still need
  physical validation on both boards.

## Working agreements

- This is a standalone ESP-IDF project with P4 and S3 profiles for the Waveshare
  boards listed above. Use ESP-IDF v6.1.1; see doc/build.md for build commands.
- The current baseline is the shared thermostat home screen with Wi-Fi, local HTTP OTA,
  and rollback. Add functionality within the user's request. The first product
  version will provide current readings and controls through HeishaMon, with
  local web graphs.
- The intended product works independently with its own MQTT broker. Homey can
  supplement it and is not required for control.
- Before flashing, identify the actual chip revision, display variant, serial
  port, and existing configuration. The P4 profile requires revision 1.x and ST7703.
  Do not flash, erase, write eFuses, or replace C6 firmware without an instruction
  to do so.
- Clearly distinguish compilation results, desktop tests, and physical board tests.
- Use existing drivers and components. Preserve Waveshare credits and licenses.
- Do not manually edit generated `targets/*/managed_components/`,
  `targets/p4/components/gen_bmgr_codes/`, `targets/*/dependencies.lock`, or build
  files. Let the tools generate them. Keep generated dependency locks in Git.
- Store reproducible configuration in sdkconfig.defaults files; do not commit
  passwords, local sdkconfig files, or build artifacts.
- Run firmware builds only after application code changes or substantial changes
  to the build environment, unless the user explicitly requests a build. Do not
  build for documentation, naming, formatting, comments, or other minor changes
  that do not affect the application or substantially change its build environment.
  Build only the affected profiles and avoid repeating successful builds without
  a new relevant change or unresolved failure.
- Preserve reasonable timeouts, reconnect behavior, bounded memory use, and
  resource cleanup.
- Do not bypass heat pump protections. Validate control commands and verify
  them through fresh status feedback.
- OTA writes only the inactive application slot and selects it only after full
  validation. As requested, OTA has no password. Preserve upload limits, abort
  paths, and startup confirmation. Check error paths with
  `python3 tests/test_ota_upload.py`.
- Do not add plan or report files unless requested.

## Android tablet target

- Build with `./build.sh android`. Keep native builds and APKs under
  ignored `build/android/`. Store the signing key and tablet configuration
  in `$HOME/Projects/etc/heisha-panel/`. Never commit signing material.
  Use the SDK and NDK directly. Android does not depend on SDL or ESP-IDF.
- Share the panel UI, controls, MQTT service, lease, settings and
  desktop POSIX adapters. Keep Android eligible for CV master. Build with
  PANEL_MQTT_EXTERNAL_ONLY. Never link the broker, offer internal mode or
  open a listener on Android. Preserve an existing external address and
  ignore inactive addresses from old internal profiles. Use system time
  and private app storage. Clearing the broker address must persist and
  disconnect without starting a listener. Use CLOCK_BOOTTIME on Android
  so feedback expiry and command deadlines include device suspend time.
- The UI thread owns LVGL and a single 720 × 720 RGB565 display. Draw and
  map touch through the same centred square. Ignore touches in the margins.
  Rotation must preserve the session. A connected-device foreground service
  owns the workers independently of the view. Serialize shutdown and restart
  off the UI thread, joining the old worker before resetting its stop flag.
- Verify on an isolated emulator with simulated data. Check both orientations,
  touch, persistence, the MQTT master heartbeat before and after pressing Home,
  external MQTT, absence of a local listener and stop on task removal. Keep physical pump
  commands and installations on real devices out of automated tests.

## Desktop GUI target

- `targets/desktop/` is a standalone CMake project, independent of ESP-IDF.
  Build with `cmake -S targets/desktop -B build/desktop` and
  `cmake --build build/desktop --parallel`.
- Desktop and firmware call `main/panel_gui.c:panel_gui_start()` after their own
  display initialization. Keep future GUI code platform independent here;
  board initialization, Wi-Fi, and OTA remain outside it. Firmware calls this
  function while holding the BSP display lock.
- Desktop uses pinned upstream LVGL 9.3.0 and the SDL2 driver. SDL2 must be installed locally; never download SDL2 as part of this target.
  FetchContent dependencies stay in the ignored desktop build directory, separate from IDF
  managed components. Upstream licenses remain with those dependencies.
- `--p4` (default) previews 720 × 720; `--s3` previews 480 × 480, with the same
  desktop LVGL version. This is not a P4/S3 binary emulator and does not validate
  hardware, ESP-Hosted, networking, OTA, or the S3's LVGL 9.5.0 behavior.
- `--smoke-test` runs for three seconds and exits. Headless checks can use
  `SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software`.

## Thermostat home screen — December 10, 2026

- Replaced the benchmark entry point with a code-drawn CV/TANK home screen in
  `main/panel_gui.c`, shared by desktop, P4, and S3. Demo features and the LVGL
  performance overlay are disabled in defaults; preserve upstream LVGL sources.
- The 720 px design scales to the 480 px S3 display. Values remain unknown;
  there is no HeishaMon integration, fabricated state, or active heat pump control.
  CV currently labels flow temperature, not an assumed room temperature source.
- The gear opens a settings placeholder with a working return button. It does
  not persist settings yet. UI text remains English.
- Existing local sdkconfig files retain old LVGL selections: disable all
  `LV_BUILD_EXAMPLES`, `LV_BUILD_DEMOS`, all `LV_USE_DEMO_*` options and
  `LV_USE_PERF_MONITOR`, and enable Montserrat 32/48
  to match the updated defaults when retaining an existing configuration.
- Desktop `--screenshot output.bmp` saves the rendered window and exits, including
  with SDL's dummy video/software renderer for reviewing both screen sizes.

## Build preference — December 10, 2026

- Desktop builds may run automatically after relevant changes; they are quick.
  Run firmware builds only when the user explicitly requests them. Do not
  automatically build firmware after GUI edits. This overrides earlier
  instructions to build affected firmware profiles after application changes.

## Embedded MQTT broker — December 10, 2026

- Both IDF profiles depend on `espressif/mosquitto` pinned to `2.0.20~9`.
  `main/panel_mqtt.c` waits for `panel_wifi_state() == PANEL_WIFI_CONNECTED`,
  then runs one Mosquitto instance in an 8192-byte FreeRTOS task at priority 3.
- Listen on `0.0.0.0:1883`, TCP, no TLS and no authentication, as explicitly
  requested for this stage. Configurable MQTT authentication remains a future
  requirement. Desktop uses the same component and shared broker configuration.
- Keep the broker/listener alive across Wi-Fi reconnects. Never start multiple
  instances: upstream uses global state. No automatic retry after broker exit,
  because upstream early initialization failures can retain resources. Log the
  failure without rebooting the GUI; restarting the panel retries startup.
- This stage only routes messages between MQTT clients, including HeishaMon.
  No local MQTT client, HeishaMon parsing, GUI data updates, control commands,
  persistent MQTT database, or history has been added. Upstream retained data
  lives in RAM. The public port API does not expose packet/queue memory limits;
  account for this limitation before broadening use beyond a few local clients.
- Physical listener, reconnect, heap, and sustained-traffic validation on S3/P4
  are still required. Firmware builds run only on the user's explicit request.
- Host startup checks: `python3 tests/test_panel_mqtt.py`, after dependency
  resolution. They use the actual Mosquitto API header and mock Wi-Fi/tasks;
  they do not prove network interoperability or compile either firmware.

## Feature parity — December 10, 2026

- Desktop, Android, P4 and S3 share application features except for the
  external-only MQTT requirement on Android. Share GUI,
  MQTT configuration, HeishaMon processing, and future control logic; isolate
  platform lifecycle and hardware access. Both firmware targets now support OTA
  and rollback. Desktop uses the host network, not emulated Wi-Fi or firmware OTA.
- `main/panel_mqtt_broker.c` owns the shared broker configuration/run/stop API.
  The existing `main/panel_mqtt.c` is its FreeRTOS/Wi-Fi lifecycle adapter.
  Desktop's `panel_mqtt_desktop.c` runs the same broker in a pthread and joins it
  on normal exit, window close, SIGINT, or SIGTERM. No independent MQTT daemon
  or external broker is required. Failure to bind logs an error without closing
  the GUI. Only one instance can own desktop port 1884 on the same host.
- Desktop fetches the published `espressif/mosquitto` 2.0.20~9 archive with a
  pinned SHA-256. Its native CMake adapter reuses the upstream source list,
  excludes IDF's libc overrides, and substitutes a POSIX monotonic clock and
  explicit unsupported-TLS functions (all targets currently use plain TCP).
  Native per-source symbol renames preserve upstream auth/deferred-mux wrappers
  without GNU ld --wrap, allowing the same design on Linux and macOS. Sources
  and licenses in fetched/managed components are not edited.
- Test real desktop routing/lifecycle with `python3 tests/test_desktop_mqtt.py`
  after building desktop and installing `paho-mqtt==2.1.0` in a test environment.
  Tests require a free local port 1884 and use SDL dummy video. They cover both
  display sizes, QoS 0/1, wildcard subscriptions, binary and retained payloads,
  Last Will, shutdown with live clients, occupied-port failure, and screenshot
  shutdown. These checks do not replace physical board validation.

## HeishaMon test publisher — December 10, 2026

- `scripts/heishamon_simulator.py` publishes retained sensor strings on official
  `panasonic_heat_pump/main/*` topics, with configurable host, port, prefix,
  interval, count/once, and heating/DHW/standby modes. `--dry-run` needs no Paho.
- It models a fictional one-zone, water-controlled, weather-compensated system
  with a DHW tank and legacy `main/*` power readings in watts (200 W steps).
  Do not treat its values or configuration as the user's actual installation.
  No extra-data-block topics, invented COP topic, or control commands are sent.
- Availability uses retained Online/Offline on `LWT`; normal exit publishes
  Offline and abrupt disconnect relies on the broker's Last Will. Dependencies
  are pinned in `scripts/requirements.txt`. Keep `.venv/` out of Git.
- Desktop MQTT integration tests also execute all three simulator modes, check
  retained readings/status and verify Last Will after killing the simulator.
- If the user already has desktop listening on port 1884, use
  `HEISHA_TEST_MQTT_EXTERNAL=1` for the desktop test script. It runs only the
  simulator tests on unique prefixes and does not stop or restart that broker.

- Simulator connection failures and rejected connections must not terminate the
  publisher. Paho retries with 1–30 second backoff; the main loop waits until
  connected or explicitly stopped. Retry interrupted snapshots without advancing
  `--count`, and remain responsive to SIGINT/SIGTERM while disconnected.
- `tests/test_simulator_reconnect.py` uses a tiny native harness for the already
  built desktop Mosquitto library on an ephemeral port. It tests rejection then
  acceptance, broker absence beyond ten seconds, broker restart, and stopping
  while disconnected, without touching an existing listener or building firmware.

## Live HeishaMon readings — December 10, 2026

- `main/panel_heishamon.c` is a bounded, shared current-value model. Its exact
  topic/payload parser accepts only configured-prefix sensor/status topics and
  validates decimal values, ranges, enums and fault strings. No JSON, commands,
  or MQTT protocol implementation was added. Binary/NUL, overlong, non-finite,
  and invalid payloads invalidate their reading rather than preserving old data.
- `panel_mqtt_broker.c` calls the model from the public incoming-message callback.
  A shared pthread mutex serializes model updates and snapshot reads on all
  targets; no LVGL call is made from the MQTT worker. `panel_time.h` supplies
  monotonic milliseconds (ESP timer or POSIX clock). IDF requires pthread.
- The GUI refreshes snapshots once per second, including temperatures, targets,
  outdoor/flow/COP, compressor/power, operating state and fault code. CV means
  water flow temperature. Prefer Z1 water target; only fall back to main target
  when the three-way valve confirms space operation. Never reinterpret a curve
  correction or room target as a flow target.
- Prefix defaults to `panasonic_heat_pump`; per-reading expiry defaults to 360 s,
  longer than HeishaMon's default 300 s full-data republish interval. Firmware
  uses Kconfig HEISHA_HEISHAMON_PREFIX / HEISHA_HEISHAMON_STALE_SECONDS;
  desktop has --prefix / --stale-seconds. Settings UI remains a placeholder.
- Explicit incoming Offline invalidates readings; subsequent Online alone does
  not restore them. The broker port's public message callback skips generated
  Last Wills, so unexpected publisher loss is detected by expiry. No local
  subscriber/retained-state replay has been added. Broker exit invalidates state.
- COP selects heating/cooling/DHW power by reported mode and valve. Once any
  extra power topic is observed, never fall back to or combine legacy power.
  Require valid fresh power, a running compressor/power state, known non-defrost
  state, input >0, output >0, and power readings from the current mode/valve
  cycle. Allow a 2 s publication burst when checking transitions. Otherwise
  display unknown. This is instantaneous COP, not averaging or history.
- Test model parsing, timestamps, COP, concurrency with tests/test_heishamon.py;
  broker callback wiring with tests/test_panel_mqtt.py; and real LVGL updates,
  faults, Offline and settings in both sizes with tests/test_heishamon_gui.py.
  These are host tests, not firmware builds or physical-board validation.

## MQTT console logging

- The shared broker callback logs every incoming PUBLISH before prefix filtering,
  with escaped client/topic/payload, QoS, retain and original byte length.
  CONNECT callbacks accept anonymous clients and log only their client ID.
- Desktop logs to stderr; firmware uses ESP_LOGI with tag panel_mqtt. Logging
  uses bounded stack buffers: 128 payload bytes, 128 topic bytes, 64 client bytes,
  expanded at most fourfold for escaping. Truncation is explicitly marked.
  Never treat payloads as NUL-terminated strings or log credentials.
- This is console diagnostics, not disk/SD history or every MQTT control packet.
  Upstream's callback still omits broker-generated Wills. Existing broker logs
  report disconnects. Host callback tests cover binary payloads and truncation.

## Current counters and diagnostic details — December 10, 2026

- No history is wanted at this stage (reconfirmed explicitly). Keep only latest
  values in RAM. Read Operations_Hours, Operations_Counter and Room/DHW heater
  operation hours directly; do not increment, integrate, aggregate, or persist
  them. No energy counters were present in the user's capture; do not invent any.
- Counters use a separate validated uint32_t type, preserving exact integers,
  reported resets, real zero values, and per-value expiry/Offline invalidation.
- The list button beside Settings opens a live, scrollable details screen shared
  across targets: counters, return/delta T, pressure, controller sensor, control
  mode, curve shift and power source. It adds no SD/database/history facility.
- Controller sensor is explicitly Room_Thermostat_Temp, not confirmed room
  control. Do not map Z1_Temp to room temperature (51 °C in the actual capture).
  Curve correction requires Heating_Mode=0 and request in [-5,+5]; mode=1 is
  direct water control. Sensor sentinel values must remain unknown.
- Extra power blocks take precedence once actually observed and suppress legacy
  power readings. A legacy -200 is invalid, but an unsupported cooling channel
  alone must not falsely identify an extra-data model. Expose power source in
  details. COP may use on-change readings with different timestamps if both are
  fresh. On actual mode/valve change, exclude earlier-cycle power values, allowing
  2 s for one decoded publication burst. There is no power integration/history.

## Local web graphs — December 20, 2026

- Serve graphs at / and firmware installation at /update. Keep the existing
  status and upload endpoints. Every physical panel samples its own validated
  HeishaMon snapshot at most once per UTC minute after clock synchronization.
  Graphs must never supply feedback to control or publish telemetry.
  Expand one or all graphs inside the web page. Leave browser fullscreen
  under user control. Never call requestFullscreen or exitFullscreen.
- Both profiles dedicate the storage partition to a raw ring. The SPIFFS
  subtype identifies the reserved space. Never mount or format it as a
  filesystem. Each 4096-byte sector holds a header and 102 readings. Fill
  all available sectors before recycling the oldest. Skip foreign sectors.
  X-History-Capacity reports usable minute slots. Offline minutes
  consume no slots. Each 40-byte record has a UTC
  minute, 16 little-endian uint16 values and CRC32. Keep the graphs.html
  decoder and panel_history.c in sync. Missing data must stay unknown.
  Hot water uses the shared panel tank goal, including schedules. Store it
  in whole degrees. Never plot the pump's TOP9 as the panel target.
  Word 3 bit 15 marks extended rows except 0xffff. Bits 0–5 hold the tank
  target minus 40 and bits 6–14 hold the effective room target in tenths.
  For the internal thermostat only, word 5 bit 15 marks packed readings
  except 0xffff. Bits 10–14 store TOP27 in whole °C (31 unknown), bits
  0–9 store TOP33 in tenths of °C plus 200. Preserve legacy TOP27 decoding.
  In extended rows word 9 packs compressor Hz and RSSI + 128. Word 12 packs
  centibar (10 bits), Curve Auto, CV warm-up and TOP4 (4 bits). Word 13
  stores room hundredths + 5000 and defrost in the top two bits. Word 14
  stores humidity and battery (7 bits each), then the two valve bits.
  All ones within a field means unknown. RSSI requires valid humidity.
  Only fresh local Bluetooth observations supply the selected meter details.
  Store the validated panel COP only when cop_known is true. In word 15
  bit 15 marks a combined value, bits 12–13 encode heating mode (2 unknown)
  and bits 0–11 encode COP in hundredths. Check UINT16_MAX first.
  Recover the oldest and newest valid headers independently on startup to
  tolerate a reset between erasing the oldest sector and writing its header.
- Run tests/test_history.py for simulated flash, rollover and corrupt rows.
  Run tests/test_graphs.cjs with Node, playwright-core and Chrome for browser
  navigation, clock changes, zoom, mobile layout and the update link.

## S3 OTA layout — December 20, 2026

- Keep two 5 MiB OTA slots at 0x20000 and 0x520000. Reserve the remaining
  5.875 MiB for graph history at 0xa20000 through the end of the 16 MiB flash.
  Preserve NVS at 0x9000, PHY at 0xf000 and 8 KiB otadata at 0x10000.
  There is no factory slot.
- Both IDF targets include the shared HTTP upload page, upload flow and startup
  confirmation supervisor. HEISHA_OTA_ENABLED selects bootloader rollback on
  both targets, including existing local sdkconfig files. OTA remains password
  free. Header validation checks the target-specific chip ID and project name;
  status reports the correct application filename and exact slot capacity.
- The first USB installation writes the bootloader, partition table, initial
  OTA selection data and application. Do not flash or
  erase a board without explicit authorization. The storage partition now holds the history ring.
- tools/upload.sh accepts an explicit p4/s3 profile; its original address-only form
  still selects P4. Never build inside tools/upload.sh, guess another profile, or
  automatically retry an upload after an uncertain result.
- The user explicitly requested the S3 validation build. It passed with IDF
  6.1.1: application 1,275,584 bytes; both generated application and bootloader
  configs have rollback enabled, HEISHA_OTA_ENABLED is active, and flash args
  include otadata at 0x10000 and application at 0x20000. No board was flashed;
  real Wi-Fi upload/rollback still need physical validation.
- Check layouts without compiling via tests/test_partitions.py (uses IDF's
  official CSV/binary parser). Upload flow host tests run with
  `HOST_CC=clang python3 tests/test_ota_upload.py` on this host because the default
  compiler's sanitizer runtime is unavailable; upload script tests use a local
  HTTP stub and verify profile selection, no build, no fallback and no retries.

## Session handoff — December 10, 2026

### Current repository and working preferences

- Latest implementation commit: `0dbdee9` (`feat: integrate HeishaMon MQTT
  telemetry and enable S3 OTA`); previous desktop/UI commit: `2cabe54`.
  Neither commit was pushed in this session. The working tree was clean before
  this handoff note. Do not infer that the user flashed any generated image.
- The user communicates in Dutch; all repository content/UI/logs remain English.
  Work autonomously within the requested scope. Do not start firmware builds
  automatically; desktop builds after relevant changes are allowed. The S3 OTA
  build was explicitly requested and passed, as recorded above.
- Feature parity is required across desktop/P4/S3 for application behavior.
  Firmware OTA is now enabled on both boards; desktop uses native networking.
  Local graphs use HeishaMon readings only. No SD logging or energy integration.
  Lifetime counters are read-only totals received from the pump, not accumulated
  locally. MQTT and OTA authentication are currently disabled by explicit request.
- The custom thermostat currently monitors only. It sends no heat pump commands.
  Settings are still a placeholder; future controls must validate supported
  meanings against this installation and confirm changes through fresh feedback.

### Real HeishaMon capture (not simulator data)

- At the user's request, desktop ran from **16:29:41 to 16:39:51 CET** on
  December 10, 2026 and shut down normally (result 0) after 610 seconds.
- Local capture: `build/logs/desktop-mqtt-20261210-162941.log` (1,112 lines,
  182 distinct published topics). This is an ignored local build artifact, not
  available from a fresh checkout. Preserve it if present; it was explicitly
  requested as a diagnostic capture, not an ongoing history feature.
- MQTT client `HeishaMon` connected from `192.168.8.223`, using prefix
  `panasonic_heat_pump`. Do not assume its DHCP address is permanent.
- Latest received observations (not necessarily simultaneous):
  - Main outlet 51 °C, inlet 47.25 °C; difference 3.75 K.
  - Tank 52 °C, tank target 55 °C; outdoor 10 °C.
  - Flow 9.80 l/min, water pressure 1.66 bar, compressor 35 Hz.
  - Extra DHW electrical/thermal power 1,256/2,556 W (indicative instantaneous
    ratio about 2.0, not an average or a synchronized performance measurement).
  - Operations_Hours 622; Operations_Counter 445; room/DHW heater hours both 0.
  - Error `No error`; Defrosting_State 0; Heatpump_State 1.
- Actual `extra/*_Power_*_Extra` topics are present. Legacy main heating/cooling/
  DHW power topics report -200 and must not be used. No energy-total topics were
  present in this capture; do not infer energy counters from instantaneous power.
- Unused sensor fields reported 127, -128 or -78. In particular,
  Second_Room_Thermostat_Temp alternated between invalid 127 and -128. Z1_Temp
  rose from 45 to 51 °C; do not label it as room temperature.
- `stats` payloads are 281–282 bytes and were truncated by the 128-byte console
  preview. The log does not contain a complete stats JSON object; do not try to
  recover missing fields from it. Live callbacks still receive the full payload.

### Heating strategy: confirmed versus unknown

The user's latest question was whether the pump uses a room thermostat or an
offset. The answer is **weather compensation with zone-1 offset -5 is confirmed;
room thermostat involvement is not determined**. These are separate settings,
not mutually exclusive alternatives.

Confirmed in two full-data publications:

| Topic (under `panasonic_heat_pump/main/`) | Value | Interpretation |
| --- | --- | --- |
| `Heating_Mode` | `0` | Weather-compensated heating curve |
| `Z1_Heat_Request_Temp` | `-5` | Zone-1 curve correction -5 K, not a room setpoint |
| `Z1_Water_Target_Temp` | `26` | Reported zone-1 target water temperature, °C |
| `Zones_State` | `0` | Zone 1 selected |
| `Z1_Active` / `Z2_Active` | `1` / `0` | Zone 1 active, zone 2 inactive |
| `Operating_Mode_State` | `4` | Heating + DHW enabled |
| `ThreeWay_Valve_State` | `1` | DHW routing during the capture |
| `External_Control` / `External_Heat_Cool_Control` | `0` / `0` | Reported external-control flags; not proof of room sensor selection |

- `Room_Thermostat_Temp` was 19–20 °C. Receiving that reading does **not** prove
  the controller uses it to regulate room temperature. The UI therefore calls
  it **Controller sensor** rather than a confirmed room-control temperature.
- `Z1_Sensor_Settings` and `Z2_Sensor_Settings` were **absent**, not zero. To
  establish room thermostat involvement, obtain the configured zone sensor type:
  `0` = water, `1` = external thermostat, `2` = internal thermostat,
  `3` = thermistor. Verify the actual installation/control configuration too.
- `Main_Target_Temp` was 75 °C while the three-way valve indicated DHW. Do not
  present that as the CV zone target or a room setpoint; Z1_Water_Target_Temp
  supplied the distinct 26 °C zone value.
- The exact physical Aquarea model and HeishaMon firmware version remain
  unconfirmed. A raw Heat_Pump_Model value was published, but has not been
  decoded/validated against the physical model. Do not silently assume one.
- Topic meanings were checked against the official HeishaMon MQTT reference:
  https://github.com/Egyras/HeishaMon/blob/master/MQTT-Topics.md
  The adjacent `../HeishaMon` checkout also contains the topic definitions and
  decoders, but may be absent on another machine.

### Validation and useful next steps

- Desktop broker/data/UI integration has passed native tests, including both
  screen sizes, invalid/stale/offline values, exact counters, extra-versus-legacy
  power, on-change COP, settings/details navigation, and simulator reconnects.
- S3 firmware with the latest OTA layout compiled successfully: 1,275,584 bytes
  in each 7,798,784-byte slot. Compiled image chip ID is 0x9 (S3), appended hash
  enabled. OTA/HTTP/rollback functions are linked; generated bootloader and app
  configurations enable rollback. P4 was not rebuilt for this latest OTA change.
  No firmware was flashed or physically tested by this agent.
- The first installation requires USB.
  Physical display/touch, networking, upload, restart and rollback still require
  board validation. Do not flash/erase/change eFuses without explicit instruction.
- For a follow-up on room regulation, first obtain Z1_Sensor_Settings and the
  actual control configuration. Do not implement room-temperature controls from
  the existing capture alone. Offset -5 is already the lower agreed curve-shift
  limit; it is a reported setting, not a request to change it.

## Desktop MQTT listener — December 11, 2026

- Desktop listens on port 1884 by default; firmware keeps port 1883.
- Desktop MQTT tests use port 1884, including external-broker mode.

## MQTT forwarding removed — December 11, 2026

- At the user's request, desktop MQTT forwarding has been removed completely, including its command-line options, outgoing client library and dedicated tests.
- Preserve the local MQTT broker; desktop listens on 1884 and firmware on 1883.

## Review fixes — December 11, 2026

- Firmware NVS address loading validates the returned length, final terminator,
  embedded NULs and line breaks before normalization. Run
  `python3 tests/test_settings_esp.py` for host stub coverage of the actual adapter;
  this does not build firmware or validate NVS on a board.
- Unsupported HTTP responses obey the same availability-generation guard as
  successful readings, so an old 404 cannot suppress reads after a newer Online.
- Reinitializing the GUI replaces its screen-deletion callback instead of
  accumulating callbacks. The unused legacy P4 `component.mk` was removed;
  both profiles use the shared CMake application registration.
- Linux honors an absolute `XDG_CONFIG_HOME` even when `HOME` is unset; only
  the fallback path requires `HOME`. Settings tests cover save and reload here.

## External room temperature — December 11, 2026

- Settings discovers up to 16 ordinary `sensors/+/temperature` topics from incoming
  publications on the panel's own MQTT broker. Only one nonempty location level
  matches. Choose a topic or None, then Save. A saved topic stays selectable even
  before its publisher reconnects. Discovery updates while Settings is open.
- The shared mutex-protected current-value model accepts finite decimal room
  temperatures from -50 to +60 °C. Invalid, empty or binary readings invalidate
  the value. Ordinary room readings have no time expiry because sensors
  may publish only when their temperature changes. Broker loss invalidates MQTT
  readings; HeishaMon Offline does not. Room data does not mark pump feedback live.
- The home screen displays the chosen external measurement as `Room ... °C`;
  it does not change CV meanings, pump settings or send commands. No fallback to
  the Panasonic controller sensor is implied by an unavailable external reading.
- Persist only the selected topic: NVS `room_sensor` on firmware and an atomic
  private `settings.conf.room` companion on desktop (also follows the isolated
  `HEISHA_SETTINGS_FILE` override). Never persist temperatures or discovery data.
- Host model, settings, NVS adapter, callback and both-size GUI tests cover this
  feature. Firmware compilation and physical validation were not requested.

## Settings layout and leaving with changes — December 11, 2026

- Settings places Reload readings with the HeishaMon address and keeps the
  shared Save / Back to home actions below all fields. Reload refreshes readings
  for the saved address and does not discard edits.
- Back compares the edited address and selected room topic with saved settings.
  Unsaved changes offer Save and leave, Discard changes, or Keep editing.
  Invalid inputs or storage failures keep Settings open. Reverted edits and
  newly discovered topics alone do not trigger the question.
- Both-size desktop GUI tests cover saving both fields, each confirmation path,
  sensor-only edits, discarded drafts, reverted edits, and invalid save attempts.

## Room sensor in CV — December 11, 2026

- A selected external room sensor supplies the CV main readout, labelled ROOM
  and Room temperature, with flow below and Water target explicitly labelled.
  Missing/invalid room feedback stays unknown rather than falling back to flow.
  The correction bounds are hidden in room display mode. Without a selected room
  sensor, the existing flow/curve display applies. This changes presentation only;
  it does not switch pump control modes or add room-temperature commands.

## Expanded CV and local room target — December 11, 2026

- Tapping CV opens a larger view that covers the dashboard and tank. It keeps
  the live CV readout and flow temperature, and offers a local room target in
  half-degree steps from 5 to 35 °C, Save and Back. These are local preference
  bounds, not retrieved or asserted heat-pump command limits.
- A previously unset target starts as an unsaved 20 °C proposal. Only Save
  persists it and immediately returns to the dashboard on success; a failed save
  keeps the view open. Returning with changes offers save/discard/continue editing.
  The target is a local preference only; no pump commands or control loop exist.
- Persist integer tenths via NVS room_target or the atomic desktop .target
  settings companion. Loaded values must be valid half-degree steps in range;
  a missing or malformed target stays unset. No measurements/history are saved.

## CV shows room temperatures only — December 11, 2026

- Latest user decision supersedes flow/curve presentation in CV: both compact
  and expanded CV show only the selected external room temperature and the saved
  local room target. No sensor means unknown; no water-temperature fallback.
- Flow and reported water target moved to the scrollable heat-pump details.
  The tank retains its own water temperatures. Internal readings, curve feedback,
  pump control strategy and MQTT/HTTP processing remain unchanged.

## Room target listen topic — December 11, 2026

- Settings separately discovers up to 16 `sensors/+/target_temperature`
  topics received by the panel broker. Save persists the selected listen topic
  or None (NVS target_topic; desktop atomic .listen companion). Unsaved topic
  choices participate in the leave-confirmation dialog.
- Incoming selected targets accept decimal Celsius in [5,35] at 0.1 °C precision,
  without expiry. They update compact CV and a clean expanded editor. An unsaved
  edit stays intact and reports an external change; the dashboard still follows
  the incoming value. Local Save replaces the active target until a new message.
- Invalid selected payloads invalidate the active reading. A transport loss
  preserves the selected target. None uses the saved local target.
- This is receive-only and adds no outgoing MQTT or heat-pump command. On a
  new broker process, publishers must publish again (normally with retain);
  discovery follows incoming publications and does not query another broker.
- Local target storage accepts integer tenths; +/- still changes by 0.5 °C.
  Host model, callback, settings persistence and both-size GUI tests cover it.

## Immediate CV target adjustments — December 11, 2026

- The expanded CV view applies and persists each +/- adjustment immediately,
  updating both views. Save and the CV leave-confirmation dialog are removed;
  Back closes directly. Storage failures show an error and retain the active value.
- Incoming values on the selected room-target listen topic continue to update
  the expanded view, including after a local adjustment. Each click uses the
  latest received target. The target remains a local preference; no outgoing
  MQTT or heat-pump command was added. Settings keeps its existing Save workflow.
- Expanded CV uses the compact CV's room-temperature subtitle, reading, unit,
  operating status and target, with matching ring styling, range, value and
  unknown-state visibility. It does not introduce additional measurements.

## CV controls and matching left card — December 11, 2026

- Use Panasonic names: Comfort / Efficiency (Heating_Control TOP139), Powerful
  (TOP17: Off or 30/60/90 minutes), Quiet (TOP18: Off or levels 1/2/3). Do not
  invent Eco temperature presets. These are separate settings, not exclusive modes.
- Space heating On/Off switches Heat+DHW (4) and DHW-only (3), preserving tank
  operation. Disable it in other operating modes instead of changing cooling,
  auto, zones or the whole heat pump implicitly. Curve shift uses -5..+5 K only
  with confirmed water sensor and weather compensation. The room target retains
  its existing local-preference meaning; it does not regulate the heat pump.
- The user now explicitly requests pump controls, superseding the read-only
  restriction for these actions. Use the documented HeishaMon HTTP command API
  from the existing background worker, keeping network operations off the GUI.
  Commands use the saved HeishaMon address and are not MQTT publications.
- Permit one explicit request at a time, require fresh MQTT connectivity and
  valid supported feedback, bound command values, and never retry or persist
  commands. New host/availability generations cancel pending requests. Sending
  or HTTP 200 is not confirmation: require newer matching MQTT feedback for the
  affected parameter, with a 15-second confirmation deadline. Cached HTTP JSON
  cannot confirm a write. No command runs on startup/reconnect/reload.
- The canonical model includes these three additional readings in the normal
  bulk/missing/stale HTTP refresh. Command HTTP responses do not mark the HTTP
  reading connection as healthy. Host tests use a local fake HeishaMon only;
  hardware command acceptance and firmware builds have not been validated.


## Fixed CV control layout — December 11, 2026

- The latest layout request supersedes matching the dashboard widget and the
  scrollable right column. Expanded CV uses a fixed square layout: room readout
  and target/heating controls above, Powerful and Quiet below, then curve shift.
  Every control stays visible at 720 and 480 px; no CV container scrolls.
- Remove the duplicate page-level CV heading. Keep CV only inside the temperature
  card and use a muted Back text action. Preserve live data and command behavior.
- GUI tests check all clickable objects fit both the screen and their parent
  without scrolling, plus the shared live values. The HTTP test waits for a
  completed successful refresh before stopping its worker, rather than cancelling
  the refresh immediately after the sensor value has been committed.


## Target buttons beneath CV arcs — December 11, 2026

- Both dashboard CV and expanded CV place room-target minus/plus buttons below
  the arc ends. Expanded CV no longer repeats those buttons in the right column.
  Keep all zoom controls visible without scrolling at both display sizes.
- Both pairs use the same immediate local-target adjustment and latest live
  target. Dashboard button taps do not open zoom. Storage failures retain the
  active value and show an error; no heat-pump command semantics have changed.


## Local MQTT commands — December 11, 2026

- The latest user instruction supersedes HTTP commands. Remove every HTTP
  command path; preserve the existing JSON startup/Reload/missing/stale reads.
  Controls do not require a saved HTTP address or a running settings worker.
- `panel_control.c` owns the bounded current request, validation and confirmation.
  GUI requests are processed from the local broker thread through the pinned
  Mosquitto public publish API. Publish once to the configured prefix's
  `commands/Set...` topic, QoS 0, non-retained, without retries or persistence.
  Require newer matching MQTT feedback, with the existing 15-second deadline
  and availability-generation guard. Broker exit cancels the request.
- `panel_mqtt_tick.c` replaces the port's empty plugin tick hook through GNU
  wrapping on IDF and per-source symbol renames on desktop. Compile the pinned
  upstream `plugin_public.c` unchanged; rename its duplicate username accessor
  to preserve the port's existing definition. All broker API calls stay on the
  broker thread. Do not edit managed or downloaded dependency sources.
- The panel has no proxy/remote-broker awareness. An external bridge may route
  its locally published commands to HeishaMon; standalone direct connections
  use exactly the same application code. The local room target remains a local
  preference, with no pump command or temperature control loop added.
- Test real local command routing, prefixes, validation, fresh confirmation,
  timeout/no retries, Offline races, non-retention and MQTT 5 No Local with
  `python3 tests/test_panel_control.py` after building desktop and installing
  the pinned Paho test dependency. It uses an isolated port, fake pump feedback,
  and no HTTP adapter, proxy or real heat pump. Firmware builds remain opt-in.


## MQTT request cancellation fix — December 11, 2026

- Command requests use a separate MQTT generation, changed only by model/prefix
  configuration, explicit Offline or broker loss. Repeated LWT Online and HTTP
  host/reset operations must not cancel an otherwise valid MQTT request.
- Keep the existing availability revision for HTTP response race protection;
  its semantics remain unchanged. No extra parameter values are cached.
- Cancellation messages distinguish MQTT session changes, unavailable MQTT
  feedback and unavailable/changed control settings. Timeout still means no
  fresh confirmation; commands are never resent automatically.
- The real local broker control test reproduces repeated Online and HTTP reset
  during pending requests, then confirms them with new MQTT feedback. Explicit
  Offline/Online races must still cancel. No live pump commands are used.


## MQTT code review — December 11, 2026

- A request for an already active, fresh supported setting is now a no-op:
  report "Already set; no command sent" instead of publishing and waiting for
  an on-change reading that may never arrive. All real changes still require
  fresh matching feedback. Tests verify no MQTT publication for active settings.
- Outgoing command diagnostics now use the same bounded escaping as incoming
  publications. The panel has no receive-to-publish relay or automatic command
  retry; simulator output is sensor/status only, not a command echo.
- The separate homey-graphs proxy review found/rejected duplicate target routes,
  and documented remaining retained-command replay and MQTT 3 fallback risks.
  The normal distinct MQTT 5 topology passed routing tests, including both
  destinations together. Do not infer this validates arbitrary proxy topology.


## Room-temperature inputs

- The selected external room sensor and the exact same effective target shown
  by the GUI feed a compact atomic model snapshot. Restore the saved local target
  into that model on settings load without overriding a selected MQTT target.
  MQTT target feedback and local edits retain their previous precedence.
  Persist the local and selected MQTT targets separately. Never persist the
  measured room temperature or control history.
- Only automatic curve shift and the independent Powerful rules use room
  demand. Only Auto may switch CV based on the room margin.
  Do not build firmware, restart the user's app or send live pump commands unless
  requested. This feature has no physical-board or real-pump validation yet.


## Curve-shift edits during requests — December 11, 2026

- Curve +/- remains usable while a request is pending, subject to valid water/
  weather-compensation feedback and the documented -5/+5 K bounds. Snapshot
  curve_target exposes the last requested editor value; relative clicks are
  accumulated atomically against it rather than stale received feedback.
- Keep one latest pending curve edit in RAM. The first idle edit queues normally;
  subsequent edits settle for 400 ms. Send the final value once, including when
  it equals older received feedback or the user returns to the initial value.
  A settled curve edit supersedes an older pending curve request, and only newer
  matching feedback can confirm the final request. Other commands finish before
  the buffered final curve value is queued. Every follow-up requires a new user
  edit; feedback alone never creates repeat commands.
- UI shows the received curve and `set` target separately. Old/intermediate
  feedback cannot overwrite the editor or confirm the final value. Bounds use
  the editor value, so only the relevant boundary button becomes disabled.
- Broker stop, MQTT generation changes and unsupported control modes discard
  pending edits. Never persist or replay the buffer after reconnection.
- The isolated real-broker test covers accumulated bursts, late feedback, final
  superseding without prior confirmation, returning to the original value,
  buffering during another action, bounds and Offline cancellation. Both-size
  GUI tests cover enabled buttons while busy and requested-value rendering.


## Shared room target topic — December 11, 2026

- Settings now labels the field Room target topic, dropping Listen. Preserve
  existing target_topic NVS and desktop .listen storage for compatibility.
- Successful local room-target saves stage one latest outbound state value on
  the selected sensors/+/target_temperature topic. None uses the shared room_target.
  The broker thread publishes decimal Celsius with QoS 0 and retain=true.
  If the transport rejects a publication, retry the latest pending target
  after five seconds. Clear only the matching topic and value on success.
  Pump commands remain non-retained and do not use this retry path.
- The model owns the pending local edit and updates its target discovery value.
  Incoming target publications never stage outbound state, and a newer incoming
  live value cancels an unsent local edit. Topic changes discard pending
  sensor publications. Keep the latest explicit edit in RAM across failed
  reconnects. Ignore retained sensor replay while the edit is pending or
  already published in the same session. With no pending edit, a fresh
  connection accepts the broker's retained value as usual. The master fills
  missing retained values.
  The panel saves the latest valid selected target without keeping history.
  Internal broker retained state lives in RAM.
- The original homey-graphs bridges used thermostat/+/target_temperature.
  External bridges must now use sensors/+/target_temperature.
  Per-destination TARGETS flags default to the corresponding COMMANDS flag, with
  an explicit override available. The panel still only knows its local broker.
- Model and real local-broker tests cover local publication, decimal precision,
  retained replay for new subscribers, coalescing, topic changes, incoming-value
  precedence, Offline cleanup and absence of MQTT echoes. Proxy tests cover both
  panel targets and propagation to the central broker without a loop. Existing
  services are not restarted automatically.

## Internal or external MQTT — December 12, 2026

- Settings > MQTT chooses the internal listener or an external plain-TCP broker.
  External mode requires a validated hostname/IP with optional port (default
  1883). Save persists one mode/address record (.mqtt on desktop, mqtt in NVS).
  A corrupt record leaves MQTT disabled in external mode until repaired; never
  silently enable the internal listener. Missing configuration defaults internal.
- panel_mqtt_service.c owns serialized runtime switching. Join the old broker
  before starting the external client, and destroy that client before returning
  to internal mode. Normal stops permit later broker restart; initialization
  failures still require an application restart before retrying that listener.
  No existing service or application is restarted to deploy source changes.
- Desktop uses a private, hidden-symbol libmosquitto client from the same pinned
  archive as the broker. Keep it isolated: client and broker have overlapping
  symbols and incompatible struct layouts. P4/S3 use espressif/mqtt 1.1.0;
  dependency locks were regenerated by IDF reconfigure, without firmware builds.
- External subscriptions cover configured-prefix main/#, extra/# and LWT plus
  sensors/+/temperature and sensors/+/target_temperature. It is a client,
  never a bridge. Both transports use the existing shared model and controller.
  Fresh feedback requirements, command QoS 0/retain=false and retained explicit
  room target edits remain unchanged. No received value is echoed.
- A settings revision gates outgoing publications and invalidates MQTT data on
  mode/address changes. External loss destroys the client and queued packets;
  reconnect uses a new clean session with 1–30 s backoff. Controls become
  available only after all six subscriptions succeed. ESP fragmented input is
  bounded and oversized readings become unknown. Network and GUI threads stay
  separate. macOS .local resolution uses native Bonjour with a bounded wait.
- tests/test_mqtt_service.py uses isolated real brokers to check listener closure,
  repeated mode changes, external command confirmation, retained room targets,
  receiving retained sensors/targets without echo, saved startup and reconnect.
  tests/test_mqtt_client_esp.py checks the firmware adapter with host stubs and
  sanitizers. Settings and GUI tests cover validation, persistence, discarding
  changes and both display sizes. Hardware validation is still required.

## External MQTT retained startup fix — December 12, 2026

- A real log showed repeated retained snapshots and five connection attempts,
  with no outgoing commands or targets. The desktop client reads QoS 0 packets
  individually; the service's extra 50 ms sleep per packet let retained main/#
  messages delay later SUBACKs beyond the five-second startup deadline.
- Remove that per-packet sleep. Desktop poll already waits when idle; the ESP
  adapter now yields its service worker inside poll while ESP-MQTT receives on
  its own task. Preserve connection deadlines, cancellation and backoff.
- Incoming logs say RX PUBLISH; outgoing logs say TX COMMAND / TX TARGET.
  tests/test_mqtt_service.py reproduces the old timeout using 300 retained topics
  and now verifies one successful subscription sequence without reconnection or
  unintended commands. No existing application or service was restarted.

## CV master among panels — December 12, 2026

- Desktop `--no-master` is a process-local launch option. Keep normal
  presence and telemetry, but claim only after seven seconds without a
  live peer presence or owner heartbeat on the same prefix. Repeat discovery
  on reconnect. Yield immediately and discard queued CV commands on peer
  arrival. Two such desktops remain followers while they see each other.
  Test with tests/test_master.py and tests/test_desktop_mqtt.py.

- Cooperating panels must use the same actual MQTT broker and HeishaMon prefix.
  One panel may host that broker with the others connected as external clients.
  Separate internal brokers connected through forwarding do not share ownership
  sessions. The panel remains unaware of proxy configuration.
- panel_master.c generates a random 128-bit boot ID in RAM. A new boot or explicit
  broker/mode change claims CV ownership; an ordinary reconnect does not preempt
  a healthy peer. Retained heisha_panel/<prefix>/cv_master payloads are strictly
  bounded online/offline records containing that ID, with a 2 s heartbeat.
- A separate clean-session MQTT client uses the fixed hp-cv-<prefix-hash> client
  ID. Broker session takeover closes the preceding owner's socket. Only that
  connection sends SetOperationMode for CV, QoS 0 and retain=false. The ordinary
  telemetry client continues handling all other UI commands and room targets.
  Retained announcements alone never grant command authority. The initial online
  announcement needs PUBACK before enabling CV switching.
- Do not automatically reconnect a displaced ownership client. Followers wait
  12 s plus 0–3 s boot-specific jitter after the last owner heartbeat before
  attempting failover. Queue only one CV request, clear it on loss, and destroy
  the old client/outbox. No queued CV command is replayed after a takeover.
- Both automatic curve shift and manual CV On/Off require master authority.
  Other UI controls remain usable on followers. Losing authority cancels pending
  CV requests. Gaining it permits a fresh room-demand evaluation. The master
  has orange details and settings icons.
- External telemetry has a sixth subscription for coordination. Internal mode
  waits for its listener's first working tick before claiming via loopback.
  Native clients keep separate globals and hidden libmosquitto symbols; firmware
  uses a second ESP-MQTT client with automatic reconnection disabled and a Will.
- tests/test_master.py checks claims, reconnects, validation and cancellation with
  a fake clock and sanitizers. Real-broker service tests run multiple isolated
  panels: latest join takeover, follower UI, master-only automatic commands,
  failover, and using a panel's internal broker as the shared server. GUI tests
  check role-based button gating and icon colors at both sizes. No real heat-pump
  command, application restart, firmware build or hardware upload was performed.

## Master/MQTT review follow-up — December 12, 2026

- CV dispatch carries the controller's original deadline and MQTT generation.
  Recheck expiry, fresh MQTT, the same session and the same ownership generation
  immediately before dispatch, including after a blocking heartbeat publication.
  Discard an obsolete queued command without replaying it on a later session.
- Allow only one unacknowledged ownership announcement/heartbeat. Both adapters
  relinquish authority if PUBACK is absent for five seconds, bounding the native
  client's queue as well as firmware outbox use. ESP records received ACK IDs
  independently of publish() returning its ID, handling an early-ACK race.
- Consume the new-panel claim only after the broker accepts CONNECT. An initial
  TCP failure retries promptly; a genuinely displaced owner still waits for
  missing peer heartbeats. Stopping clears a stale self-owner display record.
- Removed redundant master shutdown on service initialization, an unused include
  and a redundant condition, and corrected the broker retry comment.
- Expanded real-broker tests to four panels with stable failover among survivors,
  selectively dropped ownership replies with telemetry still connected, and a
  normal data reconnect while a newer master remains healthy. Unit/sanitizer
  cases cover expired/session-invalidated queued CV requests, a network call
  crossing the deadline, early PUBACK and bounded heartbeats. Desktop build,
  static analysis and host suites passed; no firmware/hardware validation ran.


## Independent tank regulation and function controls — December 12, 2026

- The latest correction supersedes all earlier CV/DHW workarounds: no five-minute
  timer, no measured-minus-one target and no tank preparation around CV changes.
  `Prevent unnecessary tank heating` remains default Off. Its On/Off buttons
  live in Tank details, styled like the CV controls; it is absent from Settings.
  Its `.dhw` / NVS `dhw_delay` storage key stays compatible.
- The persistent own tank UI goal never follows a HeishaMon target. Invalid or
  missing preference uses the explicit application default of 55 °C. Both +/-
  buttons work without MQTT, on followers and during pending commands, within
  40–75 °C. Settings persists `tank_target` in `.tank` / NVS.
- The resting operational target is UI goal plus the signed negative DHW delta.
  For 55 °C and -8 K this is 47 °C. At measured <= threshold, latch heating and
  follow changes to the current UI goal. Clamp commands to 40–75 °C while
  keeping the true threshold. Never use measured-minus-one.
- Finish a heating cycle only when TOP10 >= the current UI goal and tank heating
  has stopped in the same live snapshot. Require fresh TOP8 and TOP20. Accept
  compressor 0 Hz or the space valve position in a combined mode. Defrost,
  known faults and missing feedback cannot complete the cycle. A prior peak
  does not count if the temperature has since fallen below the goal.
- Observe the cycle on followers, during unrelated command waits and after short
  transport outages. On startup, wait for activity feedback before lowering the
  target, including when the measured temperature already exceeds the goal.
  Only the master sends autonomous targets. Require fresh usable inputs and fresh
  MQTT acknowledgement. Repeated unchanged failed targets are not retried.
- DHW is enabled only with power On and mode 3/4/5/6/8. Externally disabling DHW
  prevents all autonomous tank writes and must never cause DHW to be enabled.
  Keep UI edits available. Validate mode and power again before owned dispatch.
- Goals use retained `heisha_panel/<prefix>/tank_target`; native and ESP already
  subscribe to that namespace. Incoming goals do not echo; the settings worker
  persists them even with HTTP disabled. Only valid integer goals are accepted.
- Both CV and Tank open fixed control screens with power switches inside
  the upper right of their reading/arc cards. Back stays at the upper right of
  the screen. Remove all `/ Auto` UI suffixes.
  Tank retains +/- under its arc; both sizes use the same layout.
- Manual function switching preserves the other function. Both Off requires pump
  power Off. To enable one from both Off, confirm the required operation mode
  before SetHeatpump=1. CV uses mode 0/3/4 and the exclusive master connection;
  Tank toggles preserve heating/cooling/Auto and work on followers. Auto-Cool
  telemetry 7/8 maps to Auto wire commands 2/6 and canonical fresh confirmation.
- Function transactions cancel on unexpected source mode or power changes,
  transport loss or loss of required ownership.
  Tank target requests must not block an explicit CV function request.
- Autonomous tank and CV commands share the ownership socket; explicit Tank
  function commands use the selected ordinary MQTT transport. Every actual
  command is non-retained and requires fresh pump feedback. No HTTP writes.
- UI always shows its own goal; Details separately shows pump target and reheat
  delta. Tests cover true pointer taps, offline edits, both control screens,
  cycle latching, master/follower behavior and real-broker function commands.
  Desktop/host checks do not replace physical board/pump validation.

## Automatic settings persistence — December 12, 2026

- All panel settings save automatically. Topic dropdowns and the tank switch
  commit on value changes; text fields commit on defocus, Enter/keyboard Ready,
  or navigation. Do not reconnect or write storage on each text edit. Skip
  unchanged normalized host/MQTT configurations. Keyboard Cancel restores saved
  text. Invalid input preserves saved configuration and shows an error.
- MQTT mode changes apply immediately with a valid address. External without
  one prompts and keeps the active connection until editing finishes. Internal
  applies immediately. Save buttons and both unsaved-change dialogs are gone.
  Back/Reload/MQTT navigation commits a valid HTTP address before continuing.
- Defocus handlers ignore overlay deletion through separate closing guards.
  GUI tests cover immediate switch/topic persistence, text editing boundaries,
  validation, restart/reopen and both screen sizes.

## Tank target buttons — December 12, 2026

- The tank card shares the CV arc geometry and +/- placement. Each press changes
  the persistent own UI goal by 1 °C. These preferences can be edited offline;
  the active master applies them via MQTT. No HTTP command path exists.
- Rapid button presses update the shared tank goal. There is no separate
  queue for relative pump edits. Direct absolute tank requests still require
  fresh `DHW_Target_Temp` feedback. Never roll back the goal on a command
  timeout or incoming HeishaMon target change. Pump values stay in the shared
  live model.


## Consistent power switches and navigation — December 12, 2026

- Both home cards have compact power switches at their upper right. Their expanded
  CV/Tank screens use the same switch inside the upper right of the reading/arc card. Switches reflect confirmed actual
  function state through knob position and color. Wait for pump feedback before moving the knob.
- All secondary screens share one subtle Back button at the far upper right,
  including Settings, MQTT and diagnostic details. Power switches stay inside their
  reading cards; they are not part of the Back/navigation row. Remove the old bottom navigation buttons and left-side Back.
- Both home navigation icons turn orange for the master and white for followers.
  Keep role and owner-ID labels off the control and MQTT screens.
- Show the online count inside the settings button only above one. Every panel
  publishes its boot ID on heisha_panel/<prefix>/presence every two seconds
  without retain. Count this panel and up to 15 unique peers heard within seven
  seconds. Clear peers when the transport stops. Presence never grants control
  and must survive a change of master on the same connection.
- GUI tests use pointer taps on home/detail power controls and verify navigation
  positions in both display sizes without contacting a real heat pump.


## Target adjustment row — December 12, 2026

- Center the desired temperature between minus and plus on both home cards and
  both expanded reading cards. Remove the duplicate Room/Tank target captions,
  home footer/divider and expanded right-panel copies of the desired target.
- Keep received pump tank target and reheat threshold labelled separately in the
  Tank details; these are different values from the user's desired goal.
- Compact the home cards after removing the footer and keep the metric/status
  rows aligned below them. GUI tests verify target bounds between both buttons
  and exercise edits on both display sizes.
