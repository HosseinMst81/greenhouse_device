#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "greenhouse_telemetry.h"
#include "greenhouse_time.h"
#include "greenhouse_validation.h"
#include "greenhouse_mqtt.h"
#include "greenhouse_telemetry_delivery_policy.h"

static const char *VALID_TIMESTAMP = "2026-12-11T00:00:00.000Z";
static const char *VALID_MESSAGE_ID = "550e8400-e29b-41d4-a716-446655440000";

typedef struct {
    unsigned int attempts;
    uint32_t delays[16];
    size_t delay_count;
    unsigned int succeed_on_attempt;
} fake_time_retry_t;

static esp_err_t fake_time_sync_attempt(void *context)
{
    fake_time_retry_t *fake = context;
    fake->attempts++;
    return fake->attempts >= fake->succeed_on_attempt ? ESP_OK : ESP_FAIL;
}

static void fake_time_retry_delay(uint32_t delay_ms, void *context)
{
    fake_time_retry_t *fake = context;
    assert(fake->delay_count < sizeof(fake->delays) / sizeof(fake->delays[0]));
    fake->delays[fake->delay_count++] = delay_ms;
}

typedef struct {
    char order[8];
    size_t order_length;
    uint64_t now_utc_milliseconds;
    size_t expired_count;
    esp_err_t time_error;
    esp_err_t expire_error;
    esp_err_t mqtt_error;
    unsigned int mqtt_calls;
} fake_delivery_cycle_t;

static fake_delivery_cycle_t s_fake_delivery_cycle;

static void record_delivery_step(fake_delivery_cycle_t *fake, char step)
{
    assert(fake->order_length < sizeof(fake->order));
    fake->order[fake->order_length++] = step;
}

static esp_err_t fake_delivery_get_time(uint64_t *now_utc_milliseconds)
{
    record_delivery_step(&s_fake_delivery_cycle, 'T');
    if (s_fake_delivery_cycle.time_error != ESP_OK) return s_fake_delivery_cycle.time_error;
    *now_utc_milliseconds = s_fake_delivery_cycle.now_utc_milliseconds;
    return ESP_OK;
}

static esp_err_t fake_delivery_expire(uint64_t now_utc_milliseconds, size_t *expired_count)
{
    (void)now_utc_milliseconds;
    record_delivery_step(&s_fake_delivery_cycle, 'E');
    if (s_fake_delivery_cycle.expire_error != ESP_OK) return s_fake_delivery_cycle.expire_error;
    *expired_count = s_fake_delivery_cycle.expired_count;
    return ESP_OK;
}

static esp_err_t fake_delivery_mqtt_ready(void)
{
    record_delivery_step(&s_fake_delivery_cycle, 'M');
    s_fake_delivery_cycle.mqtt_calls++;
    return s_fake_delivery_cycle.mqtt_error;
}

static void test_runtime_sntp_retry_policy(void)
{
    /* The main startup attempt already failed before the retry worker starts. */
    fake_time_retry_t retry = {.attempts = 1, .succeed_on_attempt = 2};
    greenhouse_time_retry_until_synced(fake_time_sync_attempt, fake_time_retry_delay, &retry);
    assert(retry.attempts == 2);
    assert(retry.delay_count == 1 && retry.delays[0] == 5000);

    retry = (fake_time_retry_t){.attempts = 1, .succeed_on_attempt = 10};
    greenhouse_time_retry_until_synced(fake_time_sync_attempt, fake_time_retry_delay, &retry);
    assert(retry.attempts == 10 && retry.delay_count == 9);
    assert(retry.delays[0] == 5000);
    assert(retry.delays[1] == 10000);
    assert(retry.delays[2] == 20000);
    assert(retry.delays[3] == 40000);
    assert(retry.delays[4] == 80000);
    assert(retry.delays[5] == 160000);
    assert(retry.delays[6] == 300000);
    assert(retry.delays[7] == 300000 && retry.delays[8] == 300000);
}

