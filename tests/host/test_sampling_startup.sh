#!/bin/sh
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
main_file="$repo_root/main/main.c"
sampling_file="$repo_root/components/greenhouse_sampling/greenhouse_sampling.c"
kconfig_file="$repo_root/components/greenhouse_telemetry/Kconfig"
mqtt_kconfig_file="$repo_root/components/greenhouse_mqtt/Kconfig"

telemetry_line=$(grep -n 'greenhouse_telemetry_start()' "$main_file" | head -1 | cut -d: -f1)
sampling_line=$(grep -n 'greenhouse_sampling_start()' "$main_file" | head -1 | cut -d: -f1)
test -n "$telemetry_line" && test -n "$sampling_line"
test "$telemetry_line" -lt "$sampling_line"

delay_line=$(grep -n 'vTaskDelayUntil(&cycle_anchor, interval)' "$sampling_file" | cut -d: -f1)
provider_line=$(grep -n 'provider->read_batch(provider->context, &batch)' "$sampling_file" | cut -d: -f1)
test -n "$delay_line" && test -n "$provider_line"
test "$delay_line" -lt "$provider_line"
grep -q 'CONFIG_GREENHOUSE_TELEMETRY_SAMPLE_INTERVAL_SECONDS \* 1000U' "$sampling_file"
grep -q 'greenhouse_sampling_advance_anchor(cycle_anchor, now, interval)' "$sampling_file"
grep -q 'greenhouse_am2301_sensor_provider_init()' "$sampling_file"
grep -q 'greenhouse_ds18b20' "$repo_root/components/greenhouse_sampling/CMakeLists.txt"
grep -q 'temp_probe_1' "$repo_root/components/greenhouse_sampling/greenhouse_sensor_provider_am2301.c"
! grep -q 'greenhouse_telemetry_send_test_batch' "$sampling_file"

grep -q 'default GREENHOUSE_SENSOR_PROVIDER_NONE' "$kconfig_file"
grep -q 'range 15 3600' "$kconfig_file"
grep -q 'default 60' "$kconfig_file"
grep -q 'config GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS' "$kconfig_file"
grep -q 'config GREENHOUSE_MQTT_RUN_COMMISSIONING_VALIDATION' "$mqtt_kconfig_file"
grep -q 'default n' "$mqtt_kconfig_file"
grep -q '#if CONFIG_GREENHOUSE_MQTT_RUN_COMMISSIONING_VALIDATION' "$main_file"
grep -q 'Commissioning validation disabled by build configuration' "$main_file"

echo 'PASS: automatic sampling initializes the physical AM2301/optional DS18B20 provider, waits before first acquisition, uses configured monotonic scheduling, and leaves production provider selection safe'
