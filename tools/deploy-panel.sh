#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."

if [[ $# != 1 ]]; then
    echo "Usage: $0 s3|p4" >&2
    exit 2
fi
profile=$1
case "$profile" in
    s3) panel=S3; firmware=heisha_panel_s3.bin ;;
    p4) panel=P4; firmware=heisha_panel_p4.bin ;;
    *) echo "Unknown panel profile: $profile" >&2; exit 2 ;;
esac

config="$HOME/Projects/etc/heisha-panel/$profile"
ip=$(<"$config")
if ! jq -en --arg ip "$ip" '
    $ip | split(".") | length == 4 and all(test("^(0|[1-9][0-9]{0,2})$") and tonumber <= 255)
' >/dev/null; then
    echo "Expected one $panel IPv4 address in $config" >&2
    exit 1
fi
if [[ "${GITHUB_ACTIONS:-}" == true ]]; then echo "::add-mask::$ip"; fi

ready_slot() {
    curl -fsS --max-time 5 "http://$ip/api/status" |
        jq -er --arg firmware "$firmware" --arg profile "$profile" '
            if $profile == "p4" and .firmware == "heisha_panel.bin" then "usb_required"
            else select(.firmware == $firmware and .ready == true) | .slot end'
}

case "$(ready_slot)" in
    usb_required) echo "This P4 requires a one-time USB installation before OTA updates." >&2; exit 1 ;;
    ota_0) expected=ota_1 ;;
    ota_1) expected=ota_0 ;;
    *) echo "$panel is unavailable or not ready for OTA." >&2; exit 1 ;;
esac

./tools/upload.sh "$profile" "$ip"

deadline=$((SECONDS + 120))
until [[ "$(ready_slot 2>/dev/null)" == "$expected" ]]; do
    if (( SECONDS >= deadline )); then
        echo "$panel startup not confirmed. Check the panel before retrying." >&2
        exit 1
    fi
    sleep 3
done
echo "$panel startup confirmed on $expected."