static void test_delivery_cycle_runs_expiration_before_mqtt(void)
{
    size_t expired_count = 0;
    s_fake_delivery_cycle = (fake_delivery_cycle_t){.time_error = ESP_ERR_INVALID_STATE};
    assert(greenhouse_telemetry_prepare_delivery_cycle(fake_delivery_get_time,
        fake_delivery_expire, fake_delivery_mqtt_ready, &expired_count) == ESP_ERR_INVALID_STATE);
    assert(strcmp(s_fake_delivery_cycle.order, "T") == 0);
    assert(s_fake_delivery_cycle.mqtt_calls == 0);

    s_fake_delivery_cycle = (fake_delivery_cycle_t){.expired_count = 2};
    assert(greenhouse_telemetry_prepare_delivery_cycle(fake_delivery_get_time,
        fake_delivery_expire, fake_delivery_mqtt_ready, &expired_count) == ESP_OK);
    assert(expired_count == 2);
    assert(strcmp(s_fake_delivery_cycle.order, "TE") == 0);
    assert(s_fake_delivery_cycle.mqtt_calls == 0);

    /* Offline expiry is committed before the disconnected MQTT check is attempted. */
    s_fake_delivery_cycle = (fake_delivery_cycle_t){.mqtt_error = ESP_ERR_INVALID_STATE};
    assert(greenhouse_telemetry_prepare_delivery_cycle(fake_delivery_get_time,
        fake_delivery_expire, fake_delivery_mqtt_ready, &expired_count) == ESP_ERR_INVALID_STATE);
    assert(strcmp(s_fake_delivery_cycle.order, "TEM") == 0);
    assert(s_fake_delivery_cycle.mqtt_calls == 1);
}

static void test_timestamp_validation(void)
{
    assert(greenhouse_time_is_valid_utc_timestamp(VALID_TIMESTAMP));
    assert(greenhouse_time_is_valid_utc_timestamp("2024-02-29T23:59:59.999Z"));
    assert(!greenhouse_time_is_valid_utc_timestamp("2025-02-29T12:00:00.000Z"));
    assert(!greenhouse_time_is_valid_utc_timestamp("2026-13-11T00:00:00.000Z"));
    assert(!greenhouse_time_is_valid_utc_timestamp("2026-12-11T24:00:00.000Z"));
    assert(!greenhouse_time_is_valid_utc_timestamp("2026-12-11T00:00:00+00:00"));
    assert(!greenhouse_time_is_valid_utc_timestamp("2019-12-31T23:59:59.000Z"));
    assert(!greenhouse_time_is_valid_utc_timestamp(NULL));
    uint64_t epoch_milliseconds = 0;
    assert(greenhouse_time_utc_timestamp_to_epoch_milliseconds(
        "2026-12-11T00:00:00.123Z", &epoch_milliseconds) == ESP_OK);
    assert(epoch_milliseconds == UINT64_C(1796947200123));
    assert(!greenhouse_time_utc_epoch_is_trusted(false, epoch_milliseconds));
    assert(!greenhouse_time_utc_epoch_is_trusted(true, UINT64_C(1577836799999)));
    assert(greenhouse_time_utc_epoch_is_trusted(true, UINT64_C(1577836800000)));
}

static void test_validation_message(void)
{
    char payload[160];
    const char expected[] =
        "{\"version\":1,\"event\":\"connectivity_check\",\"reportedAt\":\"2026-12-11T00:00:00.000Z\"}";
    assert(greenhouse_validation_build_message(VALID_TIMESTAMP, payload,
                                               sizeof(payload)) == ESP_OK);
    assert(strcmp(payload, expected) == 0);
    assert(greenhouse_validation_build_message("invalid", payload,
                                               sizeof(payload)) == ESP_ERR_INVALID_ARG);
    assert(greenhouse_validation_build_message(VALID_TIMESTAMP, payload, 8) ==
           ESP_ERR_INVALID_SIZE);
}

