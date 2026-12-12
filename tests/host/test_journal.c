#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greenhouse_telemetry_journal.h"

#define FLASH_SIZE (128U * 1024U)
#define SECTOR_SIZE 4096U

typedef struct {
    uint8_t bytes[FLASH_SIZE];
    int fail_operation;
    int operation_count;
    size_t partial_write_bytes;
    size_t partial_erase_bytes;
} fake_flash_t;

static bool should_fail(fake_flash_t *flash)
{
    flash->operation_count++;
    return flash->fail_operation > 0 && flash->operation_count == flash->fail_operation;
}

static esp_err_t fake_read(void *context, size_t offset, void *data, size_t length)
{
    fake_flash_t *flash = context;
    if (offset > FLASH_SIZE || length > FLASH_SIZE - offset) return ESP_ERR_INVALID_SIZE;
    memcpy(data, flash->bytes + offset, length);
    return ESP_OK;
}

static esp_err_t fake_write(void *context, size_t offset, const void *data, size_t length)
{
    fake_flash_t *flash = context;
    if (offset > FLASH_SIZE || length > FLASH_SIZE - offset) return ESP_ERR_INVALID_SIZE;
    const uint8_t *source = data;
    const size_t write_length = should_fail(flash) && flash->partial_write_bytes < length
                                    ? flash->partial_write_bytes : length;
    for (size_t index = 0; index < write_length; ++index) {
        if ((flash->bytes[offset + index] & source[index]) != source[index]) return ESP_FAIL;
        flash->bytes[offset + index] &= source[index];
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
    snprintf(recorded_at, sizeof(recorded_at), "2026-12-11T00:00:00.%03uZ",
             timestamp_millis++ % 1000U);
    assert(greenhouse_telemetry_journal_enqueue(
        journal, recorded_at, payload, strlen(payload), id) == ESP_OK);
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
    greenhouse_telemetry_queue_stats_t stats;
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.pending_count == 1 && stats.completed_count == 1);

    assert(greenhouse_telemetry_journal_transition(journal, second_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, second_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, second_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, second_id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DROP, "INVALID_METRIC") == ESP_OK);
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.pending_count == 0 && stats.dead_letter_count == 1);
    assert(greenhouse_telemetry_journal_next_pending(journal, &pending) == ESP_ERR_NOT_FOUND);
    greenhouse_telemetry_queue_record_t records[GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS];
    size_t record_count = 0;
    assert(greenhouse_telemetry_journal_list_records(journal, records,
        GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS, &record_count) == ESP_OK);
    assert(record_count == 2);
    assert(records[1].state == GREENHOUSE_TELEMETRY_RECORD_DEAD_LETTER);
    assert(strcmp(records[1].rejection_reason, "INVALID_METRIC") == 0);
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
        journal, "2026-12-11T00:00:01.000Z", "torn packet", 11, &torn_id) == ESP_FAIL);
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
        journal, "2026-12-11T00:00:00.100Z", "not-written", 11, &id) == ESP_FAIL);
    flash->fail_operation = 0;
    free(journal);
    journal = calloc(1, sizeof(*journal));
    assert(journal != NULL);
    init_journal(journal, flash);
    greenhouse_telemetry_queue_stats_t stats;
    assert(greenhouse_telemetry_journal_stats(journal, &stats) == ESP_OK);
    assert(stats.pending_count == 0);
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "2026-12-11T00:00:00.101Z", "crc-protected-packet", 20, &id) == ESP_OK);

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
    assert(greenhouse_telemetry_journal_init(journal, &io) == ESP_ERR_INVALID_RESPONSE);
    assert(flash->bytes[found] != 0xFF);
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
        journal, "2026-12-11T00:00:01.000Z", "partial-header", 14, &torn_id) == ESP_FAIL);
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

static void test_recorded_at_watermark_survives_reboot_and_compaction(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);
    uint64_t id = 0;
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "2026-12-11T00:00:00.100Z", "first", 5, &id) == ESP_OK);
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "2026-12-11T00:00:00.100Z", "duplicate timestamp", 19, &id) == ESP_ERR_INVALID_ARG);
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "2026-12-11T00:00:00.099Z", "older timestamp", 15, &id) == ESP_ERR_INVALID_ARG);

    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL) == ESP_OK);
    assert(greenhouse_telemetry_journal_transition(journal, id,
        GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DONE, NULL) == ESP_OK);
    uint64_t second_id = 0;
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "2026-12-11T00:00:00.101Z", "second", 6, &second_id) == ESP_OK);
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
        journal, "2026-12-11T00:00:00.101Z", "duplicate after reboot", 22, &id) == ESP_ERR_INVALID_ARG);
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "2026-12-11T00:00:00.102Z", "next timestamp", 15, &id) == ESP_OK);
    assert(id > second_id);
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
    assert(greenhouse_telemetry_journal_enqueue(
        journal, "2026-12-11T00:00:01.000Z", "overflow", 8, &id) == ESP_ERR_NO_MEM);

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

static void test_compaction_and_recovery_after_interrupted_bank_switch(void)
{
    fake_flash_t *flash = malloc(sizeof(*flash));
    greenhouse_telemetry_journal_t *journal = calloc(1, sizeof(*journal));
    assert(flash != NULL && journal != NULL);
    init_flash(flash);
    init_journal(journal, flash);
    uint64_t id = 0;
    enqueue(journal, "compaction-payload", &id);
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
    free(journal);
    free(flash);
}

int main(void)
{
    test_persist_reboot_and_terminal_states();
    test_torn_enqueue_is_not_recovered();
    test_reboot_converts_inflight_to_retry();
    test_storage_write_failure_and_committed_crc_corruption();
    test_partial_record_header_is_not_published();
    test_recorded_at_watermark_survives_reboot_and_compaction();
    test_queue_limit_and_corrupt_partition_protection();
    test_compaction_and_recovery_after_interrupted_bank_switch();
    puts("PASS: durable journal persistence, reboot, terminal outcomes, torn writes, capacity, and compaction recovery");
    return 0;
}
