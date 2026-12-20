#!/usr/bin/env bash
set -e

cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
project_dir="$PWD"
if [[ $# -gt 1 ]]; then
    echo "Usage: $0 [desktop|android|p4|s3]" >&2
    exit 2
fi
case "${1:-desktop}" in
    desktop) ;;
    android) exec bash "$project_dir/targets/android/build.sh" ;;
    p4) chip=esp32p4 ;;
    s3) chip=esp32s3 ;;
    -h|--help) echo "Usage: $0 [desktop|android|p4|s3] (default: desktop)"; exit 0 ;;
    *) echo "Unknown profile: $1. Choose desktop, android, p4, or s3." >&2; exit 2 ;;
esac
profile="${1:-desktop}"
project_path="$project_dir/targets/$profile"
output_path="$project_dir/build/$profile"
if [[ "$profile" == desktop ]]; then
    cmake -S "$project_path" -B "$output_path"
    cmake --build "$output_path" --parallel
    exit 0
fi
idf_install_dir="${IDF_PATH:-$project_dir/../esp-idf}"
if [[ ! -f "$idf_install_dir/export.sh" ]]; then
    echo "ESP-IDF not found. Activate ESP-IDF with: source /path/to/esp-idf/export.sh" >&2
    echo "Alternatively, place esp-idf next to this project or set IDF_PATH to its installation directory." >&2
    exit 1
fi
# Always pass the version, even on incremental builds after switching tags.
version=dev
release_tag=${HEISHA_RELEASE_TAG:-}
tag_pattern='^v[0-9]+\.[0-9]+\.[0-9]+$'
if commit=$(git rev-parse --verify HEAD 2>/dev/null); then
    version="dev-${commit:0:12}"
    changes=$(git status --porcelain -- . ':(exclude)prints' ':(exclude)wall-mount')
    if [[ -n "$changes" ]]; then
        version+="-dirty"
    elif [[ -z "$release_tag" ]]; then
        # A commit can have several tags. Prefer the highest release version.
        tags=$(git tag --points-at HEAD --sort=-version:refname)
        while IFS= read -r tag; do
            if [[ "$tag" =~ $tag_pattern ]]; then
                release_tag=$tag
                break
            fi
        done <<< "$tags"
    fi
fi
if [[ -n "$release_tag" ]]; then
    if [[ ! "$release_tag" =~ $tag_pattern || ${#release_tag} -gt 32 ||
          -n "${changes:-}" || -z "${commit:-}" ]] ||
       [[ "$(git rev-parse --verify "refs/tags/$release_tag^{commit}")" != "$commit" ]]; then
        echo "Expected a clean checkout of the specified vMAJOR.MINOR.PATCH tag (max 31 version characters)." >&2
        exit 1
    fi
    version=${release_tag#v}
fi
echo "Building $profile firmware version $version"
source "$idf_install_dir/export.sh"
idf.py -C "$project_path" -B "$output_path" -D "IDF_TARGET=$chip" -D "PROJECT_VER=$version" build
cd "$output_path"
esptool --chip "$chip" merge-bin -o "heisha_panel_${profile}_factory.bin" @flash_args