static void test_batch_packet(void)
{
    const greenhouse_telemetry_reading_t readings[] = {
        {"temp_ambient_1", 24.5},
        {"humidity_ambient_1", 90.0},
        {"co2_level", 1200.0},
    };
    char payload[512];
    size_t payload_length = 0;
    const char expected[] =
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"readings\":["
        "{\"metric\":\"temp_ambient_1\",\"value\":24.5},"
        "{\"metric\":\"humidity_ambient_1\",\"value\":90},"
        "{\"metric\":\"co2_level\",\"value\":1200}]}";
    assert(greenhouse_telemetry_build_batch_packet(
               VALID_MESSAGE_ID, VALID_TIMESTAMP, readings, 3, payload, sizeof(payload),
               &payload_length) == ESP_OK);
    assert(payload_length == strlen(expected));
    assert(strcmp(payload, expected) == 0);

    char generated_id[37];
    char next_generated_id[37];
    assert(greenhouse_telemetry_generate_message_id(generated_id) == ESP_OK);
    assert(greenhouse_telemetry_generate_message_id(next_generated_id) == ESP_OK);
    assert(generated_id[14] == '4');
    assert(generated_id[19] == '8' || generated_id[19] == '9' ||
           generated_id[19] == 'a' || generated_id[19] == 'b');
    assert(strcmp(generated_id, next_generated_id) != 0);
    assert(greenhouse_telemetry_build_batch_packet(
        generated_id, VALID_TIMESTAMP, readings, 3, payload, sizeof(payload),
        &payload_length) == ESP_OK);

    assert(greenhouse_telemetry_build_batch_packet(
        "550e8400-e29b-11d4-a716-446655440000", VALID_TIMESTAMP, readings, 3,
        payload, sizeof(payload), &payload_length) == ESP_ERR_INVALID_ARG);
    char second_identity_packet[512];
    assert(greenhouse_telemetry_build_batch_packet(
        "550e8400-e29b-41d4-a716-446655440001", VALID_TIMESTAMP, readings, 3,
        second_identity_packet, sizeof(second_identity_packet), &payload_length) == ESP_OK);
    assert(strcmp(payload, second_identity_packet) != 0);
    const greenhouse_telemetry_reading_t escaped_metric[] = {{"metric \"quoted\"", 1.25}};
    assert(greenhouse_telemetry_build_batch_packet(
        VALID_MESSAGE_ID, VALID_TIMESTAMP, escaped_metric, 1, payload,
        sizeof(payload), &payload_length) == ESP_OK);
    assert(strstr(payload, "metric \\\"quoted\\\"") != NULL);

    const greenhouse_telemetry_reading_t duplicate[] = {
        {"temp_ambient_1", 24.5}, {"temp_ambient_1", 25.0},
    };
    assert(greenhouse_telemetry_build_batch_packet(
               VALID_MESSAGE_ID, VALID_TIMESTAMP, duplicate, 2, payload, sizeof(payload),
               &payload_length) == ESP_ERR_INVALID_ARG);

    const greenhouse_telemetry_reading_t unknown[] = {{"metric_unregistered", 1.0}};
    assert(greenhouse_telemetry_build_batch_packet(
               VALID_MESSAGE_ID, VALID_TIMESTAMP, unknown, 1, payload, sizeof(payload),
               &payload_length) == ESP_OK);

    const greenhouse_telemetry_reading_t nan_value[] = {{"temp_ambient_1", NAN}};
    assert(greenhouse_telemetry_build_batch_packet(
               VALID_MESSAGE_ID, VALID_TIMESTAMP, nan_value, 1, payload, sizeof(payload),
               &payload_length) == ESP_ERR_INVALID_ARG);

    const greenhouse_telemetry_reading_t infinity_value[] = {{"co2_level", INFINITY}};
    assert(greenhouse_telemetry_build_batch_packet(
               VALID_MESSAGE_ID, VALID_TIMESTAMP, infinity_value, 1, payload, sizeof(payload),
               &payload_length) == ESP_ERR_INVALID_ARG);

    const greenhouse_telemetry_reading_t invalid_metric[] = {{"   ", 24.5}};
    assert(greenhouse_telemetry_build_batch_packet(
               VALID_MESSAGE_ID, VALID_TIMESTAMP, invalid_metric, 1, payload, sizeof(payload),
               &payload_length) == ESP_ERR_INVALID_ARG);

    const greenhouse_telemetry_reading_t invalid_metric_length[] = {
        {"this_metric_identifier_is_far_too_long_to_be_valid_and_exceeds_the_one_hundred_character_limit_for_metric_names_because_it_is_deliberately_longer_than_the_backend_contract_allows", 1.0},
    };
    assert(greenhouse_telemetry_build_batch_packet(
               VALID_MESSAGE_ID, VALID_TIMESTAMP, invalid_metric_length, 1, payload, sizeof(payload),
               &payload_length) == ESP_ERR_INVALID_ARG);

    greenhouse_telemetry_reading_t maximum_readings[32];
    char metric_names[32][16];
    for (size_t index = 0; index < 32; ++index) {
        snprintf(metric_names[index], sizeof(metric_names[index]), "metric_%02u",
                 (unsigned int)index);
        maximum_readings[index].metric = metric_names[index];
        maximum_readings[index].value = (double)index;
    }
    char maximum_payload[4096];
    assert(greenhouse_telemetry_build_batch_packet(
               VALID_MESSAGE_ID, VALID_TIMESTAMP, maximum_readings, 32, maximum_payload,
               sizeof(maximum_payload),
               &payload_length) == ESP_OK);

    greenhouse_telemetry_reading_t too_many[33];
    for (size_t index = 0; index < 33; ++index) {
        too_many[index] = readings[index % 3];
    }
    assert(greenhouse_telemetry_build_batch_packet(
               VALID_MESSAGE_ID, VALID_TIMESTAMP, too_many, 33, payload, sizeof(payload),
               &payload_length) == ESP_ERR_INVALID_ARG);

    assert(greenhouse_telemetry_build_batch_packet(
               VALID_MESSAGE_ID, "bad timestamp", readings, 3, payload, sizeof(payload),
               &payload_length) == ESP_ERR_INVALID_ARG);
    assert(greenhouse_telemetry_build_batch_packet(
               VALID_MESSAGE_ID, VALID_TIMESTAMP, readings, 3, payload, 8,
               &payload_length) == ESP_ERR_INVALID_SIZE);
    assert(greenhouse_telemetry_build_batch_packet(
               VALID_MESSAGE_ID, VALID_TIMESTAMP, readings, 0, payload, sizeof(payload),
               &payload_length) == ESP_ERR_INVALID_ARG);
}

