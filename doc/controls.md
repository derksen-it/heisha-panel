# Heating, hot water and pump readings

[Heisha Panel](../README.md) · [Check connections](setup.md#check-the-connection) · [Automatic curve shift](curve.md)

Tap **CV** for space heating or **TANK** for domestic hot water (DHW).
Tap the list icon next to **Settings** for [Heat pump details](#heat-pump-details).

## Turn heating or hot water on and off

Use the round power buttons on the home screen. Orange means space heating
is enabled and blue means hot water is enabled. The buttons show the state
confirmed by the pump. Allow time for feedback after a change.

- Turning off **CV** leaves the tank setting alone. If you want heating to
  stay off, **turn off Curve shift → Auto first**. Otherwise the panel can
  restart heating when the room cools.
- Turning off **TANK** preserves space heating or cooling. With both
  functions off, the pump powers down.
- If you have several panels, switch CV on the [master panel](mqtt.md#multiple-panels).
  Look for orange settings and details icons. You can switch TANK on any panel.

A dimmed button means the control is unavailable. Check the connection
indicators, the pump's operating mode, defrost status and any reported
fault. Use the Panasonic controller for cooling and automatic mode selection.

## Heat pump faults

When HeishaMon reports a fault, the dashboard opens **Heat pump fault**.
If you are editing settings, finish and return to the dashboard first.
Tap the fault card to return to the dashboard without resetting the pump.
Tap the underlined code to open the screen again.

**First seen** is the local time a panel first observed the code. HeishaMon
does not supply the time of the original fault. A code can remain visible
while the compressor runs.

**Before resetting, check for faults in the Panasonic app, on the heat pump
display and on your thermostat.** Check each device you have and review
the error history on the Panasonic controller.

After resolving the cause, tap **Reset controller** and check the code.
Tap **Confirm reset** to send a fault reset request to the Panasonic heat
pump controller. The pump may resume operation. Tap **Cancel**
to return to the fault screen without sending a command. The confirmation
expires after 30 seconds. Reset requires live MQTT and a current fault
reading. A change of fault or connection cancels the confirmation.
After reconnecting, wait for fresh MQTT data before confirming a reset.

The panel sends the reset once. The screen closes automatically when
HeishaMon reports **No error**. **Reset unconfirmed** means the panel could not
verify the result within 30 seconds or lost its connection. Check the
controller before trying again. Contact your installer if the fault persists
or returns.

## Room target

1. [Select a room sensor](setup.md#use-a-switchbot-meter-plus) or
   [connect an MQTT sensor](setup.md#use-an-mqtt-room-sensor-or-target).
2. Open **CV** and use **−** or **+** to choose the temperature you want.
   The panel saves each change immediately.
3. For weather-compensated water control, open **Curve shift** and
   [enable Auto](curve.md). For [Internal Thermostat](#internal-thermostat),
   the panel starts adjusting the Panasonic setting automatically.

The room target is shared across panels. If you select a **Room target topic**,
changes on the panel also go to that topic, and your home automation system
can set the target there. After a restart, the panel remembers the target and
waits for a room reading before controlling heating.

### Internal thermostat

When Zone 1 uses **Internal Thermostat**, the CV screen shows the reported
**Panasonic room target**. With a room sensor selected and heating active,
the master panel adjusts this setting automatically. Curve shift Auto has
no effect in this mode.

The selected room sensor determines whether heat is needed. The master
sets the Panasonic target 2 °C above or below the temperature measured by
the Panasonic internal thermostat (TOP33, Room_Thermostat_Temp).

For example, with a panel target of 19 °C and an internal Panasonic reading
of 21 °C, the master requests 23 °C when the selected room sensor reads below
19 °C and 19 °C when it reads above 19 °C. At exactly 19 °C it holds the
current setting. This also applies to scheduled targets. If either measurement
is missing, invalid or stale, the master leaves the Panasonic setting alone.
It rounds requests to whole degrees (half up) and limits them to 10–30 °C.

[Powerful](#powerful-mode) uses the panel target for both thresholds.
With the default settings, raising the panel target to 19 °C when the room
is below 18 °C starts Powerful for up to 90 minutes. It stops at 18.8 °C.
If the room reading becomes unavailable, the panel stops adjusting the
thermostat and the last Panasonic setting remains in effect.

## Weekly room schedule

The home screen shows the next scheduled time and temperature below the CV target.
For example, **Mon 07:00 › 19.5 °C** sets the room target
to 19.5 °C on Monday at 07:00. Both CV and TANK show **Schedules paused**
in this spot when their schedule is off and has saved times. An empty
schedule leaves the line blank.

Tap **CV** to see up to three upcoming times, with the first in orange.
Both schedules show every time even when the target stays the same.
Tap **Schedules** to view or edit the week.

1. Choose a day and tap **+ Add time**. Set the hour and minute, check the
   settings to change and tap **Save**. Tap a value to check its row.
   Tap the check mark to leave that setting alone. Times use five-minute steps. The temperature
   buttons change the target by 0.5 °C. Each day can have up to eight times.
2. Tap a saved time to edit or delete it. To reuse a day, tap **Copy day**,
   select the destination days and tap **Copy & replace**. This replaces
   all times on the selected days. The source and destination days lose
   their previous links and form a new group. For example, copying Saturday
   to **Weekend** links Saturday and Sunday together and leaves any links
   between weekdays intact.
3. Turn on the switch at the top. The schedule starts off by default.
   After a connection loss, the master catches up to the latest missed
   temperature, even if a later time only changed a mode. Missed mode
   commands are skipped. Pausing cancels commands still waiting to be sent
   for that schedule. A cycle already started on the pump can finish.

Each time can change one or more settings. For example, check **Room target**
and **Powerful** to set 20 °C and request 30 minutes of extra heating.
The pump continues with the same target when Powerful ends. The automatic
stop can end the boost earlier. An explicit Powerful duration takes priority
over the automatic 90-minute start.

**Heating control** selects Comfort or Efficiency. **Quiet** selects Off or
level 1–3. The editor greys out combinations that request increased power
and quiet operation together. If Quiet may already be active, check
**Quiet → Off** alongside the Powerful duration. The panel waits for Quiet
to stop before requesting Powerful. The reverse also applies.

The **Linked days** column shows which days share each time, including the
selected day. A blank column means the entry is independent. For a linked
time, **Save** always asks which days to update. To unlink a time without
changing its settings, open it, tap **Save** and choose **Only this one**.

- **Only this one** changes the selected day and unlinks just this time.
- **All copies** updates this time on every listed day, including the original.
  If another time would overlap, the panel names the day and saves nothing.
- **Back** returns to the editor with your changes intact.

Other times on the same day keep their links. Deleting a time removes it only
from the selected day. Times entered separately stay independent even if they
have the same time and temperature.

For example, set 07:00 to 20 °C and 22:30 to 18 °C. If you manually choose
21 °C at noon, it stays at 21 °C until 22:30. Turning off the schedule
keeps the current target and saves the week for later.

You can edit the schedule on any panel. Each panel saves a local copy and
shares it [over MQTT](mqtt.md#shared-settings). Your **Curve shift** settings still apply.
P4 and S3 use Dutch local time with automatic daylight saving. Desktop and
Android use the system time zone. Use the same time zone on all panels.

## Powerful mode

Open **CV → Powerful** to choose Off, 30, 60 or 90 minutes. To reduce noise,
use **Quiet** and select Off or level 1, 2 or 3.

In **Settings**, two switches control Powerful independently of Curve shift
Auto. Both start enabled. Turning either switch off preserves its threshold
and leaves manual control available.

| Setting | When it acts | Default |
| --- | --- | --- |
| **Powerful (90 min)** | When you change the target and the new target exceeds the room reading by more than the chosen difference | 1 °C |
| **Powerful off** | When the room reaches the target minus the chosen difference | 0.2 °C |

For example, at 19 °C, setting a target of 20 °C leaves Powerful off.
Setting 20.5 °C starts a 90-minute run. With that target, Powerful stops
when the room reaches 20.3 °C. A fall in room temperature alone cannot start it.

Adjust the start difference in 0.5 °C steps and the stop difference in
0.1 °C steps. Both range from 0 to 30 °C. Set the stop difference to 0 °C
to wait until the room reaches the target.

In Heat and Heat + Tank, automatic stop also applies to manual runs, including
those started on the Panasonic controller. Stop takes priority when the rules
overlap. If space heating must also stop, the panel first requests Powerful
Off, waits up to 15 seconds for confirmation and checks the room again.

## Hot water and tank regulation

Open **TANK** and adjust the target with **−** or **+**. The default is
55 °C. Choose 40–75 °C in 1 °C steps. All panels share this target, even
when the pump is temporarily using a different one.

Use **TANK → Force DHW** to request hot water heating now or to cancel
the request. TANK must already be on. The switch shows pump feedback and
is disabled while control is unavailable. The pump decides whether to heat.
While Force DHW is active, tank regulation uses the full tank target.

Starting Force DHW requires confirmation that sterilization is inactive.
During sterilization, TANK shows **Sterilization active** and skips scheduled
Force DHW starts. They do not run later when the cycle ends. You can still
cancel an existing Force DHW request. A scheduled tank target applies
independently. After connecting, the panel waits for a current sterilization
status from HeishaMon before enabling Force DHW.

### Weekly tank schedule

Open **TANK → Schedules** to plan hot water temperatures independently
of space heating. Choose a day, tap **+ Add time**, set the time, then check
**Tank target**, **Force DHW** or both. Tap **Save**. A checked **Force DHW**
starts a cycle without waiting for temperature feedback. The pump ends the
cycle automatically. Leaving the box unchecked sends no Force DHW command.

Turn on the switch to activate the week. The schedule is off by default. You can edit, delete and copy times just as in
the [room schedule](#weekly-room-schedule). Each day has room for eight
times at five-minute intervals. Tank targets use whole degrees from 40 to 75 °C.

The home screen shows the next scheduled time and target in blue. Open **TANK**
to see up to three upcoming times. A manual adjustment lasts until the next scheduled
target. Turning off the schedule keeps the current target.

Schedules leave the TANK power switch and **Prevent unnecessary tank heating**
setting unchanged. Each panel saves the schedule locally and shares it over MQTT.
The master runs both schedules using the same clock.

### Prevent unnecessary tank heating

This option is off by default. Turn it on in **TANK** to let the panel lower
the pump's target between heating cycles. Check **Heat pump details → Tank
reheat delta** to see how far the water can cool before reheating.

For a **55 °C** target and a reheat delta of **−8 K**, expect this sequence.

| Tank condition | What the panel requests |
| --- | --- |
| Between heating cycles | A resting target of 47 °C |
| Water reaches 47 °C or lower | A heating target of 55 °C |
| Water reaches 55 °C while the tank is still heating | Keep 55 °C until heating ends |
| Water is at least 55 °C and tank heating has stopped | Return to 47 °C |

If you see **Waiting for tank heating to stop**, the panel is waiting for
the compressor to stop or the valve to return to space heating. If the
water cools below the target in the meantime, the panel waits for both
conditions again. Requests stay within 40–75 °C even when the calculated
threshold falls outside that range.

Turning the option off restores your chosen target when DHW is enabled and
conditions allow. The panel never turns DHW on for you. Automatic changes
pause during defrost, a fault, missing feedback or loss of the master.

## Heat pump details

Scroll through the readings to check flow and return temperatures, water
pressure, the pump's tank target, operating hours and compressor starts.
Under **Installation settings**, check the Zone 1 sensor, heating control
mode and reported curve correction.

| Question | What to check |
| --- | --- |
| Why is the room reading missing? | Select an external room sensor. The controller's Zone 1 reading can represent water temperature. |
| Why is the COP blank? | The coefficient of performance needs valid input and output power for the same operating mode. It is unavailable at idle, during defrost or when input power is zero. |
| Why does a counter look different after a reset? | The panel shows the pump's own totals, including resets. It keeps no daily history. |
| Why is a value unknown? | Check [both connections](setup.md#check-the-connection). Missing or expired data can leave a reading blank. |
