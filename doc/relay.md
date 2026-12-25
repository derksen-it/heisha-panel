# Encrypted remote access

Desktop and ESP32-S3/P4 panels share CV and TANK readings with the Flutter
Android/iOS app and accept controls from paired phones. Remote access
defaults to disabled. The native Android tablet target does not include it.

The phone list shows the latest name reported by each paired device, **Paired**
for a phone without a name and **Not paired** for an empty slot. All paired phones can
control the panel, including phones paired before the update. Older profiles
load without re-pairing. The panel ignores legacy write flags and omits them
on the next save. Removing a phone revokes access and closes its sessions.
Keep pairing codes private.

## Pair a phone

1. On the panel, open **Settings → Remote access**.
2. Check the WSS base address (default `wss://relay.heishapanel.net`) and tap
   **Enable**. The panel generates a random 256-bit channel and device identity.
3. Tap **Pair phone**. If the clock is still synchronizing, pairing starts
   automatically when ready for up to two minutes. Tap **Cancel** to stop waiting. The dedicated screen shows the QR code
   only while the relay is connected. **Close** cancels the invitation.
   The invitation expires after five minutes or one successful handshake.
4. In the Flutter app, open Settings and scan the QR code. It includes the relay
   server, channel, panel public key and a one-time pairing secret.
   A successful handshake automatically grants control. The panel saves the
   phone before it sends readings and closes the QR screen automatically.

Up to three phones can be approved. Each has a separate persistent identity
and encrypted session; the panel uses one relay connection. Remove a phone on
the panel to revoke its access. Forgetting the connection on a phone deletes
its saved credentials but does not revoke the panel's allowlist entry.
Tap **Disable** to stop sharing immediately and keep the approved identities.
The status shows **Enabled** or **Disabled**. The same button switches to
**Enable** when disabled. This affects only the encrypted relay on
this panel. Local HTTP endpoints, including screenshots, remain available.

With no approved phones, **Enable** saves the profile and shows **Ready to
pair** after clock synchronization. No relay socket opens until **Pair phone** is requested. The network
worker stops after the last phone is removed or an unused invitation expires,
unless another pairing is in progress. A paired phone that is
temporarily offline can still reconnect.

On ESP32, `GET /api/status` includes a `remote` object with `enabled`,
`connected`, `paired` (number of approved phones) and `sessions` (active
sessions). It contains no channel, identity or invitation data.

The URL must be a WSS base address without a path, trailing slash, user
information, query or fragment; an optional TCP port is accepted. Existing
plaintext `--relay-config` and hardcoded mobile channel configuration have been
replaced by Settings pairing. Do not copy the former development JSON into
mobile code.

## Implementation and storage

Both ends use the maintained ESPHome Noise-C 0.1.32 implementation and
libsodium 1.10021.12, pinned by the builds. Pairing uses
`Noise_XXpsk3_25519_ChaChaPoly_SHA256`, with the QR secret and pinned panel public
key; reconnect uses `Noise_IK_25519_ChaChaPoly_SHA256` and the panel's approved
phone public keys. Noise-C manages key derivation, transport keys and nonces.
The session identifier is bound into the handshake prologue. A reconnect uses
fresh session state; a phone's previous session is replaced after authentication.
There is no plaintext compatibility mode.

WSS certificates are verified independently of end-to-end encryption. The relay
routes binary messages and can observe channel use, connection timing and
message sizes, but it does not receive telemetry plaintext or session keys.
Messages have a 20-byte version/type/session header and a bounded Noise payload.
Encrypted payloads carry readiness, full snapshots, phone keepalives, control
requests and replies. Malformed phone messages terminate the session. Handshakes
and inactive sessions have bounded lifetimes.

The panel's local profile contains its server, channel, private identity and
three approved phone public keys. It is stored under NVS namespace
`panel_settings`, key `relay`, on ESP32 and in the private `.remote` settings
sidecar on desktop (owner-only permissions). It is never MQTT synchronized.
The phone stores its identity and connection in Android secure storage / iOS
Keychain, with no pairing secret retained after approval. Ordinary NVS storage
is not hardware-protected unless flash/NVS encryption is separately enabled.
Do not publish private settings, QR images or test credentials.

Desktop uses pinned libwebsockets 4.3.5; ESP uses Espressif's WebSocket client
1.9.0 with the certificate bundle. ESP networking and crypto task stacks use
PSRAM (16 KiB per task); internal RAM is reserved for the existing application
and network buffers. The same small C wrapper is vendored into the Flutter
native-assets package, along with upstream source and licenses, for Android,
iOS and host tests. Flutter camera access is used only while scanning.