static void test_terminal_ack_parser(void)
{
    const char done_json[] =
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"DONE\"}";
    const char drop_json[] =
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\","
        "\"outcome\":\"DROP\",\"reason\":\"VALIDATION_FAILED\","
        "\"rejected\":[{\"metric\":\"co2_level\",\"value\":1200,\"reason\":\"OUT_OF_RANGE\"}]}";
    greenhouse_telemetry_ack_message_t ack;
    assert(greenhouse_telemetry_parse_ack(done_json, strlen(done_json), &ack) == ESP_OK);
    assert(ack.outcome == GREENHOUSE_TELEMETRY_ACK_DONE);
    assert(strcmp(ack.message_id, VALID_MESSAGE_ID) == 0);
    assert(strcmp(ack.recorded_at, VALID_TIMESTAMP) == 0);
    assert(!ack.has_reason && !ack.has_rejected);
    assert(greenhouse_telemetry_parse_ack(drop_json, strlen(drop_json), &ack) == ESP_OK);
    assert(ack.outcome == GREENHOUSE_TELEMETRY_ACK_DROP);
    assert(ack.has_reason && strcmp(ack.reason, "VALIDATION_FAILED") == 0);
    assert(ack.has_rejected && ack.rejected_count == 1);

    const char *invalid_payloads[] = {
        "not-json",
        "{\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"DONE\"}",
        "{\"version\":1,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"DONE\"}",
        "{\"version\":2,\"messageId\":\"bad\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"DONE\"}",
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00+00:00\",\"outcome\":\"DONE\"}",
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"UNKNOWN\"}",
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"DONE\",\"reason\":7}",
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"DONE\",\"rejected\":{}}",
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"DROP\",\"rejected\":[\"bad\"]}",
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"DROP\",\"rejected\":[{\"metric\":\"co2_level\",\"reason\":\"RANGE\"}]}",
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"DROP\",\"rejected\":[{\"metric\":\"co2_level\",\"value\":1200,\"reason\":7}]}",
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"DROP\",\"rejected\":[{\"metric\":\"co2_level\",\"value\":1200,\"reason\":\"OUT_OF_BOUNDS\"}]}",
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"DONE\"} trailing",
        "DONE",
    };
    for (size_t index = 0; index < sizeof(invalid_payloads) / sizeof(invalid_payloads[0]); ++index) {
        assert(greenhouse_telemetry_parse_ack(invalid_payloads[index],
                                              strlen(invalid_payloads[index]),
                                              &ack) == ESP_ERR_INVALID_RESPONSE);
    }
    assert(greenhouse_telemetry_parse_ack(NULL, 0, &ack) == ESP_ERR_INVALID_ARG);
    assert(greenhouse_telemetry_parse_ack(done_json, strlen(done_json), NULL) == ESP_ERR_INVALID_ARG);
    char oversized_payload[8193] = {0};
    assert(greenhouse_telemetry_parse_ack(oversized_payload, sizeof(oversized_payload),
                                          &ack) == ESP_ERR_INVALID_ARG);
}

