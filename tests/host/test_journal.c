#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greenhouse_telemetry_journal.h"
#include "greenhouse_telemetry_delivery_policy.h"

#define FLASH_SIZE (0x270000U)
#define SECTOR_SIZE 4096U

typedef struct {
    uint8_t bytes[FLASH_SIZE];
    int fail_operation;
    int operation_count;
    size_t partial_write_bytes;
    size_t partial_erase_bytes;
    size_t corrupt_write_offset;
    bool corrupt_write_once;
    size_t io_boundary_size;
    bool reject_page_crossing;
} fake_flash_t;

static greenhouse_telemetry_journal_t *s_offline_expiry_journal;
static uint64_t s_offline_expiry_now;
static esp_err_t s_offline_expiry_mqtt_result;
static unsigned int s_offline_expiry_mqtt_calls;

static esp_err_t offline_expiry_get_time(uint64_t *now_utc_milliseconds)
{
    *now_utc_milliseconds = s_offline_expiry_now;
    return ESP_OK;
}

static esp_err_t offline_expiry_commit(uint64_t now_utc_milliseconds, size_t *expired_count)
{
    return greenhouse_telemetry_journal_expire(
        s_offline_expiry_journal, now_utc_milliseconds, expired_count);
}

static esp_err_t offline_expiry_mqtt_ready(void)
{
    s_offline_expiry_mqtt_calls++;
    return s_offline_expiry_mqtt_result;
}

static bool should_fail(fake_flash_t *flash)
{
    flash->operation_count++;
    return flash->fail_operation > 0 && flash->operation_count == flash->fail_operation;
}

static esp_err_t fake_read(void *context, size_t offset, void *data, size_t length)
{
    fake_flash_t *flash = context;
    if (offset > FLASH_SIZE || length > FLASH_SIZE - offset) return ESP_ERR_INVALID_SIZE;
    const size_t boundary = flash->io_boundary_size == 0 ? SECTOR_SIZE : flash->io_boundary_size;
    if (flash->reject_page_crossing && length > boundary - (offset % boundary)) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(data, flash->bytes + offset, length);
    return ESP_OK;
}

static esp_err_t fake_write(void *context, size_t offset, const void *data, size_t length)
{
    fake_flash_t *flash = context;
    if (offset > FLASH_SIZE || length > FLASH_SIZE - offset) return ESP_ERR_INVALID_SIZE;
    const size_t boundary = flash->io_boundary_size == 0 ? SECTOR_SIZE : flash->io_boundary_size;
    if (flash->reject_page_crossing && length > boundary - (offset % boundary)) {
        return ESP_ERR_INVALID_SIZE;
    }
    const uint8_t *source = data;
    const size_t write_length = should_fail(flash) && flash->partial_write_bytes < length
                                    ? flash->partial_write_bytes : length;
    for (size_t index = 0; index < write_length; ++index) {
        if ((flash->bytes[offset + index] & source[index]) != source[index]) return ESP_FAIL;
        flash->bytes[offset + index] &= source[index];
    }
    if (flash->corrupt_write_once && offset <= flash->corrupt_write_offset &&
        flash->corrupt_write_offset < offset + write_length) {
        flash->bytes[flash->corrupt_write_offset] &= 0xFEU;
        flash->corrupt_write_once = false;
    }
    if (write_length != length) return ESP_FAIL;
    return ESP_OK;
}

static esp_err_t fake_erase(void *context, size_t offset, size_t length)
{
    fake_flash_t *flash = context;
    if (offset > FLASH_SIZE || length > FLASH_SIZE - offset ||
        offset % SECTOR_SIZE != 0 || length % SECTOR_SIZE != 0) return ESP_ERR_INVALID_SIZE;
    const bool fail = should_fail(flash);
    const size_t erase_length = fail && flash->partial_erase_bytes < length
                                    ? flash->partial_erase_bytes : length;
    memset(flash->bytes + offset, 0xFF, erase_length);
    if (erase_length != length) return ESP_FAIL;
    return ESP_OK;
}

static void init_flash(fake_flash_t *flash)
{
    memset(flash, 0, sizeof(*flash));
    memset(flash->bytes, 0xFF, sizeof(flash->bytes));
    flash->partial_write_bytes = 7;
}