## Phone display names

Only the first snapshot of a regular authenticated connection contains
`request_phone_name: true`. The app then reads the current device name or local
override and sends one encrypted DATA payload consisting of ASCII `name:`
and up to 48 bytes of single-line UTF-8. Saving or clearing the override
sends the effective name again on the same connection. Identical names
do not cause a storage write. Pairing never requires or sends a
name. Older apps ignore the optional request and new apps stay silent with
older panels. The authenticated session selects the slot. The panel persists
a changed label in the private profile, keeps it offline and clears it on
removal. Neither invalid labels nor storage failures change authorization.
Never log phone names or include them in public status or MQTT data.

## Phone controls

Every tap sends a separate encrypted DATA payload. C2 is 13 bytes containing
ASCII C2, a strictly increasing per-session request ID (uint32), the last
snapshot's `control_seq` (uint32), action (uint8) and value (int16). Multibyte
fields are big-endian. Room, tank and curve adjustments send signed steps.
The panel applies them to its latest target, including pending curve edits.
The other actions send absolute settings. The app ignores capability bits.

| ID / bit | Action | Value |
| --- | --- | --- |
| 0 | Room target | 50–350 tenths of °C, step 5 |
| 1 | Tank goal | 40–75 °C, step 1 |
| 2, 3 | CV, TANK power | 0 off, 1 on |
| 4 | Powerful | 0 off, 1–3 multiples of 30 minutes |
| 5 | Quiet | 0 off, 1–3 level |
| 6 | Curve shift | −5 to +5 K, step 1 |
| 7 | Curve auto | 0 off, 1 on |
| 8 | Heating control | 0 Comfort, 1 Efficiency |
| 9 | Force DHW | 0 off, 1 on |

Multiple requests may reference the same snapshot. The panel accepts either
of its two most recent sequences within five seconds and checks the
MQTT generation, mode, ownership and limits at dispatch.

The nine-byte encrypted R2 reply contains ASCII R2, request ID (uint32),
result (uint8) and value (int16). Zero means accepted by the panel. Code 1 is reserved
for older firmware. Errors 2–9 mean expired, busy, offline, follower, limit, automatic curve,
unavailable or failed. The panel buffers up to 32 replies per phone. Code 10
rejects the remaining burst through the returned ID. Code 11 means the firmware does
not recognize the requested action or command format. Future C envelopes
must retain the four-byte nonzero request ID at offset 2 for an R2 error.
Unsupported commands leave the authenticated session and pairing intact. The app reports missing
panel replies after 15 seconds and never waits for pump feedback. No request
is retried on reconnect. Snapshots update readings independently.

Older C1 clients use `controls` and `control_result` in the snapshot. Their
nine-byte C1 requests carry a single-use sequence, action and absolute value.

## Snapshot contract

Each approved phone receives a complete JSON snapshot every two seconds inside
its encrypted transport. Maximum serialized size is 2 KiB. The message type is
`heisha-panel.cv`. No release negotiation or version check is needed.
Keep field names, units and code meanings stable. Readers process known fields
and ignore unknown values independently. The fixed legacy field `version: 1`
keeps older installed readers working. Never increment it or require it in
new readers. Pairing identities persist independently of software releases.

Numeric fields are numbers or `null`:

- `tank_temperature`: measured tank water temperature in °C.
- `tank_target`: the panel's own desired tank temperature in °C. This is separate
  from `tank_pump_target`, the received pump operational target.
- `tank_delta`: reported tank reheat delta in K. `force_dhw`: 0 Off, 1 On.
- `room_temperature`, `room_target`: the selected room sensor and the effective
  panel target, in °C. No controller-sensor or water-temperature substitution.
- `room_pump_target`: Panasonic room setpoint in °C, included only for
  the internal thermostat. A missing or invalid TOP27 in this mode yields null.
  Water and curve requests must never appear as room temperatures.
- `outdoor_temperature`, `flow_temperature`, `return_temperature`, `water_target`:
  °C. Prefer the zone water target; a main target is usable only with confirmed
  space-heating valve position, following the existing GUI.
- `cv_status` and `tank_status` use the panel card activity labels. These
  are separate from the enabled functions used for the power buttons.
  Both displays show `Setting target...` for a pending temperature change
  and `Applying settings...` for other pending commands on the affected card.
  Normal activity returns when pending work ends. Local settings with no
  outstanding request do not wait for pump feedback.