static void test_ack_transaction_state(void)
{
    const char done_json[] =
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"DONE\"}";
    const char unrelated_json[] =
        "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440001\",\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"outcome\":\"DONE\"}";
    greenhouse_telemetry_ack_message_t done;
    greenhouse_telemetry_ack_message_t unrelated;
    greenhouse_telemetry_transaction_t transaction = {0};
    assert(greenhouse_telemetry_parse_ack(done_json, strlen(done_json), &done) == ESP_OK);
    assert(greenhouse_telemetry_parse_ack(unrelated_json, strlen(unrelated_json), &unrelated) == ESP_OK);

    assert(greenhouse_telemetry_transaction_begin(&transaction, VALID_MESSAGE_ID, VALID_TIMESTAMP) == ESP_OK);
    assert(greenhouse_telemetry_transaction_begin(&transaction, VALID_MESSAGE_ID, VALID_TIMESTAMP) == ESP_ERR_INVALID_STATE);
    assert(!greenhouse_telemetry_transaction_accept_ack(&transaction, &unrelated));
    assert(transaction.state == GREENHOUSE_TELEMETRY_WAITING_FOR_ACK);
    assert(greenhouse_telemetry_transaction_accept_ack(&transaction, &done));
    assert(transaction.state == GREENHOUSE_TELEMETRY_ACK_COMPLETED_DONE);
    assert(!greenhouse_telemetry_transaction_accept_ack(&transaction, &done));
    assert(!greenhouse_telemetry_transaction_end(
        &transaction, GREENHOUSE_TELEMETRY_ACK_TIMED_OUT));

    greenhouse_telemetry_ack_message_t invalid_outcome = done;
    invalid_outcome.outcome = (greenhouse_telemetry_ack_t)99;
    assert(greenhouse_telemetry_transaction_begin(&transaction, VALID_MESSAGE_ID, VALID_TIMESTAMP) == ESP_OK);
    assert(!greenhouse_telemetry_transaction_accept_ack(&transaction, &invalid_outcome));
    assert(transaction.state == GREENHOUSE_TELEMETRY_WAITING_FOR_ACK);
    greenhouse_telemetry_ack_message_t unrelated_id = done;
    memcpy(unrelated_id.message_id, "550e8400-e29b-41d4-a716-446655440001", 37);
    assert(!greenhouse_telemetry_transaction_accept_ack(&transaction, &unrelated_id));

    assert(greenhouse_telemetry_transaction_end(&transaction, GREENHOUSE_TELEMETRY_ACK_TIMED_OUT));
    assert(transaction.state == GREENHOUSE_TELEMETRY_ACK_TIMED_OUT);
    assert(!greenhouse_telemetry_transaction_accept_ack(&transaction, &done));

    assert(greenhouse_telemetry_transaction_begin(&transaction, VALID_MESSAGE_ID, VALID_TIMESTAMP) == ESP_OK);
    assert(greenhouse_telemetry_transaction_end(&transaction, GREENHOUSE_TELEMETRY_ACK_DISCONNECTED));
    assert(transaction.state == GREENHOUSE_TELEMETRY_ACK_DISCONNECTED);
    assert(!greenhouse_telemetry_transaction_end(&transaction, GREENHOUSE_TELEMETRY_ACK_TIMED_OUT));
    assert(greenhouse_telemetry_transaction_begin(&transaction, VALID_MESSAGE_ID, "invalid") == ESP_ERR_INVALID_ARG);
}

