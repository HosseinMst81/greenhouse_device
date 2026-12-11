#!/bin/sh
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
binary_path="${TMPDIR:-/tmp}/greenhouse_protocol_tests"

cc -std=c11 -Wall -Wextra -Werror \
    -I"$repo_root/tests/host/stubs" \
    -I"$repo_root/components/greenhouse_time/include" \
    -I"$repo_root/components/greenhouse_mqtt/include" \
    -I"$repo_root/components/greenhouse_telemetry/include" \
    -I"$repo_root/components/greenhouse_validation/include" \
    "$repo_root/tests/host/test_protocol.c" \
    "$repo_root/components/greenhouse_time/greenhouse_time_format.c" \
    "$repo_root/components/greenhouse_mqtt/greenhouse_mqtt_backoff.c" \
    "$repo_root/components/greenhouse_telemetry/greenhouse_telemetry_protocol.c" \
    "$repo_root/components/greenhouse_validation/greenhouse_validation_protocol.c" \
    -lm -o "$binary_path"

"$binary_path"
rm -f "$binary_path"
