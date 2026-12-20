# Update panels from the command line

[Heisha Panel](../README.md) · [Update in a browser](install.md#update-over-wi-fi) · [Automate updates](#automate-updates-with-github-actions)

Use these instructions for panels already running Heisha Panel. For a
new board, start with [USB installation](build.md#install-on-your-board-over-usb).

## Upload one firmware build

1. [Build the firmware](build.md) for your board. The upload script uses
   the existing build in `build/p4/` or `build/s3/`.
2. Open the panel's IP address in a browser and select **Update**. Check the board, note the
   active slot and wait for **Ready to update**.
3. From the project directory, run **only the command for your board**.
   Replace the example IP with yours. Keep the panel powered and use a
   trusted network because the update page has no password.

| Board | Command |
| --- | --- |
| P4 | `./tools/upload.sh p4 192.168.1.50` |
| S3 | `./tools/upload.sh s3 192.168.1.51` |

After the restart, reopen the page. Verify **Ready to update** and a
change from `ota_0` to `ota_1` or vice versa. If the connection dropped
during upload, [check the active slot before retrying](install.md#if-the-update-stops).

## Automate updates with GitHub Actions

Use the [build workflow](../.github/workflows/build.yml) if you operate a
self-hosted Linux runner on the same trusted network as your panels.
The runner needs the build tools, `curl`, `jq` and HTTP access to each panel.

Reserve the panel addresses on your router. On the runner, save each IPv4
address on one line in the corresponding file outside the repository.

| Panel | Address file | Example |
| --- | --- | --- |
| S3 | `~/Projects/etc/heisha-panel/s3` | `192.168.1.51` |
| P4 | `~/Projects/etc/heisha-panel/p4` | `192.168.1.50` |

For Android, [pair the tablet and save its address](android.md#wireless-installation).
Keep the same signing key for app updates.

**A release tag starts installation on the configured devices.** Pushes
and manual runs on `main` run tests and build both firmware images.
To install, push a tag such as `v1.2.3` or select that tag for a manual run.
The tag must match `vMAJOR.MINOR.PATCH` and point to a commit in the history
of `main`.

After the tests and both firmware builds pass, GitHub publishes the two
application files, both factory images and `SHA256SUMS` together under
[Releases](https://github.com/derksen-it/heisha-panel/releases). The firmware
version matches the selected tag without its leading `v`. Use a new tag for
each release. The workflow never replaces an existing release.

Device installation runs independently of publication. The runner installs and opens the
Android app and updates the panels one at a time. An offline tablet does
not block firmware updates. If one panel fails, check the other panel's
result separately.

For a manual update with the saved address, run `./tools/deploy-panel.sh s3`
or `./tools/deploy-panel.sh p4`. The script checks the board, uploads once
and waits up to two minutes for the other slot to report a successful start.
