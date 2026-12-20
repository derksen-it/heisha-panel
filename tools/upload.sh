#!/usr/bin/env bash
set -euo pipefail

usage() {
    echo "Usage: $0 [p4|s3] <ip-address|http://address[:port]>"
    echo "Uploads the selected profile's application binary; default: p4. Does not build firmware."
}
if [[ $# -eq 1 && ( "$1" == "--help" || "$1" == "-h" ) ]]; then
    usage
    exit 0
fi
profile=p4
if [[ $# -eq 2 ]]; then
    case "$1" in
        p4|s3) profile="$1" ;;
        *) usage >&2; exit 2 ;;
    esac
    address="$2"
elif [[ $# -eq 1 && "$1" != p4 && "$1" != s3 ]]; then
    address="$1"
else
    usage >&2
    exit 2
fi

project_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
case "$profile" in
    p4) firmware="${project_dir}/build/p4/heisha_panel_p4.bin" ;;
    s3) firmware="${project_dir}/build/s3/heisha_panel_s3.bin" ;;
esac
if [[ ! -f "$firmware" || ! -r "$firmware" || ! -s "$firmware" ]]; then
    echo "No readable firmware found: ${firmware}" >&2
    exit 1
fi
if ! command -v curl >/dev/null 2>&1; then
    echo "curl is not available." >&2
    exit 1
fi

case "$address" in
    http://*|https://*) base_url="$address" ;;
    *://*) echo "Use an HTTP or HTTPS address." >&2; exit 2 ;;
    *) base_url="http://$address" ;;
esac
endpoint="${base_url%/}/api/update"
response_file="$(mktemp "${TMPDIR:-/tmp}/heisha-ota-response.XXXXXX")"
trap 'rm -f -- "$response_file"' EXIT

printf 'Firmware: %s\nUpload to: %s\n' "$firmware" "$endpoint"
if ! status="$(curl --silent --show-error --fail-with-body \
    --connect-timeout 10 --max-time 150 \
    --request POST --header 'Content-Type: application/octet-stream' \
    --data-binary "@${firmware}" \
    --output "$response_file" --write-out '%{http_code}' \
    --url "$endpoint")"; then
    cat "$response_file"
    printf '\nUpload failed. Check the connection and firmware version before uploading again.\n' >&2
    exit 1
fi

cat "$response_file"
printf '\n'
if [[ "$status" != "202" ]]; then
    printf 'Unexpected HTTP status: %s; the OTA server must return 202 Accepted.\n' "$status" >&2
    exit 1
fi
echo "Update accepted. The panel is restarting; check the firmware version afterward."