static void init_journal(greenhouse_telemetry_journal_t *journal, fake_flash_t *flash)
{
    const greenhouse_telemetry_journal_io_t io = {
        .context = flash,
        .size = FLASH_SIZE,
        .sector_size = SECTOR_SIZE,
        .read = fake_read,
        .write = fake_write,
        .erase = fake_erase,
    };
    assert(greenhouse_telemetry_journal_init(journal, &io) == ESP_OK);
}

static void enqueue(greenhouse_telemetry_journal_t *journal, const char *payload, uint64_t *id)
{
    static unsigned int timestamp_millis;
    char recorded_at[25];
    char message_id[37];
    snprintf(recorded_at, sizeof(recorded_at), "2026-12-11T00:00:00.%03uZ",
             timestamp_millis++ % 1000U);
    snprintf(message_id, sizeof(message_id), "550e8400-e29b-41d4-a716-%012x", timestamp_millis);
    const esp_err_t result = greenhouse_telemetry_journal_enqueue(
        journal, message_id, recorded_at, payload, strlen(payload), id);
    if (result != ESP_OK) fprintf(stderr, "enqueue failed: %d id=%s at=%s\n", result, message_id, recorded_at);
    assert(result == ESP_OK);
}

static void test_persist_reboot_and_terminal_states(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    assert(flash != NULL);
    init_flash(flash);
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);

    const char original[] = "{\"version\":1,\"recordedAt\":\"2026-12-11T00:00:00.000Z\",\"readings\":[{\"metric\":\"temp_ambient_1\",\"value\":24.5}]}";
    uint64_t first_id = 0;
    uint64_t second_id = 0;
    enqueue(journal, original, &first_id);
    enqueue(journal, "second immutable packet", &second_id);
    assert(first_id != second_id);

    char restored[512];
    size_t restored_length = 0;
    assert(greenhouse_telemetry_journal_read_payload(
        journal, first_id, restored, sizeof(restored), &restored_length) == ESP_OK);
    assert(restored_length == strlen(original));
    assert(strcmp(restored, original) == 0);

    assert(greenhouse_telemetry_journal_transition(journal, first_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, first_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, first_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, first_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DONE, NULL) == ESP_OK);

    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    greenhouse_telemetry_queue_record_t pending;
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == second_id);
    assert(strncmp(pending.message_id, "550e8400-e29b-41d4-a716-", 24) == 0);
    greenhouse_telemetry_queue_stats_t stats;
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.pending_count == 1 && stats.completed_count == 1);

    assert(greenhouse_telemetry_journal_transition(journal, second_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, second_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, second_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL) == ESP_OK);
    const char drop_ack[] = "{\"version\":2,\"messageId\":\"550e8400-e29b-41d4-a716-446655440000\",\"recordedAt\":\"2026-12-11T00:00:00.001Z\",\"outcome\":\"DROP\",\"reason\":\"NO_VALID_READINGS\",\"rejected\":[{\"metric\":\"co2_level\",\"value\":1200,\"reason\":\"OUT_OF_RANGE\"}]}";
    assert(greenhouse_telemetry_journal_transition_with_diagnostic(journal, second_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DROP, "NO_VALID_READINGS", drop_ack) == ESP_OK);
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.pending_count == 0 && stats.dropped_count == 1);
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_ERR_NOT_FOUND);
    greenhouse_telemetry_queue_record_t records[GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS];
    size_t record_count = 0;
    assert(greenhouse_telemetry_journal_list_records(journal, records,
        GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS, &record_count) == ESP_OK);
    assert(record_count == 2);
    assert(records[1].state == GREENHOUSE_TELEMETRY_RECORD_DROPPED);
    assert(strcmp(records[1].rejection_reason, "NO_VALID_READINGS") == 0);
    char restored_diagnostic[GREENHOUSE_TELEMETRY_QUEUE_DIAGNOSTIC_SIZE];
    size_t diagnostic_length = 0;
    assert(greenhouse_telemetry_journal_read_diagnostic(journal, second_id,
        restored_diagnostic, sizeof(restored_diagnostic), &diagnostic_length) == ESP_OK);
    assert(diagnostic_length == 0);
    assert(restored_diagnostic[0] == '\0');
    free(journal);
    free(flash);
}

