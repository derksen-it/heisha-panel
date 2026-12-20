# Build and install the firmware

[Heisha Panel](../README.md) · [Check your board](../README.md#choose-your-board) · [USB installation](#install-on-your-board-over-usb)

Use this guide for a new P4 or S3. You can build on Linux or macOS with
an internet connection. You only need the board and a USB data cable for
the last step. If your panel already runs Heisha Panel and you have the
matching application file, [update over Wi-Fi](install.md#update-over-wi-fi).

## 1. Install the tools for your computer

Choose your operating system below. Check that you have Python 3.10 or
newer. For other distributions, see
[Espressif's setup guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/get-started/linux-macos-setup-legacy.html).

### macOS

Install Apple's command-line tools if needed. Wait for installation to finish.

```bash
xcode-select --install
```

Install the remaining tools with [Homebrew](https://brew.sh/).

```bash
brew install python@3.13 cmake ninja dfu-util
```

### Ubuntu or Debian Linux

```bash
sudo apt update
sudo apt install git wget build-essential flex bison gperf python3 python3-pip \
  python3-venv cmake ninja-build ccache libffi-dev libssl-dev dfu-util libusb-1.0-0 curl
```

### Rocky Linux 9

Use [EPEL](https://developers.redhat.com/articles/2025/09/22/install-python-313-red-hat-enterprise-linux-epel)
to install Python 3.13 alongside the system Python.

```bash
sudo dnf install dnf-plugins-core epel-release
sudo dnf config-manager --set-enabled crb
sudo dnf install python3.13 python3.13-pip git wget gcc gcc-c++ make flex bison \
  gperf cmake ninja-build ccache libffi-devel openssl-devel dfu-util libusb1 curl
```

Check `python3.13 --version`. If ESP-IDF offers to install Python 3.11 or
3.12, answer **N** so it continues looking for 3.13.

## 2. Download Heisha Panel and ESP-IDF

The examples use `~/esp`. If you already have the
[project source](https://github.com/derksen-it/heisha-panel), use your own directory.

```bash
mkdir -p "$HOME/esp"
cd "$HOME/esp"
git clone https://github.com/derksen-it/heisha-panel.git
```

Use **ESP-IDF v6.1.1**. If it is already installed, run
`source /path/to/esp-idf/export.sh` with your installation path and skip
to step 3. Otherwise download it and install support for both boards.

```bash
mkdir -p "$HOME/esp"
cd "$HOME/esp"
git clone --branch v6.1.1 --recursive https://github.com/espressif/esp-idf.git
```

```bash
cd "$HOME/esp/esp-idf"
./install.sh esp32p4,esp32s3
source ./export.sh
```

## 3. Build for your board

Keep the same terminal open through installation. For **S3**, change
`profile=p4` to `profile=s3` before running these commands.

```bash
cd "$HOME/esp/heisha-panel"
profile=p4
./build.sh "$profile"
```

The first build downloads dependencies. Wait for **Project build complete**.

| Board | Profile | Application file for Wi-Fi updates |
| --- | --- | --- |
| P4 revision 1.x | `p4` | `build/p4/heisha_panel_p4.bin` |
| S3 | `s3` | `build/s3/heisha_panel_s3.bin` |

The same folder contains `heisha_panel_p4_factory.bin` or
`heisha_panel_s3_factory.bin` for [USB installation](install.md#first-installation-over-usb).

A clean checkout of a release tag such as `v1.2.3` shows version `1.2.3`
on the update page. If several release tags point to the same commit, a local
build uses the highest version. Other commits show `dev-<commit ID>`, with
`-dirty` for local changes outside the print directories. Source archives
without Git metadata show `dev`.

For later builds run `./build.sh p4` or `./build.sh s3`. Running
`./build.sh` alone builds the desktop app.

### If HeishaMon uses a custom MQTT prefix

The default is `panasonic_heat_pump`. To change it, open **Heisha Panel →
HeishaMon MQTT topic prefix** in the configuration menu, enter the
[matching prefix](mqtt.md#topic-prefix-and-expiry), save, exit and rebuild.

```bash
idf.py -C "targets/$profile" -B "$PWD/build/$profile" menuconfig
./build.sh "$profile"
```

## Install on your board over USB

1. Connect the board with a USB data cable and close any serial monitor.
2. List the ports. If unsure, compare the list with the board unplugged.

```bash
python -m serial.tools.list_ports
```

Look for `/dev/cu.usbmodem…` on macOS or `/dev/ttyACM0` or `/dev/ttyUSB0`
on Linux. Replace `YOUR_PORT` below with the port you identified.

**Check the profile and port before continuing.** This command replaces
the board's firmware, installs the bootloader and partition table, then
opens the serial log.

```bash
idf.py -C "targets/$profile" -B "$PWD/build/$profile" -p YOUR_PORT flash monitor
```

Press **Ctrl+]** to close the log. On the touchscreen,
[connect Wi-Fi and HeishaMon](setup.md).

## Troubleshooting

**New terminal or missing ESP-IDF?** Restore the environment and select
your board again. Use `profile=s3` for S3.

```bash
source "$HOME/esp/esp-idf/export.sh"
cd "$HOME/esp/heisha-panel"
profile=p4
```

Check that `idf.py --version` shows v6.1.1.

**Permission denied on Linux?** If the serial port belongs to the `dialout`
group, add your account to it.

```bash
sudo usermod -aG dialout "$USER"
```

Log out and back in. If the port is missing or uses another group, see
[Espressif's serial connection guide](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/get-started/establish-serial-connection.html).

**P4 revision or clock error?** Check the [board revision](../README.md#choose-your-board).
For a supported P4, move `targets/p4/sdkconfig` outside the project as a
backup and run `./build.sh p4` to restore the 360 MHz defaults.
