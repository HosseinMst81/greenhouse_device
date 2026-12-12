#!/bin/sh
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cjson_dir="$repo_root/managed_components/espressif__cjson/cJSON"
binary_path="${TMPDIR:-/tmp}/greenhouse_protocol_tests"
journal_binary_path="${TMPDIR:-/tmp}/greenhouse_journal_tests"

if [ ! -f "$cjson_dir/cJSON.c" ]; then
    echo "Run an ESP-IDF configure/build first to resolve the espressif/cjson component." >&2
    exit 1
fi

cc -std=c11 -Wall -Wextra -Werror \
    -I"$cjson_dir" \
    -I"$repo_root/tests/host/stubs" \
    -I"$repo_root/components/greenhouse_time/include" \
    -I"$repo_root/components/greenhouse_mqtt/include" \
    -I"$repo_root/components/greenhouse_telemetry/include" \
    -I"$repo_root/components/greenhouse_validation/include" \
    "$repo_root/tests/host/test_protocol.c" \
    "$repo_root/components/greenhouse_time/greenhouse_time_format.c" \
    "$repo_root/components/greenhouse_time/greenhouse_time_retry.c" \
    "$cjson_dir/cJSON.c" \
    "$repo_root/components/greenhouse_mqtt/greenhouse_mqtt_backoff.c" \
    "$repo_root/components/greenhouse_telemetry/greenhouse_telemetry_protocol.c" \
    "$repo_root/components/greenhouse_telemetry/greenhouse_telemetry_delivery_policy.c" \
    "$repo_root/components/greenhouse_validation/greenhouse_validation_protocol.c" \
    -lm -o "$binary_path"

"$binary_path"
rm -f "$binary_path"

cc -std=c11 -Wall -Wextra -Werror \
    -I"$cjson_dir" \
    -I"$repo_root/tests/host/stubs" \
    -I"$repo_root/components/greenhouse_time/include" \
    -I"$repo_root/components/greenhouse_telemetry/include" \
    "$repo_root/tests/host/test_journal.c" \
    "$repo_root/components/greenhouse_telemetry/greenhouse_telemetry_journal.c" \
    "$repo_root/components/greenhouse_telemetry/greenhouse_telemetry_protocol.c" \
    "$repo_root/components/greenhouse_telemetry/greenhouse_telemetry_delivery_policy.c" \
    "$cjson_dir/cJSON.c" \
    "$repo_root/components/greenhouse_time/greenhouse_time_format.c" \
    -lm -o "$journal_binary_path"

"$journal_binary_path"
rm -f "$journal_binary_path"