static void test_torn_enqueue_is_not_recovered(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);
    const char original[] = "committed packet";
    uint64_t committed_id = 0;
    enqueue(journal, original, &committed_id);

    flash->fail_operation = flash->operation_count + 2;
    uint64_t torn_id = 0;
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "550e8400-e29b-41d4-a716-000000000009", "2026-12-11T00:00:01.000Z", "torn packet", 11, &torn_id) == ESP_FAIL);
    flash->fail_operation = 0;

    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    greenhouse_telemetry_queue_record_t pending;
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == committed_id);
    char restored[64];
    assert(greenhouse_telemetry_journal_read_payload(
        journal, committed_id, restored, sizeof(restored), NULL) == ESP_OK);
    assert(strcmp(restored, original) == 0);
    assert(greenhouse_telemetry_journal_read_payload(
        journal, committed_id + 1, restored, sizeof(restored), NULL) == ESP_ERR_NOT_FOUND);
    free(journal);
    free(flash);
}

static void test_reboot_converts_inflight_to_retry(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);
    uint64_t id = 0;
    enqueue(journal, "replay exactly these bytes", &id);
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL) == ESP_OK);

    flash->fail_operation = flash->operation_count + 3;
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DONE, NULL) == ESP_FAIL);
    flash->fail_operation = 0;
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    greenhouse_telemetry_queue_record_t pending;
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == id);
    assert(pending.state == GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING);
    assert(pending.retry_count == 1);
    free(journal);
    free(flash);
}

static void test_fixed_expiration_survives_reboot_and_terminal_commit(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);
    const char *recorded_at = "2026-12-11T00:00:00.123Z";
    uint64_t id = 0;
    assert(greenhouse_telemetry_journal_enqueue(journal,
        "550e8400-e29b-41d4-a716-000000000123", recorded_at,
        "immutable-expiry-payload", 24, &id) == ESP_OK);
    uint64_t later_id = 0;
    assert(greenhouse_telemetry_journal_enqueue(journal,
        "550e8400-e29b-41d4-a716-000000000124", "2026-12-12T00:00:00.000Z",
        "later-packet", 12, &later_id) == ESP_OK);
    greenhouse_telemetry_queue_record_t pending;
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    const uint64_t fixed_deadline = UINT64_C(1797033600123);
    assert(pending.expires_at == fixed_deadline);
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_FAILED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.expires_at == fixed_deadline && pending.retry_count == 1);
    assert(strcmp(pending.message_id, "550e8400-e29b-41d4-a716-000000000123") == 0);
    char unchanged_payload[64];
    assert(greenhouse_telemetry_journal_read_payload(journal, id,
        unchanged_payload, sizeof(unchanged_payload), NULL) == ESP_OK);
    assert(strcmp(unchanged_payload, "immutable-expiry-payload") == 0);

    /* A torn expiration commit leaves the original packet pending after reboot. */
    flash->fail_operation = flash->operation_count + 3;
    assert(greenhouse_telemetry_journal_expire(journal, fixed_deadline, NULL) != ESP_OK);
    flash->fail_operation = 0;
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.expires_at == fixed_deadline);
    assert(greenhouse_telemetry_journal_read_payload(journal, id,
        (char[64]){0}, 64, NULL) == ESP_OK);

    size_t expired = 0;
    assert(greenhouse_telemetry_journal_expire(journal, fixed_deadline - 1U, &expired) == ESP_OK);
    assert(expired == 0);
    s_offline_expiry_journal = journal;
    s_offline_expiry_now = fixed_deadline;
    s_offline_expiry_mqtt_result = ESP_ERR_INVALID_STATE;
    s_offline_expiry_mqtt_calls = 0;
    assert(greenhouse_telemetry_prepare_delivery_cycle(
        offline_expiry_get_time, offline_expiry_commit, offline_expiry_mqtt_ready,
        &expired) == ESP_OK);
    assert(expired == 1);
    assert(s_offline_expiry_mqtt_calls == 0);
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == later_id);
    flash->fail_operation = flash->operation_count + 1;
    assert(greenhouse_telemetry_journal_transition(journal, later_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_FAIL);
    flash->fail_operation = 0;
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    assert(greenhouse_telemetry_journal_transition(journal, later_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, later_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_FAILED, NULL) == ESP_OK);
    for (size_t iteration = 0; iteration < 220; ++iteration) {
        assert(greenhouse_telemetry_journal_transition(journal, later_id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, later_id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, later_id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL) == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, later_id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_TIMEOUT, NULL) == ESP_OK);
    }
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    greenhouse_telemetry_queue_stats_t stats;
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.expired_count == 0 && stats.pending_count == 1);
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == later_id);
    assert(greenhouse_telemetry_journal_read_payload(journal, id,
        unchanged_payload, sizeof(unchanged_payload), NULL) == ESP_ERR_NOT_FOUND);
    /* Expiration and compaction completed offline; reconnect cannot restore the retired packet. */
    s_offline_expiry_journal = journal;
    s_offline_expiry_mqtt_result = ESP_OK;
    assert(greenhouse_telemetry_prepare_delivery_cycle(
        offline_expiry_get_time, offline_expiry_commit, offline_expiry_mqtt_ready,
        &expired) == ESP_OK);
    assert(expired == 0 && s_offline_expiry_mqtt_calls == 1);
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == later_id);
    s_offline_expiry_journal = NULL;
    free(journal);
    free(flash);
}

