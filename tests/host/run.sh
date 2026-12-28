#!/bin/sh
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cjson_dir="$repo_root/managed_components/espressif__cjson/cJSON"
binary_path="${TMPDIR:-/tmp}/greenhouse_protocol_tests"
journal_binary_path="${TMPDIR:-/tmp}/greenhouse_journal_tests"
sampling_binary_path="${TMPDIR:-/tmp}/greenhouse_sampling_schedule_tests"
sensor_binary_path="${TMPDIR:-/tmp}/greenhouse_sensor_batch_tests"
provider_binary_path="${TMPDIR:-/tmp}/greenhouse_sensor_provider_tests"
physical_provider_binary_path="${TMPDIR:-/tmp}/greenhouse_physical_sensor_provider_tests"
am2301_binary_path="${TMPDIR:-/tmp}/greenhouse_am2301_tests"
ack_gate_binary_path="${TMPDIR:-/tmp}/greenhouse_ack_gate_tests"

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

cc -std=c11 -Wall -Wextra -Werror \
    -I"$repo_root/components/greenhouse_telemetry/include" \
    "$repo_root/tests/host/test_ack_gate.c" \
    "$repo_root/components/greenhouse_telemetry/greenhouse_telemetry_ack_gate.c" \
    -o "$ack_gate_binary_path"

"$ack_gate_binary_path"
rm -f "$ack_gate_binary_path"

cc -std=c11 -Wall -Wextra -Werror \
    -I"$repo_root/components/greenhouse_sampling/include" \
    "$repo_root/tests/host/test_sampling_schedule.c" \
    "$repo_root/components/greenhouse_sampling/greenhouse_sampling_schedule.c" \
    -o "$sampling_binary_path"

"$sampling_binary_path"
rm -f "$sampling_binary_path"

cc -std=c11 -Wall -Wextra -Werror \
    -I"$repo_root/tests/host/stubs" \
    -I"$repo_root/components/greenhouse_sampling/include" \
    "$repo_root/tests/host/test_sensor_batch.c" \
    "$repo_root/components/greenhouse_sampling/greenhouse_sensor_batch.c" \
    -lm -o "$sensor_binary_path"

"$sensor_binary_path"
rm -f "$sensor_binary_path"

cc -std=c11 -Wall -Wextra -Werror \
    -I"$repo_root/tests/host/stubs" \
    -I"$repo_root/components/greenhouse_sampling/include" \
    "$repo_root/tests/host/test_am2301.c" \
    "$repo_root/components/greenhouse_sampling/greenhouse_am2301_protocol.c" \
    -lm -o "$am2301_binary_path"

"$am2301_binary_path"
rm -f "$am2301_binary_path"

cc -std=c11 -Wall -Wextra -Werror \
    -I"$repo_root/tests/host/stubs" \
    -I"$repo_root/components/greenhouse_sampling/include" \
    "$repo_root/tests/host/test_sensor_provider.c" \
    "$repo_root/components/greenhouse_sampling/greenhouse_sensor_provider_simulated.c" \
    "$repo_root/components/greenhouse_sampling/greenhouse_sensor_batch.c" \
    -DCONFIG_GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS=1 \
    -lm -o "$provider_binary_path"

"$provider_binary_path"
rm -f "$provider_binary_path"

relay_binary_path="${TMPDIR:-/tmp}/greenhouse_relay_tests"
cc -std=c11 -Wall -Wextra -Werror \
    -DCONFIG_GREENHOUSE_RELAY_GPIO_ENABLE=1 -DCONFIG_GREENHOUSE_RELAY_GPIO=16 \
    -DCONFIG_GREENHOUSE_RELAY_STARTUP_TEST=1 -DCONFIG_GREENHOUSE_RELAY_STARTUP_TEST_CYCLES=3 \
    -I"$repo_root/tests/host/relay_stubs" \
    -I"$repo_root/tests/host/stubs" \
    -I"$repo_root/components/greenhouse_relay/include" \
    "$repo_root/tests/host/test_relay.c" \
    "$repo_root/components/greenhouse_relay/greenhouse_relay.c" \
    -o "$relay_binary_path"

"$relay_binary_path"
rm -f "$relay_binary_path"

relay_safe_binary_path="${TMPDIR:-/tmp}/greenhouse_relay_safe_startup_tests"
cc -std=c11 -Wall -Wextra -Werror \
    -DCONFIG_GREENHOUSE_RELAY_GPIO_ENABLE=1 -DCONFIG_GREENHOUSE_RELAY_GPIO=16 \
    -DCONFIG_GREENHOUSE_RELAY_STARTUP_TEST=0 \
    -I"$repo_root/tests/host/relay_stubs" \
    -I"$repo_root/tests/host/stubs" \
    -I"$repo_root/components/greenhouse_relay/include" \
    "$repo_root/tests/host/test_relay.c" \
    "$repo_root/components/greenhouse_relay/greenhouse_relay.c" \
    -o "$relay_safe_binary_path"

"$relay_safe_binary_path"
rm -f "$relay_safe_binary_path"

cc -std=c11 -Wall -Wextra -Werror \
    -I"$repo_root/tests/host/stubs" \
    -I"$repo_root/components/greenhouse_sampling/include" \
    -I"$repo_root/components/greenhouse_ds18b20/include" \
    "$repo_root/tests/host/test_sensor_provider_am2301.c" \
    "$repo_root/components/greenhouse_sampling/greenhouse_sensor_provider_am2301.c" \
    "$repo_root/components/greenhouse_sampling/greenhouse_sensor_provider_simulated.c" \
    "$repo_root/components/greenhouse_sampling/greenhouse_sensor_batch.c" \
    -DCONFIG_GREENHOUSE_SENSOR_PROVIDER_PHYSICAL=1 \
    -DCONFIG_GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS=0 \
    -DCONFIG_GREENHOUSE_DS18B20_DATA_GPIO=32 \
    -lm -o "$physical_provider_binary_path"

"$physical_provider_binary_path"
rm -f "$physical_provider_binary_path"

"$repo_root/tests/host/test_sampling_startup.sh"

cc -std=c11 -Wall -Wextra -Werror \
    -I"$repo_root/tests/host/stubs" \
    -I"$repo_root/components/greenhouse_sampling/include" \
    "$repo_root/tests/host/test_sensor_provider.c" \
    "$repo_root/components/greenhouse_sampling/greenhouse_sensor_provider_simulated.c" \
    -o "$provider_binary_path"

"$provider_binary_path"
rm -f "$provider_binary_path"
