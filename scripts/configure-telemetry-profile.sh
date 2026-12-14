#!/bin/sh
set -eu

case "${1:-}" in
    15) interval=15 ;;
    60) interval=60 ;;
    *) echo "Usage: $0 {15|60}" >&2; exit 2 ;;
esac

project_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
source_config="$project_dir/sdkconfig"
profile_config="$project_dir/sdkconfig.dev-${interval}s"
build_dir="$project_dir/build-dev-${interval}s"

if [ ! -f "$source_config" ]; then
    echo "Missing $source_config. Configure the existing Device identity and Wi-Fi first." >&2
    exit 1
fi
if ! command -v idf.py >/dev/null 2>&1; then
    echo "idf.py is not on PATH. Activate the project's ESP-IDF 6.1.1 environment first." >&2
    exit 1
fi

# Preserve the currently provisioned Device identity, key and Wi-Fi settings in
# an ignored profile-local sdkconfig. Never print or commit this file.
cp "$source_config" "$profile_config"
python3 - "$profile_config" "$interval" <<'PY'
import pathlib
import re
import sys

path = pathlib.Path(sys.argv[1])
interval = sys.argv[2]
lines = path.read_text().splitlines()

def set_config(name: str, value: str) -> None:
    global lines
    pattern = re.compile(rf"^(?:# {re.escape(name)} is not set|{re.escape(name)}=.*)$")
    replacement = f"{name}={value}"
    matches = [i for i, line in enumerate(lines) if pattern.match(line)]
    if matches:
        first = matches[0]
        lines[first] = replacement
        for index in reversed(matches[1:]):
            del lines[index]
    else:
        lines.append(replacement)

set_config("CONFIG_GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS", "y")
set_config("CONFIG_GREENHOUSE_TELEMETRY_SAMPLE_INTERVAL_SECONDS", interval)
# These profiles reuse the already commissioned Device's operational key.
# The one-time validation topic is authorized only for validation-only keys.
set_config("CONFIG_GREENHOUSE_MQTT_RUN_COMMISSIONING_VALIDATION", "n")
path.write_text("\n".join(lines) + "\n")
PY

idf.py -B "$build_dir" -D "SDKCONFIG=$profile_config" reconfigure
grep -qx "CONFIG_GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS=y" "$profile_config"
grep -qx "CONFIG_GREENHOUSE_TELEMETRY_SAMPLE_INTERVAL_SECONDS=$interval" "$profile_config"
grep -Eq '^(CONFIG_GREENHOUSE_MQTT_RUN_COMMISSIONING_VALIDATION=n|# CONFIG_GREENHOUSE_MQTT_RUN_COMMISSIONING_VALIDATION is not set)$' "$profile_config"
grep -qx "#define CONFIG_GREENHOUSE_TELEMETRY_SAMPLE_INTERVAL_SECONDS $interval" \
    "$build_dir/config/sdkconfig.h"

idf.py -B "$build_dir" -D "SDKCONFIG=$profile_config" build
strings "$build_dir/greenhouse_device.elf" | grep -Fqx "sampling_interval_seconds=$interval"

printf 'Verified development profile: interval=%ss synthetic_provider=enabled\n' "$interval"
printf 'Generated config: %s\nBuild: %s\n' "$profile_config" "$build_dir"