static void test_storage_write_failure_and_committed_crc_corruption(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);
    flash->fail_operation = flash->operation_count + 1;
    uint64_t id = 0;
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "550e8400-e29b-41d4-a716-000000000001", "2026-12-11T00:00:00.100Z", "not-written", 11, &id) == ESP_FAIL);
    flash->fail_operation = 0;
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    greenhouse_telemetry_queue_stats_t stats;
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.pending_count == 0);
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "550e8400-e29b-41d4-a716-000000000002", "2026-12-11T00:00:00.101Z", "crc-protected-packet", 20, &id) == ESP_OK);
    uint64_t intact_id = 0;
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "550e8400-e29b-41d4-a716-000000000012", "2026-12-11T00:00:00.102Z", "intact-after-corruption", 23, &intact_id) == ESP_OK);

    const char needle[] = "crc-protected-packet";
    size_t found = FLASH_SIZE;
    for (size_t offset = 0; offset + sizeof(needle) <= FLASH_SIZE; ++offset) {
        if (memcmp(flash->bytes + offset, needle, sizeof(needle) - 1) == 0) {
            found = offset;
            break;
        }
    }
    assert(found < FLASH_SIZE);
    flash->bytes[found] ^= 0x01;
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    const greenhouse_telemetry_journal_io_t io = {
        .context = flash, .size = FLASH_SIZE, .sector_size = SECTOR_SIZE,
        .read = fake_read, .write = fake_write, .erase = fake_erase,
    };
    assert(greenhouse_telemetry_journal_init(journal, &io) == ESP_OK);
    assert(flash->bytes[found] != 0xFF);
    greenhouse_telemetry_queue_record_t pending;
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == intact_id);
    char restored[32];
    assert(greenhouse_telemetry_journal_read_payload(
        journal, intact_id, restored, sizeof(restored), NULL) == ESP_OK);
    assert(strcmp(restored, "intact-after-corruption") == 0);
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.recovered_corrupt_events == 1);
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == intact_id);
    assert(greenhouse_telemetry_journal_read_payload(
        journal, intact_id, restored, sizeof(restored), NULL) == ESP_OK);
    assert(strcmp(restored, "intact-after-corruption") == 0);
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.recovered_corrupt_events == 0);
    free(journal);
    free(flash);
}

static void test_silent_flash_write_corruption_is_not_committed(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);
    flash->corrupt_write_offset = journal->append_offset + 32U;
    flash->corrupt_write_once = true;
    uint64_t id = 0;
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "550e8400-e29b-41d4-a716-000000000099",
        "2026-12-11T00:00:00.103Z", "readback-must-detect", 19, &id) == ESP_FAIL);
    assert(!flash->corrupt_write_once);
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    greenhouse_telemetry_queue_record_t pending;
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_ERR_NOT_FOUND);
    greenhouse_telemetry_queue_stats_t stats;
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.pending_count == 0 && stats.recovered_torn_tail);
    free(journal);
    free(flash);
}

