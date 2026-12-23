# Encrypted remote access

The desktop application and ESP32-S3/P4 firmware can publish view-only CV and
TANK readings to the Flutter Android/iOS app through a WebSocket relay. Remote
access is disabled until explicitly enabled in Settings. No phone command is
routed to the pump or MQTT. The native Android tablet target does not currently
include this feature.

## Pair a phone

1. On the panel, open **Settings → Remote access**.
2. Check the WSS base address (default `wss://relay.heishapanel.net`) and tap
   **Enable**. The panel generates a random 256-bit channel and device identity.
3. Tap **Pair phone**. The QR invitation expires after five minutes and is
   consumed after one successful pairing handshake. A new QR invalidates the old
   invitation. The panel clock must be synchronized for the phone expiry check.
4. In the Flutter app, open Settings and scan the QR code. It includes the relay
   server, channel, panel public key and a one-time pairing secret.
5. Tap **Allow** beside the pending phone on the panel within one minute.
   No readings are released until this local approval is saved.

Up to three phones can be approved. Each has a separate persistent identity
and encrypted session; the panel uses one relay connection. Remove a phone on
the panel to revoke its access. Forgetting the connection on a phone deletes
its saved credentials but does not revoke the panel's allowlist entry.
Tap **Disable** to stop sharing immediately and keep the approved identities.
Tap **Enable** to resume. These controls affect only the encrypted relay on
this panel. Local HTTP endpoints, including screenshots, remain available.

With no approved phones, **Enable** saves the profile and shows **Ready to
pair**. No relay socket opens until **Pair phone** is requested. The network
worker stops after the last phone is removed or an unused invitation expires,
unless another pairing or approval is in progress. A paired phone that is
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
The encrypted payload is either a readiness marker, a full snapshot or a phone
keepalive. Other phone messages terminate the session. Handshakes, pending
approvals and inactive sessions have bounded lifetimes.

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

## Snapshot contract

Each approved phone receives a complete JSON snapshot every two seconds inside
its encrypted transport. Maximum serialized size is 2 KiB. Snapshots have
`type: "heisha-panel.cv"` and `version: 1`.

Numeric fields are numbers or `null`:

- `tank_temperature`: measured tank water temperature in °C.
- `tank_target`: the panel's own desired tank temperature in °C. This is separate
  from `tank_pump_target`, the received pump operational target.
- `tank_delta`: reported tank reheat delta in K. `force_dhw`: 0 Off, 1 On.
- `room_temperature`, `room_target`: the selected room sensor and the effective
  panel target, in °C. No controller-sensor or water-temperature substitution.
- `outdoor_temperature`, `flow_temperature`, `return_temperature`, `water_target`:
  °C. Prefer the zone water target; a main target is usable only with confirmed
  space-heating valve position, following the existing GUI.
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
frame sizes and local approval events, excluding channel paths, QR secrets,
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
pairings, local approval, telemetry, reconnect, removal and verified WSS against
a disposable local TLS server. They use simulated readings and send no pump
commands. Flutter tests also exercise the compiled native Noise implementation,
its encrypted client and the CV/TANK layouts.

`tests/remote_dummy_phones.py` is an explicit hardware exercise, not a unit test.
It uses a private USB administration bridge on the Mac and three disposable
phone identities against the public relay. Do not run it without authorization
for the connected panel. The USB console requires a development build with
`CONFIG_HEISHA_REMOTE_CONSOLE=y`. It is off by default. USB commands `remote enable <wss-base>`, `remote pair`,
`remote approve 1`, `remote remove 1`, `remote status` and `remote disable` provide
local administration. `remote pair` explicitly returns private QR data; do not
capture that response in ordinary diagnostic logs.
