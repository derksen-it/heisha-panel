#!/usr/bin/env python3
"""Publish synthetic HeishaMon telemetry, never heat pump commands.

Topic definitions: https://github.com/Egyras/HeishaMon/blob/master/MQTT-Topics.md
Models one zone with weather compensation, water control, a DHW tank, and the
legacy main/* power topics (watts). Extra-data-block models use other topics.
Requires paho-mqtt==2.1.0, except when using --dry-run.
"""

import argparse
import math
import signal
import sys
import threading
import uuid


def temperature(value):
    """Use quarter-degree steps, as supported by decoded main water temperatures."""
    return f"{round(value * 4) / 4:.2f}".rstrip("0").rstrip(".")


def sample(mode, seconds):
    """Return a coherent illustrative installation, not an actual model profile."""
    variation = math.sin(seconds / 90)
    active = mode != "standby"
    dhw = mode == "dhw"
    if not active:
        outlet = inlet = 22.0
        flow = frequency = thermal = electrical = 0
    else:
        inlet = (46 if dhw else 28) + 0.5 * variation
        outlet = inlet + (5.5 if dhw else 4)
        flow = (12.5 if dhw else 17.2) + 0.2 * variation
        frequency = round((48 if dhw else 36) + 3 * variation)
        # Legacy HeishaMon power readings have 200 W granularity.
        thermal = round(flow * (outlet - inlet) * 69.7 / 200) * 200
        electrical = 1800 if dhw else 1200
    return {
        "Heatpump_State": "1" if active else "0",
        "Operating_Mode_State": "4",  # Heating + DHW enabled; valve selects duty.
        "ThreeWay_Valve_State": "1" if dhw else "0",
        "Force_DHW_State": "0",
        "Sterilization_State": "0",
        "Defrosting_State": "0",
        "Pump_Flow": f"{flow:.2f}",
        "Water_Pressure": f"{1.66 + 0.02 * variation:.2f}",
        "Room_Thermostat_Temp": "20",
        "Operations_Hours": "622",
        "Operations_Counter": "445",
        "Room_Heater_Operations_Hours": "0",
        "DHW_Heater_Operations_Hours": "0",
        "Pump_Speed": "0" if not active else ("1700" if dhw else "1500"),
        "Main_Inlet_Temp": temperature(inlet),
        "Main_Outlet_Temp": temperature(outlet),
        "Main_Target_Temp": "52" if dhw else "32",
        "Outside_Temp": str(round(7 + variation)),
        "Compressor_Freq": str(frequency),
        "DHW_Temp": str(round(45 + variation)),
        "DHW_Target_Temp": "48",
        "Heat_Power_Production": str(thermal if not dhw else 0),
        "Heat_Power_Consumption": str(electrical if not dhw else 0),
        "DHW_Power_Production": str(thermal if dhw else 0),
        "DHW_Power_Consumption": str(electrical if dhw else 0),
        "Heating_Mode": "0",  # Compensation curve, not a room setpoint.
        "Z1_Heat_Request_Temp": "0",  # No curve correction.
        "Z1_Sensor_Settings": "0",  # Water temperature control.
        "Zones_State": "0",  # Zone 1 only.
        "DHW_Installed": "1",
        "Internal_Heater_State": "0",
        "External_Heater_State": "0",
        "Error": "No error",
    }


def positive_interval(value):
    number = float(value)
    if not math.isfinite(number) or number <= 0:
        raise argparse.ArgumentTypeError("interval must be a finite positive number")
    return number


def prefix_value(value):
    value = value.strip("/")
    if not value or any(char in value for char in ("+", "#", "\0")):
        raise argparse.ArgumentTypeError("prefix must be nonempty and contain no MQTT wildcards or NUL")
    return value