static void test_corrupt_state_history_replays_record_safely(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);
    uint64_t id = 0;
    enqueue(journal, "state-history-replay-packet", &id);
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DONE, NULL) == ESP_OK);

    bool corrupted = false;
    size_t offset = 80U;
    while (offset + 48U <= journal->bank_size) {
        uint16_t type = 0;
        uint32_t total_length = 0;
        uint32_t payload_length = 0;
        memcpy(&type, flash->bytes + offset + 4U, sizeof(type));
        memcpy(&total_length, flash->bytes + offset + 8U, sizeof(total_length));
        memcpy(&payload_length, flash->bytes + offset + 12U, sizeof(payload_length));
        if (total_length == 0 || total_length > journal->bank_size - offset) break;
        if (type == 2U && payload_length >= 9U) {
            uint8_t state = 0;
            memcpy(&state, flash->bytes + offset + 32U + 8U, sizeof(state));
            if (state == GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_PUBACK) {
                flash->bytes[offset + 32U] &= 0xFEU;
                corrupted = true;
                break;
            }
        }
        offset += total_length;
    }
    assert(corrupted);

    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    greenhouse_telemetry_queue_record_t pending;
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == id);
    assert(pending.state == GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING);
    greenhouse_telemetry_queue_stats_t stats;
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.pending_count == 1 && stats.recovered_corrupt_events == 1);

    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == id);
    assert(pending.state == GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING);
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.recovered_corrupt_events == 0);
    free(journal);
    free(flash);
}

static void test_wear_level_page_boundary_io_is_split(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    flash->reject_page_crossing = true;
    flash->io_boundary_size = 512;

    /* Model the active 512-byte safe Wear Levelling configuration and reject
     * any individual I/O that crosses a logical sector boundary. */
    const greenhouse_telemetry_journal_io_t io = {
        .context = flash,
        .size = FLASH_SIZE,
        .sector_size = 512,
        .read = fake_read,
        .write = fake_write,
        .erase = fake_erase,
    };
    assert(greenhouse_telemetry_journal_init(journal, &io) == ESP_OK);

    char payload[220];
    memset(payload, 'x', sizeof(payload));
    uint64_t id = 0;
    for (unsigned int index = 0; index < 8; ++index) {
        char preceding_payload[201];
        memset(preceding_payload, (int)('a' + index), sizeof(preceding_payload));
        char message_id[37];
        snprintf(message_id, sizeof(message_id), "550e8400-e29b-41d4-a716-%012x", index + 1U);
        assert(greenhouse_telemetry_journal_enqueue(journal, message_id,
            "2026-12-11T00:00:00.000Z", preceding_payload,
            sizeof(preceding_payload), &id) == ESP_OK);
    }
    /* The repeated writes cross several logical-sector boundaries. */
    assert(greenhouse_telemetry_journal_enqueue(journal,
        "550e8400-e29b-41d4-a716-000000000009", "2026-12-11T00:00:00.009Z",
        payload, sizeof(payload), &id) == ESP_OK);

    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    assert(greenhouse_telemetry_journal_init(journal, &io) == ESP_OK);
    char restored[sizeof(payload) + 1];
    size_t restored_length = 0;
    assert(greenhouse_telemetry_journal_read_payload(
        journal, id, restored, sizeof(restored), &restored_length) == ESP_OK);
    assert(restored_length == sizeof(payload));
    assert(memcmp(restored, payload, sizeof(payload)) == 0);
    free(journal);
    free(flash);
}

static void test_partial_record_header_is_not_published(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);
    uint64_t committed_id = 0;
    enqueue(journal, "before-torn-header", &committed_id);
    flash->fail_operation = flash->operation_count + 1;
    uint64_t torn_id = 0;
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "550e8400-e29b-41d4-a716-000000000003", "2026-12-11T00:00:01.000Z", "partial-header", 14, &torn_id) == ESP_FAIL);
    flash->fail_operation = 0;
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    greenhouse_telemetry_queue_record_t pending;
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == committed_id);
    greenhouse_telemetry_queue_stats_t stats;
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.recovered_torn_tail);
    free(journal);
    free(flash);
}