static void test_reconnect_backoff(void)
{
    assert(greenhouse_mqtt_reconnect_delay_ms(1000, 16000, 1, 0) == 1000);
    assert(greenhouse_mqtt_reconnect_delay_ms(1000, 16000, 2, 0) == 2000);
    assert(greenhouse_mqtt_reconnect_delay_ms(1000, 16000, 3, 0) == 4000);
    assert(greenhouse_mqtt_reconnect_delay_ms(1000, 16000, 4, 0) == 8000);
    assert(greenhouse_mqtt_reconnect_delay_ms(1000, 16000, 5, 0) == 16000);
    assert(greenhouse_mqtt_reconnect_delay_ms(1000, 16000, 9, UINT32_MAX) <= 16000);
    assert(greenhouse_mqtt_reconnect_delay_ms(1000, 16000, 1, UINT32_MAX) <= 1250);
    assert(greenhouse_mqtt_reconnect_delay_ms(1000, 16000, 1, UINT32_MAX) >= 1000);
    assert(greenhouse_mqtt_reconnect_delay_ms(0, 16000, 1, 0) == 0);
    assert(greenhouse_mqtt_reconnect_delay_ms(2000, 1000, 1, 0) == 0);
    assert(greenhouse_mqtt_reconnect_delay_ms(1000, 16000, 0, 0) == 0);
}

static void test_durable_record_lifecycle(void)
{
    greenhouse_telemetry_record_state_t state = GREENHOUSE_TELEMETRY_RECORD_CREATED;
    assert(!greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, &state));
    assert(state == GREENHOUSE_TELEMETRY_RECORD_CREATED);
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PERSISTED, &state));
    assert(state == GREENHOUSE_TELEMETRY_RECORD_PERSISTED);
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, &state));
    assert(state == GREENHOUSE_TELEMETRY_RECORD_PUBLISHING);
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, &state));
    assert(state == GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_PUBACK);
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, &state));
    assert(state == GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_BACKEND_ACK);

    /* PUBACK is transport progress; only a terminal application ACK can finish. */
    assert(!greenhouse_telemetry_record_transition(
        GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_PUBACK,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DONE, &state));
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_TIMEOUT, &state));
    assert(state == GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING);
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, &state));
    assert(state == GREENHOUSE_TELEMETRY_RECORD_PUBLISHING);
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, &state));
    assert(state == GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_PUBACK);
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, &state));
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DROP, &state));
    assert(state == GREENHOUSE_TELEMETRY_RECORD_DROPPED);
    assert(!greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, &state));
    assert(!greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DONE, &state));
    assert(!greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PERSISTED, NULL));

    state = GREENHOUSE_TELEMETRY_RECORD_PERSISTED;
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, &state));
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_DISCONNECTED, &state));
    assert(state == GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING);
    assert(!greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DONE, &state));

    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, &state));
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, &state));
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, &state));
    assert(greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DONE, &state));
    assert(state == GREENHOUSE_TELEMETRY_RECORD_COMPLETED);
    assert(!greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, &state));
    assert(!greenhouse_telemetry_record_transition(
        state, GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DROP, &state));
}

int main(void)
{
    test_timestamp_validation();
    test_runtime_sntp_retry_policy();
    test_delivery_cycle_runs_expiration_before_mqtt();
    test_validation_message();
    test_batch_packet();
    test_terminal_ack_parser();
    test_ack_transaction_state();
    test_reconnect_backoff();
    test_durable_record_lifecycle();
    puts("PASS: runtime SNTP retry, expiration-before-MQTT ordering, timestamp, validation, batch, ACK, reconnect, and lifecycle tests");
    return 0;
}
