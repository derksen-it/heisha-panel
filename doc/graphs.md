# Heat pump graphs

[Heisha Panel](../README.md) · [Set up the panel](setup.md) · [Update firmware](install.md)

Find the IP address under **Settings → Wi-Fi** on your S3 or P4. On the same
network, open that address in a browser, for example `http://192.168.1.50/`.
**Graphs** opens by default. Choose **Update** in the top bar to install firmware.

## Check current readings

**Now** shows outdoor, room and tank temperatures, targets, flow and return
temperatures, water flow rate, compressor frequency, electrical input,
thermal output, COP and the temperature difference (ΔT). The browser checks
the panel every ten seconds while the overview is open. **Updated** shows
the browser time of the last successful read. A dash means the reading
is unavailable.

The overview stays current when you browse older periods. After a restart,
you can view saved history while the clock synchronizes. Recording resumes
once the panel knows the time.

## Explore a period

- Start with **Last 24 hours**. Pick a rolling period from one hour to 30 days,
  or choose a calendar day, week or month. Weeks start on Monday. Dates and
  times follow your browser's time zone.
- Your browser remembers the selected period for each panel. Use the
  arrows to move by one visible period. **Latest** returns to the
  current period. Read the exact dates above the graphs.
- Drag horizontally across a graph to zoom all graphs to the same interval.
  Use the arrows to compare adjacent intervals. Choose **Reset zoom** or
  double-click a graph to return to the selected period.
- Point at a graph or touch it to read the same minute across all graphs.
  Hover over a legend label to highlight its line. Select the label to
  hide or restore the line. Your browser remembers hidden lines for each
  panel when you reload the page. Use the expand button
  beside a title for one graph or the button beside **Latest** for all graphs.
  Both views keep the browser controls visible. Press **Esc** or select
  **×** to close the expanded view.

## Read the measurements

The first graph shows the instantaneous **COP** (coefficient of performance).
It uses the same calculation as the touchscreen, dividing thermal output
by electrical input for the active mode. Gaps are normal when the compressor
is idle, the pump is defrosting, or power readings are missing or invalid.

**Average** covers the visible period and changes as you zoom. The browser
divides total thermal output by total electrical input across minutes with
valid COP and power readings. A minute drawing twice as much electricity
therefore counts twice as much. **Heating**, **Tank** and **Cooling** show
separate averages when the operating mode can be identified. These figures
exclude standby and defrost consumption. **Rolling 60 min** uses the valid
minutes in the preceding hour, including the current minute, starting at
the beginning of the loaded data.

**Room temperature** compares the selected sensor with the active target
on the CV card. This includes changes from schedules and the selected MQTT
target. In Internal Thermostat mode, the **Internal thermostat** line
shows the temperature measured by the Panasonic controller. It appears
when the displayed period contains at least one such reading.

**Room humidity** and **Room sensor** show humidity, battery level
and signal strength when this panel receives the selected SwitchBot meter
directly. A temperature received over MQTT alone has no Bluetooth details.

**Heating control** shows when automatic curve adjustment is enabled and
when the 30-minute CV warm-up limits regular increases. **Water temperature
difference** shows flow temperature minus return temperature.

In **Hot water**, **Tank** is the measured water temperature. **Panel target**
follows the temperature you set on the panel or in a schedule. It stays at
your chosen value even when the panel temporarily lowers the pump setpoint.

**Zone 1 setting** shows **Curve shift** in kelvin and **Request** in °C
as separate lines. Each line stops when the setting changes units.
The power graph uses the heat pump's own power readings. Read the compressor
frequency on the right axis. The pump graph shows flow on the left and pump
speed on the right. **Tank valve** indicates the valve position.

Each panel collects its own history even while another panel controls the
heat pump. Allow time for clock synchronization and the first measurements.
The page refreshes every minute. A flat line represents a steady reading.
When exactly one minute is missing between readings, the graph and tooltip
repeat the previous value. Longer gaps stay blank. COP averages use only
recorded measurements. Changes shorter than a minute can be missed.

When storage fills up, the panel replaces the oldest readings automatically.
With the entire data partition available, one reading per minute gives about
106 days on the S3 and 288 days on the P4. The panel skips sectors containing
unrelated data. Periods without measurements use no space. History survives
restarts. Panels do not copy history from one another. Keep the panel on a trusted network because anyone
with access to the panel's web server can view graphs and install firmware.
