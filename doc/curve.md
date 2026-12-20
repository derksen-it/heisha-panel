# Automatic curve shift

[Heisha Panel](../README.md) · [Room target](controls.md#room-target) · [Manual adjustments](#manual-adjustments)

Use **CV → Curve shift → Auto** to let room temperature guide the water
temperature your pump requests. A positive offset raises the heating curve.
A negative offset lowers it. A 1 K step changes the requested water temperature
by 1 °C for the same outdoor temperature.

## Turn on Auto

1. Open **Heat pump details → Installation settings**. Check that Zone 1
   uses water control and weather compensation. The panel leaves the
   Panasonic installer settings unchanged.
2. Select a [room sensor](setup.md#use-a-switchbot-meter-plus) and set your
   [room target](controls.md#room-target). Check that the readings are live.
3. Open **CV → Curve shift** and turn on **Auto**. The setting is shared
   across panels and defaults to Off.

The [master panel](mqtt.md#multiple-panels) makes regular adjustments in Heat or
Heat + Tank mode. Adjustments pause during tank heating, defrost, faults
or missing feedback. [Powerful mode](controls.md#powerful-mode) works independently.

**To keep heating off, turn Auto off before switching off CV.** With Auto
enabled, the panel can restart heating after a manual stop.

## When the offset changes

Let **T** be your room target. With heating enabled and **T = 19.0 °C**,
the panel uses these rules. The offset stays between −5 K and +5 K.
After an automatic drop to −5 K, the [return rule](#stops-and-restarts)
takes priority over regular steps at or below T.

| Room reading | Action |
| --- | --- |
| 18.5 °C or colder | Save the current offset and set +5 K immediately, even during warm-up. |
| Above 18.5 °C and below 19.0 °C | Outside [recovery](#warming-a-cold-room), raise the offset by 1 K every 30 minutes, even if the room is warming up. |
| Falling from above to exactly 19.0 °C | Raise by 1 K once if the timer allows it. |
| Rising to or steady at 19.0 °C | Keep the current offset. |
| Above 19.0 °C and below 19.2 °C | Lower by 1 K every 15 minutes. |
| Exactly 19.2 °C | Set the offset directly to −5 K and leave heating enabled. |
| Above 19.2 °C | Switch off space heating even if the compressor has stopped. |

The panel uses the sensor reading before display rounding. For example,
19.19 °C, 19.20 °C and 19.21 °C can all appear as 19.2 °C on screen.
They trigger a regular decrease, maximum reduction and a stop respectively.

## Warming a cold room

When the room is at least 0.5 °C below your target, Auto saves the current
offset and requests +5 K as soon as space heating is active and HeishaMon
has sent a live offset reading over MQTT. This bypasses the normal warm-up
delay. After a restart or change of master, the first live reading can take
several minutes. If the offset is already +5 K, the new master has no
lower starting value to restore.

After the pump confirms +5 K and the room reaches **T − 0.2 °C** or higher,
Auto reduces the offset by
1 K immediately, then by 1 K every five minutes until it reaches the saved
value. For example, with a 19.0 °C target and an initial +2 K offset,
the panel requests +5 K at 18.5 °C. At 18.8 °C it requests +4 K, then +3 K
five minutes later and +2 K after another five minutes.

If the temperature drops below 18.8 °C during that descent, the panel
discards the saved value and resumes normal control at the current offset.
At 18.5 °C or below it can start a new cycle. The usual reduction to −5 K
and heating stop still take priority at the upper temperature limits.

Only the current master remembers the starting offset. A new master uses
the current readings and starts its own cycle if the room is still at least
0.5 °C too cold. Changing the target or sensor or turning off Auto also
clears the saved offset.

## Timing and warm-up

The first regular interval starts when Auto can control heating. After
each offset command, the next direction determines the wait. For example,
if Auto lowers the offset at 12:00, the next regular decrease can happen
at 12:15 and the next increase at 12:30. A drop to T during the wait
does not schedule a later increase while the room stays at T.

Use the [desktop options](desktop.md#automatic-step-intervals) to change
the 30 and 15 minute defaults. Cold-room recovery uses its own timing.
The immediate reduction at T + 0.2 °C
and the stop above it bypass both intervals.

## Stops and restarts

When the room reaches T + 0.2 °C, the minimum offset gives the pump a
chance to stop its compressor on its own. If the pump does not confirm
−5 K, Auto retries up to twice at 30-second intervals while the reading
stays at that boundary. Check the pump and MQTT connection if the
reported offset still differs.

Above T + 0.2 °C, Auto requests a stop without waiting for offset
confirmation or a retry. In **Heat + Tank**, the pump switches to Tank
only. In **Heat**, it powers off.

When the pump confirms a reduction to −5 K to prevent overheating, Auto remembers
the previous offset. As soon as the room cools to **T or lower**, Auto
sets the offset to **the previous value minus 1 K** once, without waiting
for the regular increase interval. For example, +2 K becomes +1 K on
return. If the previous offset was −4 K, the offset stays at −5 K.

If heating is off, Auto waits for the pump to confirm the new offset
before restarting heating. If no change is needed, heating can restart
immediately at T or below. With no saved value, Auto keeps the current
offset. Changing the room target, selecting another sensor or turning
Auto off clears the saved value.

Auto checks demand again after a reboot, reconnect or change of master.
An unconfirmed command to restore the offset or switch heating may be
retried after 30 seconds.

For **30 minutes after space heating switches on**, including a manual
start, Auto blocks regular increases. The immediate jump to +5 K for a
cold room is still available. A compressor restart
while heating remains enabled leaves this timer unchanged. A new master
uses the remaining warm-up time.

## Manual adjustments

Turn Auto off. The last offset stays in effect. Use **−1 K** or **+1 K** to
adjust it. While the pump is responding, compare the requested value marked
`set` with the confirmed value. If you tap several times, the panel combines
the changes. After a connection loss, check the reported value before
adjusting it again.
