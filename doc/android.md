# Use Heisha Panel on an Android tablet

[Heisha Panel](../README.md) · [Connect the tablet](#connect-the-tablet) · [Build an APK](#build-an-apk)

Use a tablet running **Android 8.0 or later**. If you have an APK for your
tablet's processor, copy it to the tablet and open it to install the app.
For updates, use an APK signed with the same key to keep your settings.

## Connect the tablet

Android needs an MQTT broker running on another device. The tablet can
become the [heating master](mqtt.md#multiple-panels) once it connects.

1. Connect the tablet to your home network and open **Settings → MQTT**.
2. Enter the broker used by HeishaMon. For a P4 or S3 running the broker,
   enter its IP address. The default port is `1883`. For a desktop broker,
   include the port, for example `192.168.1.40:1884`.
3. Tap the checkmark or **Back**. The tablet saves the address. Clear it
   and confirm to disconnect.
4. [Enter the HeishaMon address](setup.md#set-or-change-the-http-address)
   and [check both connection indicators](setup.md#check-the-connection).

## Keep the panel running

The screen stays awake while the panel is visible. Rotate the tablet to
use portrait or landscape. The square display stays centred.

Press **Home** to keep the app running in the background. Android power
management can still interrupt communication. For continuous use, keep
the tablet powered and the panel visible. Remove the app from **Recents**
to stop it. Open it again after restarting the tablet.

## Build an APK

On Linux or macOS, get the [project source](https://github.com/derksen-it/heisha-panel)
and install JDK 17, CMake 3.24 or newer, Ninja, zip and the Android SDK
command-line tools. Add `sdkmanager` to your PATH. Set `ANDROID_HOME` if
your SDK is outside `~/Android/Sdk` or `~/Library/Android/sdk`.

Run these commands from the project directory for an ARM64 tablet.

```bash
sdkmanager "platform-tools" "platforms;android-36" "build-tools;36.0.0" "ndk;28.2.13676358"
./build.sh android
```

The APK is `build/android/heisha-panel-arm64-v8a.apk`. For 32-bit ARM,
run `ANDROID_ABI=armeabi-v7a ./build.sh android`. For an x86-64 emulator
use `ANDROID_ABI=x86_64 ./build.sh android`. The filename includes the
chosen architecture.

Keep a private backup of `~/Projects/etc/heisha-panel/debug.keystore`.
You need this signing key to update the app in place.

## Install over USB

Enable USB debugging, connect the tablet and approve the computer on the
tablet. For the ARM64 build, run the following command.

```bash
adb install -r build/android/heisha-panel-arm64-v8a.apk
```

## Wireless installation

Pair the tablet with ADB once on each computer. Create
`~/Projects/etc/heisha-panel/tablet` with the wireless debugging address
and device serial on one line, for example `192.0.2.10:40000 EXAMPLE123`.
Use the connection port on the **Wireless debugging** screen. The port in
the pairing dialog is temporary.

Run `./tools/deploy-android.sh` to build the APK, check the device serial,
install the app and open it. If the connection fails, check the tablet's
IP address and current debugging port.

## Screenshots

The running tablet app serves its 720 × 720 panel screen at
`http://TABLET_IP:8080/api/screenshot`. See [Screenshots](screenshots.md) for
curl examples and API behavior.