def arguments(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("host", nargs="?", default="127.0.0.1", help="MQTT server (default: 127.0.0.1)")
    parser.add_argument("--port", type=int, default=1883)
    parser.add_argument("--prefix", type=prefix_value, default="panasonic_heat_pump")
    parser.add_argument("--mode", choices=("heating", "dhw", "standby"), default="heating")
    parser.add_argument("--interval", type=positive_interval, default=5, help="seconds between updates (default: 5)")
    limit = parser.add_mutually_exclusive_group()
    limit.add_argument("--count", type=int, default=0, help="number of updates; 0 repeats until Ctrl+C")
    limit.add_argument("--once", action="store_true", help="publish one update and exit")
    parser.add_argument("--dry-run", action="store_true", help="print one update without connecting or requiring Paho")
    args = parser.parse_args(argv)
    if not 1 <= args.port <= 65535:
        parser.error("port must be between 1 and 65535")
    if args.count < 0:
        parser.error("count must be zero or positive")
    if args.once:
        args.count = 1
    return args


def run(args):
    if args.dry_run:
        for name, value in sample(args.mode, 0).items():
            print(f"{args.prefix}/main/{name} {value}")
        return 0
    try:
        import paho.mqtt.client as mqtt
    except ImportError:
        print("Install the dependency first: python3 -m pip install paho-mqtt==2.1.0", file=sys.stderr)
        return 1

    stop = threading.Event()
    connected = threading.Event()
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,
                         client_id="heishamon-simulator-" + uuid.uuid4().hex[:12],
                         protocol=mqtt.MQTTv311)
    availability = args.prefix + "/LWT"
    client.will_set(availability, "Offline", qos=0, retain=True)
    client.reconnect_delay_set(min_delay=1, max_delay=30)
    client.max_queued_messages_set(64)

    def on_connect(client, userdata, flags, reason, properties):
        if reason.is_failure:
            connected.clear()
            print(f"MQTT connection rejected: {reason}; retrying automatically", file=sys.stderr, flush=True)
            return
        client.publish(availability, "Online", qos=0, retain=True)
        connected.set()
        print("MQTT connected; publishing resumed", flush=True)

    def on_connect_fail(client, userdata):
        print("MQTT server unavailable; retrying automatically", file=sys.stderr, flush=True)

    def on_disconnect(client, userdata, flags, reason, properties):
        connected.clear()
        if not stop.is_set():
            print("MQTT connection lost; reconnecting automatically", file=sys.stderr, flush=True)

    client.on_connect = on_connect
    client.on_disconnect = on_disconnect
    client.on_connect_fail = on_connect_fail
    previous_handlers = {}
    for number in (signal.SIGINT, signal.SIGTERM):
        previous_handlers[number] = signal.signal(number, lambda signum, frame: stop.set())

    def publish(topic, payload):
        result = client.publish(topic, payload, qos=0, retain=True)
        if result.rc != mqtt.MQTT_ERR_SUCCESS:
            raise RuntimeError(f"MQTT publish failed: {mqtt.error_string(result.rc)}")
        result.wait_for_publish(timeout=5)
        if not result.is_published():
            raise TimeoutError("MQTT publish timed out")

    loop_started = False
    try:
        client.connect_async(args.host, args.port, keepalive=15)
        client.loop_start()
        loop_started = True
        print(f"Simulating {args.mode}: mqtt://{args.host}:{args.port}/{args.prefix} (Ctrl+C to stop)", flush=True)
        step = 0
        while not stop.is_set() and (args.count == 0 or step < args.count):
            # Paho retries connections with bounded backoff (1-30 seconds).
            # Keep waiting until success or an explicit stop, including when a
            # broker rejects CONNECT or is unavailable for longer than ten seconds.
            while not connected.is_set() and not stop.is_set():
                stop.wait(0.1)
            if stop.is_set():
                break
            values = sample(args.mode, step * args.interval)
            try:
                for name, value in values.items():
                    if stop.is_set():
                        break
                    publish(f"{args.prefix}/main/{name}", value)
            except (OSError, RuntimeError, TimeoutError) as error:
                print(f"MQTT update interrupted: {error}; retrying update", file=sys.stderr, flush=True)
                stop.wait(1)
                continue
            if stop.is_set():
                break
            step += 1
            print(f"Update {step}: flow {values['Main_Outlet_Temp']} °C, tank {values['DHW_Temp']} °C, "
                  f"compressor {values['Compressor_Freq']} Hz", flush=True)
            if args.count == 0 or step < args.count:
                stop.wait(args.interval)
        return 0
    except (OSError, RuntimeError, TimeoutError) as error:
        print(f"Simulator failed: {error}", file=sys.stderr)
        return 1
    finally:
        stop.set()
        if loop_started:
            if connected.is_set():
                try:
                    publish(availability, "Offline")
                except (OSError, RuntimeError, TimeoutError):
                    pass  # The broker's Last Will covers an interrupted connection.
            client.disconnect()
            client.loop_stop()
        for number, handler in previous_handlers.items():
            signal.signal(number, handler)


if __name__ == "__main__":
    sys.exit(run(arguments()))