static void test_enqueue_and_state_event_write_fault_boundaries(void)
{
    const char original_payload[] = "committed-before-fault";
    const char rejected_payload[] = "must-not-appear-after-recovery";

    /* Inject a partial write at the header, aligned payload, padding, and commit marker. */
    for (int failed_write = 1; failed_write <= 4; ++failed_write) {
        fake_flash_t *flash = malloc(sizeof(*flash));
        greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
        assert(flash != NULL && journal != NULL);
        init_flash(flash);
        init_journal(journal, flash);
        uint64_t original_id = 0;
        enqueue(journal, original_payload, &original_id);

        flash->fail_operation = flash->operation_count + failed_write;
        uint64_t rejected_id = 0;
        assert(greenhouse_telemetry_journal_enqueue(
            journal, "550e8400-e29b-41d4-a716-000000000041",
            "2026-12-11T00:00:01.000Z", rejected_payload,
            sizeof(rejected_payload) - 1U, &rejected_id) == ESP_FAIL);
        flash->fail_operation = 0;

        free(journal);
        journal = calloc(1, sizeof(*journal));
        assert(journal != NULL);
        init_journal(journal, flash);
        greenhouse_telemetry_queue_record_t pending;
        assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
        assert(pending.record_id == original_id);
        char restored[sizeof(original_payload)];
        assert(greenhouse_telemetry_journal_read_payload(
            journal, original_id, restored, sizeof(restored), NULL) == ESP_OK);
        assert(strcmp(restored, original_payload) == 0);
        greenhouse_telemetry_queue_stats_t stats;
        assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
        assert(stats.pending_count == 1 && stats.recovered_torn_tail);
        free(journal);
        free(flash);
    }

    /* A state event must remain unapplied until its commit marker is durable. */
    for (int failed_write = 1; failed_write <= 4; ++failed_write) {
        fake_flash_t *flash = malloc(sizeof(*flash));
        greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
        assert(flash != NULL && journal != NULL);
        init_flash(flash);
        init_journal(journal, flash);
        uint64_t original_id = 0;
        enqueue(journal, original_payload, &original_id);

        flash->fail_operation = flash->operation_count + failed_write;
        assert(greenhouse_telemetry_journal_transition(
            journal, original_id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_FAIL);
        flash->fail_operation = 0;

        free(journal);
        journal = calloc(1, sizeof(*journal));
        assert(journal != NULL);
        init_journal(journal, flash);
        greenhouse_telemetry_queue_record_t pending;
        assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
        assert(pending.record_id == original_id);
        assert(pending.state == GREENHOUSE_TELEMETRY_RECORD_PERSISTED);
        char restored[sizeof(original_payload)];
        assert(greenhouse_telemetry_journal_read_payload(
            journal, original_id, restored, sizeof(restored), NULL) == ESP_OK);
        assert(strcmp(restored, original_payload) == 0);
        free(journal);
        free(flash);
    }
}

static void test_message_id_identity_is_independent_of_recorded_at(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);
    uint64_t first_id = 0;
    uint64_t same_timestamp_id = 0;
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "not-a-uuid", "2026-12-11T00:00:00.100Z", "invalid identity", 16, &first_id) == ESP_ERR_INVALID_ARG);
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "550e8400-e29b-41d4-a716-000000000004", "2026-12-11T00:00:00.100Z", "first", 5, &first_id) == ESP_OK);
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "550e8400-e29b-41d4-a716-000000000005", "2026-12-11T00:00:00.100Z", "same timestamp", 13, &same_timestamp_id) == ESP_OK);
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "550e8400-e29b-41d4-a716-000000000004", "2026-12-11T00:00:00.099Z", "duplicate ID", 12, &first_id) == ESP_ERR_INVALID_ARG);

    assert(greenhouse_telemetry_journal_transition(journal, same_timestamp_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, same_timestamp_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, same_timestamp_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, same_timestamp_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DONE, NULL) == ESP_OK);
    uint64_t second_id = 0;
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "550e8400-e29b-41d4-a716-000000000006", "2026-12-11T00:00:00.101Z", "second", 6, &second_id) == ESP_OK);
    for (size_t iteration = 0; iteration < 220; ++iteration) {
        assert(greenhouse_telemetry_journal_transition(journal, second_id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, second_id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, second_id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL) == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, second_id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_TIMEOUT, NULL) == ESP_OK);
    }

    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "550e8400-e29b-41d4-a716-000000000004", "2026-12-11T00:00:00.099Z", "duplicate ID", 12, &first_id) == ESP_ERR_INVALID_ARG);
    greenhouse_telemetry_queue_record_t pending;
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == first_id);
    assert(strcmp(pending.message_id, "550e8400-e29b-41d4-a716-000000000004") == 0);
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "550e8400-e29b-41d4-a716-000000000007", "2026-12-11T00:00:00.101Z", "same sample time", 15, &first_id) == ESP_OK);
    assert(first_id > second_id);
    free(journal);
    free(flash);
}