- `operating_mode`, `heating_mode`, `zone_sensor` and `pump_power` carry the
  current TOP4, TOP76, TOP111 and TOP0 codes. Each is null when unknown.
  Older firmware omits these fields. Mode selection follows each new
  snapshot independently of command availability.
- `curve_shift`: received curve correction in K, independent of the room target.
- `heating_control`: 0 Comfort, 1 Efficiency.
- `powerful`: 0 Off, 1/2/3 for 30/60/90 minutes.
- `quiet`: 0 Off, 1/2/3 for the reported level.
- `compressor_frequency`: Hz. `electrical_power` and `thermal_power`: W.
- `cop`: the existing model's validated instantaneous COP.

Other fields:

- `mqtt_status`: `waiting`, `live`, `offline`, `stale` or `unavailable`.
- `heating_on`, `tank_on`: confirmed CV and DHW function states as booleans,
  or `null` when the required feedback is unavailable.
- `curve_auto`, `warming_up`: booleans from the existing local model.
- `fault`: validated fault code, `No error`, or `null`.
- `schedule_status`: `scheduled`, `paused`, `empty` or `waiting` (panel clock).
- `next_schedule`: `Today HH:MM` or a Monday-first English short weekday plus
  `HH:MM` when scheduled, otherwise `null`. This uses the desktop's actual CV
  schedule and local clock, including slots that change only operating modes.
- `tank_schedule_status`, `tank_next_schedule`: the same fields for the
  independent TANK schedule, using its own enable state and slots.
- `next_schedule_action`, `tank_next_schedule_action`: the exact scheduled
  changes, or `null` without a next slot. Each action contains `target` in °C,
  `powerful` (0–3), `quiet` (0–3), `heating_control` (0–1) and `force_dhw`
  (boolean). Null target or mode values mean unchanged, never Off. Force DHW
  is start-only and valid only for TANK. The app displays the time, an arrow
  and every change, for example `Today 16:30 → 21.0 °C` or
  `Thu 06:00 → Force DHW`. A combined slot lists its target and modes together.


The existing model owns measurement validity and expiry; unknown readings are
serialized as `null`. The Flutter app marks data outdated after ten seconds
without a valid snapshot and reconnects if updates remain absent. Relay and
pump MQTT status are separate. CV and TANK share one connection; swipe or use
the bottom tabs. The app closes its socket in the background and reconnects
with a fresh authenticated session on resume.

The relay has no history or retained snapshot. Logs report connection state,
and frame sizes, excluding channel paths, QR secrets,
private keys and telemetry payloads.

## Verification

After configuring/building the desktop dependencies:

```sh
python3 tests/test_relay_snapshot.py
python3 tests/test_remote.py
# In a virtual environment with websockets==15.0.1:
python3 tests/test_relay_transport.py
```

The tests exercise the production snapshot builder, three independent Noise
pairings, automatic control access, telemetry, reconnect, removal and verified WSS against
a disposable local TLS server. They use simulated readings and send no pump
commands. Flutter tests also exercise the compiled native Noise implementation,
its encrypted client and the CV/TANK layouts.

`tests/remote_dummy_phones.py` is an explicit hardware exercise, not a unit test.
Pass `--mac <ssh-host>` to select the Mac running the private USB administration
bridge. The test uses three disposable phone identities against the public
relay. Do not run it without authorization for the connected panel.
To export an invitation for this test,
build explicitly with `CONFIG_HEISHA_REMOTE_CONSOLE_EXPORT=y`. The command
`remote export` then returns private pairing material. Keep it out of logs.

## Local USB console

Both ESP32 boards enable `CONFIG_HEISHA_REMOTE_CONSOLE` by default. Connect at
115200 baud and send one command per line. Anyone with physical serial access
can change remote settings. Use `CONFIG_HEISHA_REMOTE_CONSOLE=n` to turn it off.

- `remote status` reports enabled, connected, session count, occupied phone
  slots, clock readiness and invitation state.
- `remote pair` opens the pairing screen. The QR code stays on the display.
- `remote close` closes the screen and cancels any unused invitation.
- `remote enable <wss-base>` and `remote disable` control remote access.
- `remote remove 1` revokes the first phone. Slots are numbered 1 to 3.

On the S3, `remote stacks` requests one full task stack report. Scanning
PSRAM stacks under the kernel lock can briefly interrupt the RGB display.
Heap metrics continue every minute. The `panel_display` log counts VSYNC
events, intervals above 25 ms, RGB DMA resets and LVGL refreshes. Event
timestamps use milliseconds since the ESP timer started.