static void test_queue_limit_and_corrupt_partition_protection(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);
    char payload[32];
    uint64_t id = 0;
    for (size_t index = 0; index < GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS; ++index) {
        snprintf(payload, sizeof(payload), "packet-%02u", (unsigned int)index);
        enqueue(journal, payload, &id);
    }
    const esp_err_t overflow_result = greenhouse_telemetry_journal_enqueue(
        journal, "550e8400-e29b-41d4-a716-000000000fff", "2026-12-11T00:00:01.000Z", "overflow", 8, &id);
    if (overflow_result != ESP_ERR_NO_MEM) fprintf(stderr, "overflow returned %d\n", overflow_result);
    assert(overflow_result == ESP_ERR_NO_MEM);

    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    flash->bytes[0] = 0;
    const greenhouse_telemetry_journal_io_t io = {
        .context = flash, .size = FLASH_SIZE, .sector_size = SECTOR_SIZE,
        .read = fake_read, .write = fake_write, .erase = fake_erase,
    };
    assert(greenhouse_telemetry_journal_init(journal, &io) == ESP_ERR_INVALID_STATE);
    assert(flash->bytes[0] == 0);
    free(journal);
    free(flash);
}

static void test_v2_journal_fails_closed_without_modification(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    flash->bytes[4] = 2;
    uint8_t *snapshot = malloc(FLASH_SIZE);
    assert(snapshot != NULL);
    memcpy(snapshot, flash->bytes, FLASH_SIZE);
    const greenhouse_telemetry_journal_io_t io = {
        .context = flash, .size = FLASH_SIZE, .sector_size = SECTOR_SIZE,
        .read = fake_read, .write = fake_write, .erase = fake_erase,
    };
    assert(greenhouse_telemetry_journal_init(journal, &io) == ESP_ERR_INVALID_STATE);
    assert(memcmp(snapshot, flash->bytes, FLASH_SIZE) == 0);
    free(snapshot);
    free(journal);
    free(flash);
}

static void test_byte_capacity_reserves_terminal_ack(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    char *payload = malloc(GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE);
    assert(flash != NULL && journal != NULL && payload != NULL);
    memset(payload, 'p', GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE);
    init_flash(flash);
    init_journal(journal, flash);
    size_t accepted = 0;
    esp_err_t result = ESP_OK;
    uint64_t first_id = 0;
    for (size_t index = 0; index < GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS; ++index) {
        char message_id[37];
        snprintf(message_id, sizeof(message_id), "550e8400-e29b-41d4-a716-%012x", (unsigned int)(0x100U + index));
        uint64_t record_id = 0;
        result = greenhouse_telemetry_journal_enqueue(journal, message_id,
            "2026-12-11T00:00:00.000Z", payload,
            GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE, &record_id);
        if (result != ESP_OK) break;
        if (accepted == 0) first_id = record_id;
        accepted++;
    }
    assert(result == ESP_ERR_NO_MEM);
    assert(accepted == 75);
    greenhouse_telemetry_queue_stats_t stats;
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.pending_count == accepted);
    greenhouse_telemetry_queue_record_t pending;
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == first_id);
    char *restored = malloc(GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE + 1U);
    assert(restored != NULL);
    assert(greenhouse_telemetry_journal_read_payload(journal, first_id, restored,
        GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE + 1U, NULL) == ESP_OK);
    assert(memcmp(restored, payload, GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE) == 0);
    free(restored);
    free(payload);
    free(journal);
    free(flash);
}

static void test_four_hour_capacity_and_large_live_set_compaction(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);

    char payload[238];
    memset(payload, 'x', sizeof(payload) - 1U);
    payload[sizeof(payload) - 1U] = '\0';
    uint64_t first_id = 0;
    for (size_t index = 0; index < GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS; ++index) {
        char message_id[37];
        snprintf(message_id, sizeof(message_id), "550e8400-e29b-41d4-a716-%012x",
                 (unsigned int)(0x1000U + index));
        uint64_t record_id = 0;
        assert(greenhouse_telemetry_journal_enqueue(journal, message_id,
            "2026-12-11T00:00:00.000Z", payload, sizeof(payload) - 1U,
            &record_id) == ESP_OK);
        if (index == 0) first_id = record_id;
    }

    /* Force bank compaction while all 300 admitted records are still live. */
    for (size_t iteration = 0; iteration < 1800; ++iteration) {
        assert(greenhouse_telemetry_journal_transition(journal, first_id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, first_id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, first_id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL) == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, first_id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_TIMEOUT, NULL) == ESP_OK);
    }

    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    greenhouse_telemetry_queue_stats_t stats;
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.pending_count == GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS);
    char restored[sizeof(payload)];
    assert(greenhouse_telemetry_journal_read_payload(journal, first_id,
        restored, sizeof(restored), NULL) == ESP_OK);
    assert(memcmp(restored, payload, sizeof(payload)) == 0);
    free(journal);
    free(flash);
}

static void test_compaction_and_recovery_after_interrupted_bank_switch(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);
    uint64_t id = 0;
    uint64_t dropped_id = 0;
    uint64_t completed_id = 0;
    enqueue(journal, "compaction-payload", &id);
    enqueue(journal, "dropped-payload", &dropped_id);
    enqueue(journal, "completed-payload", &completed_id);
    assert(greenhouse_telemetry_journal_transition(journal, completed_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, completed_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, completed_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, completed_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DONE, NULL) == ESP_OK);
    char diagnostic[7001];
    memset(diagnostic, 'd', sizeof(diagnostic) - 1U);
    diagnostic[sizeof(diagnostic) - 1U] = '\0';
    assert(greenhouse_telemetry_journal_transition(journal, dropped_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, dropped_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, dropped_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition_with_diagnostic(journal, dropped_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DROP, "NO_VALID_READINGS", diagnostic) == ESP_OK);
    for (size_t iteration = 0; iteration < 220; ++iteration) {
        assert(greenhouse_telemetry_journal_transition(journal, id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
        const esp_err_t puback_error = greenhouse_telemetry_journal_transition(
            journal, id, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL);
        if (puback_error != ESP_OK) fprintf(stderr, "puback failed at iteration %u: %d\n", (unsigned int)iteration, puback_error);
        assert(puback_error == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_TIMEOUT, NULL) == ESP_OK);
    }
    const size_t before_failure = flash->operation_count;
    flash->fail_operation = (int)before_failure + 2;
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) != ESP_OK);
    flash->fail_operation = 0;

    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    greenhouse_telemetry_queue_record_t pending;
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == id);
    assert(pending.state == GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING);

    /* A later successful append forces compaction and switches banks safely. */
    for (size_t iteration = 0; iteration < 220; ++iteration) {
        assert(greenhouse_telemetry_journal_transition(journal, id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL) == ESP_OK);
        assert(greenhouse_telemetry_journal_transition(journal, id,
            GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_TIMEOUT, NULL) == ESP_OK);
    }
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_OK);
    assert(pending.record_id == id);
    char restored[64];
    assert(greenhouse_telemetry_journal_read_payload(
        journal, id, restored, sizeof(restored), NULL) == ESP_OK);
    assert(strcmp(restored, "compaction-payload") == 0);
    assert(greenhouse_telemetry_journal_read_payload(
        journal, completed_id, restored, sizeof(restored), NULL) == ESP_ERR_NOT_FOUND);
    char restored_diagnostic[7001];
    size_t restored_diagnostic_length = 0;
    assert(greenhouse_telemetry_journal_read_diagnostic(journal, dropped_id,
        restored_diagnostic, sizeof(restored_diagnostic), &restored_diagnostic_length) == ESP_ERR_NOT_FOUND);
    free(journal);
    free(flash);
}

int main(void)
{
    test_persist_reboot_and_terminal_states();
    test_torn_enqueue_is_not_recovered();
    test_reboot_converts_inflight_to_retry();
    test_fixed_expiration_survives_reboot_and_terminal_commit();
    test_storage_write_failure_and_committed_crc_corruption();
    test_silent_flash_write_corruption_is_not_committed();
    test_corrupt_state_history_replays_record_safely();
    test_wear_level_page_boundary_io_is_split();
    test_partial_record_header_is_not_published();
    test_enqueue_and_state_event_write_fault_boundaries();
    test_message_id_identity_is_independent_of_recorded_at();
    test_queue_limit_and_corrupt_partition_protection();
    test_v2_journal_fails_closed_without_modification();
    test_byte_capacity_reserves_terminal_ack();
    test_four_hour_capacity_and_large_live_set_compaction();
    test_compaction_and_recovery_after_interrupted_bank_switch();
    puts("PASS: durable journal persistence, reboot, terminal outcomes, torn writes, page-boundary I/O, capacity, and compaction recovery");
    return 0;
}
