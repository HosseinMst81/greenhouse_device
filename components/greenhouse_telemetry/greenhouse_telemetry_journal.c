#include "greenhouse_telemetry_journal.h"
#include "greenhouse_telemetry.h"
#include "greenhouse_time.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

#define TAG "GREENHOUSE_JOURNAL"
#define JOURNAL_BANK_MAGIC UINT32_C(0x47545142)
#define JOURNAL_EVENT_MAGIC UINT32_C(0x47545145)
#define JOURNAL_COMMIT_MAGIC UINT32_C(0x47545143)
#define JOURNAL_FORMAT_VERSION 3U
#define JOURNAL_ALIGNMENT 16U
#define JOURNAL_EVENT_RECORD 1U
#define JOURNAL_EVENT_STATE 2U
#define JOURNAL_COMMIT_VALUE UINT32_C(0xC04D17ED)

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    uint64_t generation;
    uint32_t crc;
    uint64_t next_record_id;
    char last_recorded_at[25];
    uint8_t padding[11];
} journal_bank_header_t;

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t type;
    uint16_t version;
    uint32_t total_length;
    uint32_t payload_length;
    uint64_t event_id;
    uint32_t payload_crc;
    uint32_t header_crc;
} journal_event_header_t;

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t value;
    uint64_t event_id;
} journal_commit_t;

typedef struct __attribute__((packed)) {
    uint64_t record_id;
    uint32_t payload_length;
    uint32_t payload_crc;
    uint8_t state;
    uint8_t retry_count;
    uint8_t reserved[6];
    char message_id[37];
    char recorded_at[25];
    uint64_t expires_at;
    char rejection_reason[GREENHOUSE_TELEMETRY_QUEUE_REASON_SIZE];
    uint16_t rejection_diagnostic_length;
} journal_record_meta_t;

typedef struct __attribute__((packed)) {
    uint64_t record_id;
    uint8_t state;
    uint8_t retry_count;
    uint8_t reserved[6];
    char rejection_reason[GREENHOUSE_TELEMETRY_QUEUE_REASON_SIZE];
    uint16_t rejection_diagnostic_length;
} journal_state_event_t;

#define JOURNAL_MAX_EVENT_PAYLOAD (GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE + \
    GREENHOUSE_TELEMETRY_QUEUE_DIAGNOSTIC_SIZE + sizeof(journal_record_meta_t))

_Static_assert(sizeof(journal_bank_header_t) == 64, "bank header must be 64 bytes");
_Static_assert(sizeof(journal_event_header_t) == 32, "event header must be 32 bytes");
_Static_assert(sizeof(journal_commit_t) == 16, "commit must be 16 bytes");

static size_t align_up(size_t value)
{
    return (value + JOURNAL_ALIGNMENT - 1U) & ~(JOURNAL_ALIGNMENT - 1U);
}

static uint32_t crc32_bytes(const void *data, size_t length)
{
    const uint8_t *bytes = data;
    uint32_t crc = UINT32_MAX;
    for (size_t index = 0; index < length; ++index) {
        crc ^= bytes[index];
        for (unsigned bit = 0; bit < 8; ++bit) {
            const uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1U) ^ (UINT32_C(0xEDB88320) & mask);
        }
    }
    return ~crc;
}

static uint32_t bank_header_crc(const journal_bank_header_t *header)
{
    journal_bank_header_t copy = *header;
    copy.crc = 0;
    return crc32_bytes(&copy, sizeof(copy));
}

static size_t event_size(size_t payload_length)
{
    return sizeof(journal_event_header_t) + align_up(payload_length) + sizeof(journal_commit_t);
}

/*
 * ESP-IDF Wear Levelling maps physical erase pages independently. Keep each
 * request inside one logical sector so a single unaligned request can never
 * span a physical page that may be remapped around the wear-levelling dummy
 * page. The configured 512-byte or 4096-byte logical sector divides the
 * physical 4096-byte erase page.
 */
static esp_err_t journal_io_read(
    greenhouse_telemetry_journal_t *journal,
    size_t offset,
    void *data,
    size_t length)
{
    uint8_t *destination = data;
    while (length > 0) {
        const size_t remaining = journal->sector_size - (offset % journal->sector_size);
        const size_t chunk = length < remaining ? length : remaining;
        const esp_err_t error = journal->io.read(journal->io.context, offset, destination, chunk);
        if (error != ESP_OK) return error;
        offset += chunk;
        destination += chunk;
        length -= chunk;
    }
    return ESP_OK;
}

static esp_err_t journal_io_write(
    greenhouse_telemetry_journal_t *journal,
    size_t offset,
    const void *data,
    size_t length)
{
    const uint8_t *source = data;
    while (length > 0) {
        const size_t remaining = journal->sector_size - (offset % journal->sector_size);
        const size_t chunk = length < remaining ? length : remaining;
        const esp_err_t error = journal->io.write(journal->io.context, offset, source, chunk);
        if (error != ESP_OK) return error;
        offset += chunk;
        source += chunk;
        length -= chunk;
    }
    return ESP_OK;
}

static esp_err_t journal_io_verify(
    greenhouse_telemetry_journal_t *journal,
    size_t offset,
    const void *expected,
    size_t length)
{
    const uint8_t *source = expected;
    uint8_t actual[128];
    while (length > 0) {
        const size_t chunk = length < sizeof(actual) ? length : sizeof(actual);
        const esp_err_t error = journal_io_read(journal, offset, actual, chunk);
        if (error != ESP_OK) return error;
        if (memcmp(actual, source, chunk) != 0) return ESP_FAIL;
        offset += chunk;
        source += chunk;
        length -= chunk;
    }
    return ESP_OK;
}

static bool has_terminal_capacity(
    const greenhouse_telemetry_journal_t *journal,
    size_t new_payload_length)
{
    size_t required = sizeof(journal_bank_header_t) + sizeof(journal_commit_t);
    for (size_t index = 0; index < journal->record_count; ++index) {
        const greenhouse_telemetry_queue_record_t *record = &journal->records[index];
        if (record->state == GREENHOUSE_TELEMETRY_RECORD_COMPLETED ||
            record->state == GREENHOUSE_TELEMETRY_RECORD_DROPPED ||
            record->state == GREENHOUSE_TELEMETRY_RECORD_EXPIRED) continue;
        const size_t snapshot_payload = sizeof(journal_record_meta_t) +
            record->rejection_diagnostic_length + record->payload_length;
        required += event_size(snapshot_payload);
        required += event_size(sizeof(journal_state_event_t));
    }
    required += event_size(sizeof(journal_record_meta_t) + new_payload_length);
    required += event_size(sizeof(journal_state_event_t));
    return required <= journal->bank_size;
}

static esp_err_t write_event(
    greenhouse_telemetry_journal_t *journal,
    size_t bank,
    size_t offset,
    uint16_t type,
    const void *payload,
    size_t payload_length,
    uint64_t event_id,
    size_t *next_offset)
{
    const size_t total_length = event_size(payload_length);
    if (offset > journal->bank_size || total_length > journal->bank_size - offset ||
        payload_length > UINT32_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }

    journal_event_header_t header = {
        .magic = JOURNAL_EVENT_MAGIC,
        .type = type,
        .version = JOURNAL_FORMAT_VERSION,
        .total_length = (uint32_t)total_length,
        .payload_length = (uint32_t)payload_length,
        .event_id = event_id,
        .payload_crc = crc32_bytes(payload, payload_length),
        .header_crc = 0,
    };
    header.header_crc = crc32_bytes(&header, offsetof(journal_event_header_t, header_crc));
    const size_t absolute = bank * journal->bank_size + offset;
    esp_err_t error = journal_io_write(journal, absolute, &header, sizeof(header));
    if (error != ESP_OK) return error;

    const size_t aligned_payload_length = payload_length & ~(JOURNAL_ALIGNMENT - 1U);
    if (aligned_payload_length > 0) {
        error = journal_io_write(journal, absolute + sizeof(header),
                                 payload, aligned_payload_length);
        if (error != ESP_OK) return error;
    }
    if (aligned_payload_length < payload_length) {
        uint8_t tail[JOURNAL_ALIGNMENT];
        const size_t tail_length = payload_length - aligned_payload_length;
        memcpy(tail, (const uint8_t *)payload + aligned_payload_length, tail_length);
        memset(tail + tail_length, 0xFF, sizeof(tail) - tail_length);
        error = journal_io_write(journal,
                                 absolute + sizeof(header) + aligned_payload_length,
                                 tail, sizeof(tail));
        if (error != ESP_OK) return error;
    }

    error = journal_io_verify(journal, absolute, &header, sizeof(header));
    if (error != ESP_OK) return error;
    if (payload_length > 0) {
        error = journal_io_verify(journal, absolute + sizeof(header), payload, payload_length);
        if (error != ESP_OK) return error;
    }

    journal_commit_t commit = {
        .magic = JOURNAL_COMMIT_MAGIC,
        .value = JOURNAL_COMMIT_VALUE,
        .event_id = event_id,
    };
    error = journal_io_write(journal, absolute + total_length - sizeof(commit),
                             &commit, sizeof(commit));
    if (error != ESP_OK) return error;
    error = journal_io_verify(journal, absolute + total_length - sizeof(commit),
                              &commit, sizeof(commit));
    if (error != ESP_OK) return error;
    *next_offset = offset + total_length;
    return ESP_OK;
}

static esp_err_t write_bank_header(
    greenhouse_telemetry_journal_t *journal,
    size_t bank,
    uint64_t generation)
{
    journal_bank_header_t header = {
        .magic = JOURNAL_BANK_MAGIC,
        .version = JOURNAL_FORMAT_VERSION,
        .reserved = 0,
        .generation = generation,
        .crc = 0,
        .next_record_id = journal->next_record_id,
        .last_recorded_at = {0},
        .padding = {0},
    };
    memcpy(header.last_recorded_at, journal->last_recorded_at,
           sizeof(header.last_recorded_at));
    header.crc = bank_header_crc(&header);
    esp_err_t error = journal_io_write(journal, bank * journal->bank_size,
                                       &header, sizeof(header));
    if (error != ESP_OK) return error;
    error = journal_io_verify(journal, bank * journal->bank_size,
                              &header, sizeof(header));
    if (error != ESP_OK) return error;
    journal_commit_t commit = {
        .magic = JOURNAL_COMMIT_MAGIC,
        .value = JOURNAL_COMMIT_VALUE,
        .event_id = generation,
    };
    const size_t commit_offset = bank * journal->bank_size + sizeof(header);
    error = journal_io_write(journal, commit_offset, &commit, sizeof(commit));
    if (error != ESP_OK) return error;
    return journal_io_verify(journal, commit_offset, &commit, sizeof(commit));
}

static bool bank_is_committed(
    greenhouse_telemetry_journal_t *journal,
    size_t bank,
    uint64_t *generation)
{
    journal_bank_header_t header;
    journal_commit_t commit;
    const size_t base = bank * journal->bank_size;
    if (journal_io_read(journal, base, &header, sizeof(header)) != ESP_OK ||
        journal_io_read(journal, base + sizeof(header), &commit, sizeof(commit)) != ESP_OK) {
        return false;
    }
    if (header.magic != JOURNAL_BANK_MAGIC || header.version != JOURNAL_FORMAT_VERSION ||
        header.crc != bank_header_crc(&header) ||
        commit.magic != JOURNAL_COMMIT_MAGIC || commit.value != JOURNAL_COMMIT_VALUE ||
        commit.event_id != header.generation) {
        return false;
    }
    *generation = header.generation;
    return true;
}

static greenhouse_telemetry_queue_record_t *find_record(
    greenhouse_telemetry_journal_t *journal,
    uint64_t record_id)
{
    for (size_t index = 0; index < journal->record_count; ++index) {
        if (journal->records[index].record_id == record_id) return &journal->records[index];
    }
    return NULL;
}

static esp_err_t apply_record_event(
    greenhouse_telemetry_journal_t *journal,
    const journal_record_meta_t *meta,
    size_t payload_offset)
{
    if (meta->record_id == 0 || meta->payload_length > GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE ||
        meta->state > GREENHOUSE_TELEMETRY_RECORD_DROPPED ||
        meta->state == GREENHOUSE_TELEMETRY_RECORD_RESERVED_7 ||
        meta->state == GREENHOUSE_TELEMETRY_RECORD_RESERVED_8 ||
        memchr(meta->recorded_at, '\0', sizeof(meta->recorded_at)) == NULL ||
        memchr(meta->message_id, '\0', sizeof(meta->message_id)) == NULL ||
        !greenhouse_telemetry_message_id_is_valid(meta->message_id) ||
        memchr(meta->rejection_reason, '\0', sizeof(meta->rejection_reason)) == NULL) {
        ESP_LOGE(TAG, "Rejected record metadata: record_id=%llu payload_length=%u state=%u message_id_valid=%u",
                 (unsigned long long)meta->record_id, (unsigned int)meta->payload_length,
                 (unsigned int)meta->state,
                 (unsigned int)greenhouse_telemetry_message_id_is_valid(meta->message_id));
        return ESP_ERR_INVALID_RESPONSE;
    }
    uint64_t recorded_epoch = 0;
    const esp_err_t timestamp_error = greenhouse_time_utc_timestamp_to_epoch_milliseconds(
        meta->recorded_at, &recorded_epoch);
    if (timestamp_error != ESP_OK ||
        recorded_epoch > UINT64_MAX - GREENHOUSE_TELEMETRY_TTL_MILLISECONDS ||
        meta->expires_at != recorded_epoch + GREENHOUSE_TELEMETRY_TTL_MILLISECONDS) {
        ESP_LOGE(TAG, "Rejected record deadline/timestamp: record_id=%llu recorded_at='%.*s' expires_at=%llu timestamp_valid=%u",
                 (unsigned long long)meta->record_id, (int)sizeof(meta->recorded_at),
                 meta->recorded_at, (unsigned long long)meta->expires_at,
                 (unsigned int)(timestamp_error == ESP_OK));
        return ESP_ERR_INVALID_RESPONSE;
    }
    greenhouse_telemetry_queue_record_t *record = find_record(journal, meta->record_id);
    if (record == NULL) {
        if (journal->record_count >= GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS) return ESP_ERR_NO_MEM;
        record = &journal->records[journal->record_count++];
    }
    memset(record, 0, sizeof(*record));
    record->record_id = meta->record_id;
    record->payload_length = meta->payload_length;
    record->state = (greenhouse_telemetry_record_state_t)meta->state;
    record->retry_count = meta->retry_count;
    memcpy(record->message_id, meta->message_id, sizeof(record->message_id));
    memcpy(record->recorded_at, meta->recorded_at, sizeof(record->recorded_at));
    record->expires_at = meta->expires_at;
    memcpy(record->rejection_reason, meta->rejection_reason, sizeof(record->rejection_reason));
    record->rejection_diagnostic_length = meta->rejection_diagnostic_length;
    record->rejection_diagnostic_offset = meta->rejection_diagnostic_length > 0
        ? (uint32_t)(payload_offset + sizeof(*meta)) : 0;
    if (journal->last_recorded_at[0] == '\0' ||
        strcmp(record->recorded_at, journal->last_recorded_at) > 0) {
        memcpy(journal->last_recorded_at, record->recorded_at,
               sizeof(journal->last_recorded_at));
    }
    if (record->record_id >= journal->next_record_id) journal->next_record_id = record->record_id + 1;
    return ESP_OK;
}

static esp_err_t apply_state_event(
    greenhouse_telemetry_journal_t *journal,
    const journal_state_event_t *state,
    size_t payload_offset)
{
    greenhouse_telemetry_queue_record_t *record = find_record(journal, state->record_id);
    if (record == NULL) {
        ESP_LOGE(TAG, "State event references missing record: record_id=%llu",
                 (unsigned long long)state->record_id);
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (state->state > GREENHOUSE_TELEMETRY_RECORD_DROPPED ||
        state->state == GREENHOUSE_TELEMETRY_RECORD_RESERVED_7 ||
        state->state == GREENHOUSE_TELEMETRY_RECORD_RESERVED_8) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    const greenhouse_telemetry_record_state_t next =
        (greenhouse_telemetry_record_state_t)state->state;
    const bool valid_transition =
        (record->state == GREENHOUSE_TELEMETRY_RECORD_PERSISTED &&
         next == GREENHOUSE_TELEMETRY_RECORD_PUBLISHING) ||
        (record->state == GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING &&
         next == GREENHOUSE_TELEMETRY_RECORD_PUBLISHING) ||
        (record->state == GREENHOUSE_TELEMETRY_RECORD_PUBLISHING &&
         (next == GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_PUBACK ||
          next == GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING)) ||
        (record->state == GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_PUBACK &&
         (next == GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_BACKEND_ACK ||
          next == GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING)) ||
        (record->state == GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_BACKEND_ACK &&
         (next == GREENHOUSE_TELEMETRY_RECORD_COMPLETED ||
          next == GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING ||
          next == GREENHOUSE_TELEMETRY_RECORD_DROPPED ||
          next == GREENHOUSE_TELEMETRY_RECORD_EXPIRED)) ||
        ((record->state == GREENHOUSE_TELEMETRY_RECORD_PERSISTED ||
          record->state == GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING ||
          record->state == GREENHOUSE_TELEMETRY_RECORD_PUBLISHING ||
          record->state == GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_PUBACK) &&
         next == GREENHOUSE_TELEMETRY_RECORD_EXPIRED);
    if (!valid_transition || memchr(state->rejection_reason, '\0',
                                    sizeof(state->rejection_reason)) == NULL) {
        ESP_LOGE(TAG, "Rejected state transition: record_id=%llu current=%u next=%u retry_count=%u",
                 (unsigned long long)state->record_id, (unsigned int)record->state,
                 (unsigned int)next, (unsigned int)state->retry_count);
        return ESP_ERR_INVALID_RESPONSE;
    }
    record->state = next;
    record->retry_count = state->retry_count;
    memcpy(record->rejection_reason, state->rejection_reason, sizeof(record->rejection_reason));
    if (state->rejection_diagnostic_length > 0) {
        record->rejection_diagnostic_length = state->rejection_diagnostic_length;
        record->rejection_diagnostic_offset = (uint32_t)(payload_offset + sizeof(*state));
    }
    return ESP_OK;
}

static esp_err_t scan_bank(
    greenhouse_telemetry_journal_t *journal,
    size_t bank,
    size_t *append_offset)
{
    journal_bank_header_t bank_header;
    esp_err_t header_error = journal_io_read(
        journal, bank * journal->bank_size, &bank_header, sizeof(bank_header));
    if (header_error != ESP_OK) return header_error;
    memcpy(journal->last_recorded_at, bank_header.last_recorded_at,
           sizeof(journal->last_recorded_at));
    journal->next_record_id = bank_header.next_record_id;
    size_t offset = sizeof(journal_bank_header_t) + sizeof(journal_commit_t);
    while (offset + sizeof(journal_event_header_t) + sizeof(journal_commit_t) <= journal->bank_size) {
        journal_event_header_t header;
        const size_t absolute = bank * journal->bank_size + offset;
        esp_err_t error = journal_io_read(journal, absolute, &header, sizeof(header));
        if (error != ESP_OK) return error;
        if (header.magic == UINT32_MAX) break;
        if (header.magic != JOURNAL_EVENT_MAGIC) {
            journal->recovered_torn_tail = true;
            *append_offset = journal->bank_size;
            return ESP_OK;
        }
        if (header.payload_length > JOURNAL_MAX_EVENT_PAYLOAD ||
            header.total_length != event_size(header.payload_length) ||
            header.total_length > journal->bank_size - offset ||
            header.total_length < sizeof(journal_event_header_t) + sizeof(journal_commit_t)) {
            journal->recovered_torn_tail = true;
            *append_offset = journal->bank_size;
            return ESP_OK;
        }
        journal_commit_t commit;
        error = journal_io_read(journal, absolute + header.total_length - sizeof(commit),
                                &commit, sizeof(commit));
        if (error != ESP_OK) return error;
        if (commit.magic != JOURNAL_COMMIT_MAGIC || commit.value != JOURNAL_COMMIT_VALUE ||
            commit.event_id != header.event_id) {
            journal->recovered_torn_tail = true;
            *append_offset = journal->bank_size;
            return ESP_OK;
        }
        if (header.version != JOURNAL_FORMAT_VERSION) return ESP_ERR_INVALID_STATE;
        if (header.header_crc != crc32_bytes(&header, offsetof(journal_event_header_t, header_crc))) {
            ESP_LOGE(TAG, "Event header CRC mismatch: bank=%u offset=0x%zx event_id=%llu type=%u",
                     (unsigned int)bank, offset, (unsigned long long)header.event_id,
                     (unsigned int)header.type);
            return ESP_ERR_INVALID_RESPONSE;
        }

        uint8_t *payload = malloc(JOURNAL_MAX_EVENT_PAYLOAD);
        if (payload == NULL) return ESP_ERR_NO_MEM;
        if (header.payload_length > 0) {
            error = journal_io_read(journal, absolute + sizeof(header), payload,
                                    header.payload_length);
            if (error != ESP_OK) { free(payload); return error; }
        }
        if (header.payload_crc != crc32_bytes(payload, header.payload_length)) {
            ESP_LOGE(TAG, "Event payload CRC mismatch: bank=%u offset=0x%zx event_id=%llu type=%u length=%u expected=0x%08lx actual=0x%08lx",
                     (unsigned int)bank, offset, (unsigned long long)header.event_id,
                     (unsigned int)header.type, (unsigned int)header.payload_length,
                     (unsigned long)header.payload_crc,
                     (unsigned long)crc32_bytes(payload, header.payload_length));
            free(payload);
            if (header.type != JOURNAL_EVENT_RECORD && header.type != JOURNAL_EVENT_STATE) {
                return ESP_ERR_INVALID_RESPONSE;
            }
            if (header.type == JOURNAL_EVENT_STATE) {
                journal->recovered_state_history_gap = true;
            }
            journal->recovered_corrupt_events++;
            if (header.event_id >= journal->next_event_id) journal->next_event_id = header.event_id + 1;
            offset += header.total_length;
            continue;
        }
        if (header.type == JOURNAL_EVENT_RECORD && header.payload_length >= sizeof(journal_record_meta_t)) {
            journal_record_meta_t meta;
            memcpy(&meta, payload, sizeof(meta));
            if (meta.rejection_diagnostic_length >= GREENHOUSE_TELEMETRY_QUEUE_DIAGNOSTIC_SIZE ||
                sizeof(meta) + meta.rejection_diagnostic_length > header.payload_length ||
                meta.payload_length != header.payload_length - sizeof(meta) - meta.rejection_diagnostic_length ||
                meta.payload_crc != crc32_bytes(payload + sizeof(meta) + meta.rejection_diagnostic_length, meta.payload_length)) {
                ESP_LOGE(TAG, "Invalid record event payload: bank=%u offset=0x%zx event_id=%llu record_id=%llu metadata_size=%u packet_size=%u diagnostic_size=%u event_payload_size=%u",
                         (unsigned int)bank, offset, (unsigned long long)header.event_id,
                         (unsigned long long)meta.record_id, (unsigned int)sizeof(meta),
                         (unsigned int)meta.payload_length,
                         (unsigned int)meta.rejection_diagnostic_length,
                         (unsigned int)header.payload_length);
                free(payload);
                journal->recovered_corrupt_events++;
                if (header.event_id >= journal->next_event_id) journal->next_event_id = header.event_id + 1;
                offset += header.total_length;
                continue;
            }
            error = apply_record_event(journal, &meta, absolute + sizeof(header));
        } else if (header.type == JOURNAL_EVENT_STATE && header.payload_length >= sizeof(journal_state_event_t)) {
            journal_state_event_t state;
            memcpy(&state, payload, sizeof(state));
            if (state.rejection_diagnostic_length >= GREENHOUSE_TELEMETRY_QUEUE_DIAGNOSTIC_SIZE ||
                sizeof(state) + state.rejection_diagnostic_length > header.payload_length ||
                sizeof(state) + state.rejection_diagnostic_length != header.payload_length ||
                memchr(state.rejection_reason, '\0', sizeof(state.rejection_reason)) == NULL) {
                ESP_LOGE(TAG, "Invalid state event payload: bank=%u offset=0x%zx event_id=%llu record_id=%llu state=%u diagnostic_size=%u event_payload_size=%u",
                         (unsigned int)bank, offset, (unsigned long long)header.event_id,
                         (unsigned long long)state.record_id, (unsigned int)state.state,
                         (unsigned int)state.rejection_diagnostic_length,
                         (unsigned int)header.payload_length);
                free(payload);
                journal->recovered_state_history_gap = true;
                journal->recovered_corrupt_events++;
                if (header.event_id >= journal->next_event_id) journal->next_event_id = header.event_id + 1;
                offset += header.total_length;
                continue;
            }
            if (journal->recovered_state_history_gap) {
                ESP_LOGW(TAG, "Skipping later state event after a damaged state-history event: bank=%u offset=0x%zx event_id=%llu",
                         (unsigned int)bank, offset, (unsigned long long)header.event_id);
                error = ESP_OK;
            } else if (find_record(journal, state.record_id) == NULL &&
                journal->recovered_corrupt_events > 0) {
                ESP_LOGW(TAG, "Skipping orphan state event after journal corruption: bank=%u offset=0x%zx event_id=%llu record_id=%llu",
                         (unsigned int)bank, offset, (unsigned long long)header.event_id,
                         (unsigned long long)state.record_id);
                error = ESP_OK;
            } else {
                error = apply_state_event(journal, &state, absolute + sizeof(header));
            }
        } else if (header.type == JOURNAL_EVENT_RECORD || header.type == JOURNAL_EVENT_STATE) {
            ESP_LOGE(TAG, "Undersized journal event payload: bank=%u offset=0x%zx event_id=%llu type=%u payload_size=%u",
                     (unsigned int)bank, offset, (unsigned long long)header.event_id,
                     (unsigned int)header.type, (unsigned int)header.payload_length);
            free(payload);
            if (header.type == JOURNAL_EVENT_STATE) {
                journal->recovered_state_history_gap = true;
            }
            journal->recovered_corrupt_events++;
            if (header.event_id >= journal->next_event_id) journal->next_event_id = header.event_id + 1;
            offset += header.total_length;
            continue;
        } else {
            ESP_LOGE(TAG, "Unknown or undersized journal event: bank=%u offset=0x%zx event_id=%llu type=%u payload_size=%u",
                     (unsigned int)bank, offset, (unsigned long long)header.event_id,
                     (unsigned int)header.type, (unsigned int)header.payload_length);
            error = ESP_ERR_INVALID_RESPONSE;
        }
        free(payload);
        if (error != ESP_OK) {
            ESP_LOGE(TAG, "Journal event rejected: bank=%u offset=0x%zx event_id=%llu type=%u error=%s",
                     (unsigned int)bank, offset, (unsigned long long)header.event_id,
                     (unsigned int)header.type, esp_err_to_name(error));
            return error;
        }
        if (header.event_id >= journal->next_event_id) journal->next_event_id = header.event_id + 1;
        offset += header.total_length;
    }
    *append_offset = offset;
    return ESP_OK;
}

static esp_err_t compact_journal(greenhouse_telemetry_journal_t *journal);

static esp_err_t append_state(
    greenhouse_telemetry_journal_t *journal,
    greenhouse_telemetry_queue_record_t *record,
    greenhouse_telemetry_record_state_t state,
    const char *reason,
    const char *diagnostic)
{
    const uint64_t record_id = record->record_id;
    journal_state_event_t payload = {
        .record_id = record->record_id,
        .state = (uint8_t)state,
        .retry_count = record->retry_count,
        .reserved = {0},
        .rejection_reason = {0},
        .rejection_diagnostic_length = 0,
    };
    if (state == GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING && payload.retry_count < UINT8_MAX) {
        payload.retry_count++;
    }
    if (reason != NULL) {
        const size_t reason_length = strnlen(reason, sizeof(payload.rejection_reason) - 1);
        memcpy(payload.rejection_reason, reason, reason_length);
    } else {
        memcpy(payload.rejection_reason, record->rejection_reason, sizeof(payload.rejection_reason));
    }
    (void)diagnostic;
    const size_t diagnostic_length = 0;
    payload.rejection_diagnostic_length = 0;
    uint8_t *event_payload = malloc(sizeof(payload) + diagnostic_length);
    if (event_payload == NULL) return ESP_ERR_NO_MEM;
    memcpy(event_payload, &payload, sizeof(payload));
    if (diagnostic_length > 0) memcpy(event_payload + sizeof(payload), diagnostic, diagnostic_length);
    size_t next_offset = 0;
    esp_err_t error = write_event(journal, journal->active_bank, journal->append_offset,
                                  JOURNAL_EVENT_STATE, event_payload, sizeof(payload) + diagnostic_length,
                                  journal->next_event_id, &next_offset);
    if (error == ESP_ERR_INVALID_SIZE) {
        free(event_payload);
        error = compact_journal(journal);
        if (error != ESP_OK) return error;
        record = find_record(journal, record_id);
        if (record == NULL) return ESP_ERR_NOT_FOUND;
        event_payload = malloc(sizeof(payload) + diagnostic_length);
        if (event_payload == NULL) return ESP_ERR_NO_MEM;
        memcpy(event_payload, &payload, sizeof(payload));
        if (diagnostic_length > 0) memcpy(event_payload + sizeof(payload), diagnostic, diagnostic_length);
        error = write_event(journal, journal->active_bank, journal->append_offset,
                            JOURNAL_EVENT_STATE, event_payload, sizeof(payload) + diagnostic_length,
                            journal->next_event_id, &next_offset);
    }
    free(event_payload);
    if (error != ESP_OK) {
        journal->append_offset = journal->bank_size;
        return error;
    }
    record = find_record(journal, record_id);
    if (record == NULL) return ESP_ERR_NOT_FOUND;
    journal->append_offset = next_offset;
    journal->next_event_id++;
    record->state = state;
    record->retry_count = payload.retry_count;
    memcpy(record->rejection_reason, payload.rejection_reason, sizeof(record->rejection_reason));
    if (diagnostic_length > 0) {
        record->rejection_diagnostic_length = (uint16_t)diagnostic_length;
        record->rejection_diagnostic_offset = (uint32_t)(journal->active_bank * journal->bank_size +
            journal->append_offset - event_size(sizeof(payload) + diagnostic_length) +
            sizeof(journal_event_header_t) + sizeof(payload));
    }
    return ESP_OK;
}

static esp_err_t write_record_snapshot(
    greenhouse_telemetry_journal_t *journal,
    size_t bank,
    size_t *offset,
    const greenhouse_telemetry_queue_record_t *record,
    const char *payload,
    uint32_t *new_diagnostic_offset)
{
    journal_record_meta_t meta = {
        .record_id = record->record_id,
        .payload_length = record->payload_length,
        .payload_crc = crc32_bytes(payload, record->payload_length),
        .state = (uint8_t)record->state,
        .retry_count = record->retry_count,
        .reserved = {0},
        .message_id = {0},
        .recorded_at = {0},
        .expires_at = record->expires_at,
        .rejection_reason = {0},
        .rejection_diagnostic_length = record->rejection_diagnostic_length,
    };
    memcpy(meta.message_id, record->message_id, sizeof(meta.message_id));
    memcpy(meta.recorded_at, record->recorded_at, sizeof(meta.recorded_at));
    memcpy(meta.rejection_reason, record->rejection_reason, sizeof(meta.rejection_reason));
    const size_t diagnostic_length = record->rejection_diagnostic_length;
    uint8_t *event_payload = malloc(sizeof(meta) + diagnostic_length + record->payload_length);
    if (event_payload == NULL) return ESP_ERR_NO_MEM;
    memcpy(event_payload, &meta, sizeof(meta));
    if (diagnostic_length > 0) {
        esp_err_t read_error = journal_io_read(journal,
            record->rejection_diagnostic_offset, event_payload + sizeof(meta), diagnostic_length);
        if (read_error != ESP_OK) { free(event_payload); return read_error; }
    }
    memcpy(event_payload + sizeof(meta) + diagnostic_length, payload, record->payload_length);
    const size_t event_start = *offset;
    size_t next_offset = 0;
    esp_err_t error = write_event(journal, bank, *offset, JOURNAL_EVENT_RECORD,
                                  event_payload, sizeof(meta) + diagnostic_length + record->payload_length,
                                  journal->next_event_id++, &next_offset);
    free(event_payload);
    if (error == ESP_OK) {
        *offset = next_offset;
        if (diagnostic_length > 0) {
            *new_diagnostic_offset = (uint32_t)(bank * journal->bank_size +
                event_start + sizeof(journal_event_header_t) + sizeof(meta));
        }
    }
    return error;
}

static esp_err_t compact_journal(greenhouse_telemetry_journal_t *journal)
{
    const size_t new_bank = 1U - journal->active_bank;
    esp_err_t error = journal->io.erase(journal->io.context,
                                        new_bank * journal->bank_size,
                                        journal->bank_size);
    if (error != ESP_OK) return error;

    const uint64_t new_generation = journal->generation + 1U;
    journal_bank_header_t header = {
        .magic = JOURNAL_BANK_MAGIC,
        .version = JOURNAL_FORMAT_VERSION,
        .reserved = 0,
        .generation = new_generation,
        .crc = 0,
        .next_record_id = journal->next_record_id,
        .last_recorded_at = {0},
        .padding = {0},
    };
    memcpy(header.last_recorded_at, journal->last_recorded_at,
           sizeof(header.last_recorded_at));
    header.crc = bank_header_crc(&header);
    error = journal_io_write(journal, new_bank * journal->bank_size,
                             &header, sizeof(header));
    if (error != ESP_OK) return error;
    error = journal_io_verify(journal, new_bank * journal->bank_size,
                              &header, sizeof(header));
    if (error != ESP_OK) return error;

    size_t offset = sizeof(header) + sizeof(journal_commit_t);
    uint32_t new_diagnostic_offsets[GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS] = {0};
    char *payload = malloc(GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE + 1);
    if (payload == NULL) return ESP_ERR_NO_MEM;
    for (size_t index = 0; index < journal->record_count; ++index) {
        const greenhouse_telemetry_queue_record_t *record = &journal->records[index];
        if (record->state == GREENHOUSE_TELEMETRY_RECORD_COMPLETED ||
            record->state == GREENHOUSE_TELEMETRY_RECORD_DROPPED ||
            record->state == GREENHOUSE_TELEMETRY_RECORD_EXPIRED) continue;
        if (record->state == GREENHOUSE_TELEMETRY_RECORD_CREATED) { free(payload); return ESP_ERR_INVALID_STATE; }
        if (record->payload_length > GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE) { free(payload); return ESP_ERR_INVALID_SIZE; }
        /* The old bank remains authoritative until the new bank commit is written. */
        const size_t old_bank = journal->active_bank;
        const size_t old_append = journal->append_offset;
        journal->active_bank = old_bank;
        journal->append_offset = old_append;
        error = greenhouse_telemetry_journal_read_payload(journal, record->record_id,
            payload, GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE + 1U, NULL);
        if (error != ESP_OK) { free(payload); return error; }
        error = write_record_snapshot(journal, new_bank, &offset, record, payload,
                                      &new_diagnostic_offsets[index]);
        if (error != ESP_OK) { free(payload); return error; }
    }
    free(payload);

    journal_commit_t commit = {
        .magic = JOURNAL_COMMIT_MAGIC,
        .value = JOURNAL_COMMIT_VALUE,
        .event_id = new_generation,
    };
    error = journal_io_write(journal, new_bank * journal->bank_size + sizeof(header),
                             &commit, sizeof(commit));
    if (error != ESP_OK) return error;
    error = journal_io_verify(journal, new_bank * journal->bank_size + sizeof(header),
                              &commit, sizeof(commit));
    if (error != ESP_OK) return error;

    journal->active_bank = new_bank;
    journal->generation = new_generation;
    journal->append_offset = offset;
    size_t retained = 0;
    for (size_t index = 0; index < journal->record_count; ++index) {
        if (journal->records[index].state == GREENHOUSE_TELEMETRY_RECORD_COMPLETED ||
            journal->records[index].state == GREENHOUSE_TELEMETRY_RECORD_DROPPED ||
            journal->records[index].state == GREENHOUSE_TELEMETRY_RECORD_EXPIRED) continue;
        if (journal->records[index].rejection_diagnostic_length > 0) {
            journal->records[index].rejection_diagnostic_offset = new_diagnostic_offsets[index];
        }
        if (retained != index) journal->records[retained] = journal->records[index];
        retained++;
    }
    journal->record_count = retained;
    journal->recovered_torn_tail = false;
    return ESP_OK;
}

static bool is_blank_partition(greenhouse_telemetry_journal_t *journal)
{
    uint8_t *sample = malloc(journal->sector_size);
    if (sample == NULL) return false;
    for (size_t offset = 0; offset < journal->io.size; offset += journal->sector_size) {
        const size_t length = journal->io.size - offset < journal->sector_size
                                  ? journal->io.size - offset : journal->sector_size;
        if (journal_io_read(journal, offset, sample, length) != ESP_OK) {
            free(sample);
            return false;
        }
        for (size_t index = 0; index < length; ++index) {
            if (sample[index] != UINT8_MAX) {
                free(sample);
                return false;
            }
        }
    }
    free(sample);
    return true;
}

esp_err_t greenhouse_telemetry_journal_init(
    greenhouse_telemetry_journal_t *journal,
    const greenhouse_telemetry_journal_io_t *io)
{
    if (journal == NULL || io == NULL || io->read == NULL || io->write == NULL ||
        io->erase == NULL || io->sector_size < JOURNAL_ALIGNMENT ||
        io->size < io->sector_size * 8U ||
        io->sector_size % JOURNAL_ALIGNMENT != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(journal, 0, sizeof(*journal));
    journal->io = *io;
    journal->sector_size = io->sector_size;
    journal->bank_size = (io->size / 2U / io->sector_size) * io->sector_size;
    if (journal->bank_size < io->sector_size * 4U) return ESP_ERR_INVALID_SIZE;
    journal->next_record_id = 1;
    journal->next_event_id = 1;

    uint64_t generation0 = 0;
    uint64_t generation1 = 0;
    const bool bank0 = bank_is_committed(journal, 0, &generation0);
    const bool bank1 = bank_is_committed(journal, 1, &generation1);
    if (!bank0 && !bank1) {
        if (!is_blank_partition(journal)) return ESP_ERR_INVALID_STATE;
        esp_err_t error = journal->io.erase(journal->io.context, 0, journal->io.size);
        if (error != ESP_OK) return error;
        error = write_bank_header(journal, 0, 1);
        if (error != ESP_OK) return error;
        journal->active_bank = 0;
        journal->generation = 1;
        journal->append_offset = sizeof(journal_bank_header_t) + sizeof(journal_commit_t);
    } else {
        journal->active_bank = bank1 && (!bank0 || generation1 > generation0) ? 1 : 0;
        journal->generation = journal->active_bank == 0 ? generation0 : generation1;
        esp_err_t error = scan_bank(journal, journal->active_bank, &journal->append_offset);
        if (error != ESP_OK) return error;
    }
    journal->initialized = true;

    if (journal->recovered_corrupt_events > 0) {
        ESP_LOGW(TAG, "Recovered %lu corrupt committed event(s); compacting intact records into a new bank",
                 (unsigned long)journal->recovered_corrupt_events);
        if (journal->recovered_state_history_gap) {
            ESP_LOGW(TAG, "State history after the damaged event was discarded; in-flight records will be replayed safely");
        }
        esp_err_t error = compact_journal(journal);
        if (error != ESP_OK) return error;
    }

    for (;;) {
        bool recovered_record = false;
        for (size_t index = 0; index < journal->record_count; ++index) {
            greenhouse_telemetry_queue_record_t *record = &journal->records[index];
            if (record->state == GREENHOUSE_TELEMETRY_RECORD_PUBLISHING ||
                record->state == GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_PUBACK ||
                record->state == GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_BACKEND_ACK) {
                esp_err_t error = append_state(journal, record,
                    GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING, NULL, NULL);
                if (error != ESP_OK) return error;
                recovered_record = true;
                break;
            }
        }
        if (!recovered_record) break;
    }
    return ESP_OK;
}

esp_err_t greenhouse_telemetry_journal_enqueue(
    greenhouse_telemetry_journal_t *journal,
    const char *message_id,
    const char *recorded_at,
    const char *payload,
    size_t payload_length,
    uint64_t *record_id)
{
    if (journal == NULL || !journal->initialized ||
        !greenhouse_telemetry_message_id_is_valid(message_id) || recorded_at == NULL || payload == NULL ||
        payload_length == 0 || payload_length > GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE ||
        record_id == NULL || journal->next_record_id == 0 ||
        journal->next_record_id == UINT64_MAX ||
        !greenhouse_time_is_valid_utc_timestamp(recorded_at) ||
        strnlen(recorded_at, 25) != 24) {
        return ESP_ERR_INVALID_ARG;
    }
    uint64_t recorded_epoch = 0;
    if (greenhouse_time_utc_timestamp_to_epoch_milliseconds(recorded_at, &recorded_epoch) != ESP_OK ||
        recorded_epoch > UINT64_MAX - GREENHOUSE_TELEMETRY_TTL_MILLISECONDS) return ESP_ERR_INVALID_ARG;
    const uint64_t expires_at = recorded_epoch + GREENHOUSE_TELEMETRY_TTL_MILLISECONDS;
    for (size_t index = 0; index < journal->record_count; ++index) {
        if (strcmp(journal->records[index].message_id, message_id) == 0) return ESP_ERR_INVALID_ARG;
    }
    size_t live_count = 0;
    for (size_t index = 0; index < journal->record_count; ++index) {
        const greenhouse_telemetry_record_state_t state = journal->records[index].state;
        if (state != GREENHOUSE_TELEMETRY_RECORD_COMPLETED &&
            state != GREENHOUSE_TELEMETRY_RECORD_DROPPED &&
            state != GREENHOUSE_TELEMETRY_RECORD_EXPIRED) live_count++;
    }
    if (live_count >= GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS) return ESP_ERR_NO_MEM;
    if (journal->record_count >= GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS) {
        esp_err_t error = compact_journal(journal);
        if (error != ESP_OK) return error;
    }
    if (!has_terminal_capacity(journal, payload_length)) return ESP_ERR_NO_MEM;

    greenhouse_telemetry_queue_record_t record = {
        .record_id = journal->next_record_id,
        .message_id = {0},
        .recorded_at = {0},
        .expires_at = expires_at,
        .payload_length = (uint32_t)payload_length,
        .state = GREENHOUSE_TELEMETRY_RECORD_PERSISTED,
        .retry_count = 0,
        .rejection_reason = {0},
        .rejection_diagnostic_length = 0,
    };
    memcpy(record.message_id, message_id, sizeof(record.message_id));
    memcpy(record.recorded_at, recorded_at, sizeof(record.recorded_at));
    journal_record_meta_t meta = {
        .record_id = record.record_id,
        .payload_length = (uint32_t)payload_length,
        .payload_crc = crc32_bytes(payload, payload_length),
        .state = (uint8_t)record.state,
        .retry_count = 0,
        .reserved = {0},
        .message_id = {0},
        .recorded_at = {0},
        .expires_at = expires_at,
        .rejection_reason = {0},
        .rejection_diagnostic_length = 0,
    };
    memcpy(meta.message_id, message_id, sizeof(meta.message_id));
    memcpy(meta.recorded_at, recorded_at, sizeof(meta.recorded_at));
    uint8_t *event_payload = malloc(sizeof(meta) + payload_length);
    if (event_payload == NULL) return ESP_ERR_NO_MEM;
    memcpy(event_payload, &meta, sizeof(meta));
    memcpy(event_payload + sizeof(meta), payload, payload_length);
    size_t next_offset = 0;
    esp_err_t error = write_event(journal, journal->active_bank, journal->append_offset,
                                  JOURNAL_EVENT_RECORD, event_payload,
                                  sizeof(meta) + payload_length, journal->next_event_id,
                                  &next_offset);
    if (error == ESP_ERR_INVALID_SIZE) {
        error = compact_journal(journal);
        if (error != ESP_OK) { free(event_payload); return error; }
        error = write_event(journal, journal->active_bank, journal->append_offset,
                            JOURNAL_EVENT_RECORD, event_payload, sizeof(meta) + payload_length,
                            journal->next_event_id, &next_offset);
    }
    free(event_payload);
    if (error != ESP_OK) {
        journal->append_offset = journal->bank_size;
        return error;
    }
    journal->append_offset = next_offset;
    journal->next_event_id++;
    journal->next_record_id++;
    journal->records[journal->record_count++] = record;
    if (journal->last_recorded_at[0] == '\0' || strcmp(recorded_at, journal->last_recorded_at) > 0)
        memcpy(journal->last_recorded_at, recorded_at, sizeof(journal->last_recorded_at));
    *record_id = record.record_id;
    return ESP_OK;
}

esp_err_t greenhouse_telemetry_journal_read_payload(
    greenhouse_telemetry_journal_t *journal,
    uint64_t record_id,
    char *payload,
    size_t payload_capacity,
    size_t *payload_length)
{
    if (journal == NULL || !journal->initialized || payload == NULL) return ESP_ERR_INVALID_ARG;
    const greenhouse_telemetry_queue_record_t *record = NULL;
    for (size_t index = 0; index < journal->record_count; ++index) {
        if (journal->records[index].record_id == record_id) record = &journal->records[index];
    }
    if (record == NULL) return ESP_ERR_NOT_FOUND;

    /* Scan the active bank to locate the immutable original record event. */
    size_t offset = sizeof(journal_bank_header_t) + sizeof(journal_commit_t);
    while (offset + sizeof(journal_event_header_t) <= journal->append_offset) {
        journal_event_header_t header;
        const size_t absolute = journal->active_bank * journal->bank_size + offset;
        esp_err_t error = journal_io_read(journal, absolute, &header, sizeof(header));
        if (error != ESP_OK) return error;
        if (header.magic != JOURNAL_EVENT_MAGIC) break;
        if (header.version != JOURNAL_FORMAT_VERSION) return ESP_ERR_INVALID_STATE;
        if (header.payload_length > JOURNAL_MAX_EVENT_PAYLOAD ||
            header.total_length != event_size(header.payload_length) ||
            header.total_length > journal->bank_size - offset || header.total_length == 0 ||
            header.header_crc != crc32_bytes(&header, offsetof(journal_event_header_t, header_crc))) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        journal_commit_t commit;
        error = journal_io_read(journal, absolute + header.total_length - sizeof(commit),
                                &commit, sizeof(commit));
        if (error != ESP_OK) return error;
        if (commit.magic != JOURNAL_COMMIT_MAGIC || commit.value != JOURNAL_COMMIT_VALUE ||
            commit.event_id != header.event_id) return ESP_ERR_INVALID_RESPONSE;
        if (header.type == JOURNAL_EVENT_RECORD && header.payload_length >= sizeof(journal_record_meta_t)) {
            uint8_t *event_payload = malloc(header.payload_length);
            if (event_payload == NULL) return ESP_ERR_NO_MEM;
            error = journal_io_read(journal, absolute + sizeof(header),
                                    event_payload, header.payload_length);
            if (error != ESP_OK) { free(event_payload); return error; }
            if (header.payload_crc != crc32_bytes(event_payload, header.payload_length)) {
                free(event_payload);
                offset += header.total_length;
                continue;
            }
            journal_record_meta_t meta;
            memcpy(&meta, event_payload, sizeof(meta));
            if (meta.record_id == record_id) {
                if (meta.payload_length >= payload_capacity || meta.payload_length != record->payload_length) {
                    free(event_payload);
                    return ESP_ERR_INVALID_SIZE;
                }
                if (meta.rejection_diagnostic_length >= GREENHOUSE_TELEMETRY_QUEUE_DIAGNOSTIC_SIZE ||
                    sizeof(meta) + meta.rejection_diagnostic_length > header.payload_length ||
                    meta.payload_length != header.payload_length - sizeof(meta) - meta.rejection_diagnostic_length ||
                    meta.payload_crc != crc32_bytes(event_payload + sizeof(meta) + meta.rejection_diagnostic_length, meta.payload_length)) {
                    free(event_payload);
                    return ESP_ERR_INVALID_RESPONSE;
                }
                memcpy(payload, event_payload + sizeof(meta) + meta.rejection_diagnostic_length, meta.payload_length);
                if (payload_length != NULL) *payload_length = meta.payload_length;
                payload[meta.payload_length] = '\0';
                free(event_payload);
                return ESP_OK;
            }
            free(event_payload);
        }
        offset += header.total_length;
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t greenhouse_telemetry_journal_transition(
    greenhouse_telemetry_journal_t *journal,
    uint64_t record_id,
    greenhouse_telemetry_record_event_t event,
    const char *reason)
{
    return greenhouse_telemetry_journal_transition_with_diagnostic(
        journal, record_id, event, reason, NULL);
}

esp_err_t greenhouse_telemetry_journal_transition_with_diagnostic(
    greenhouse_telemetry_journal_t *journal,
    uint64_t record_id,
    greenhouse_telemetry_record_event_t event,
    const char *reason,
    const char *diagnostic)
{
    if (journal == NULL || !journal->initialized) return ESP_ERR_INVALID_ARG;
    (void)diagnostic;
    greenhouse_telemetry_queue_record_t *record = find_record(journal, record_id);
    if (record == NULL) return ESP_ERR_NOT_FOUND;
    greenhouse_telemetry_record_state_t next;
    if (!greenhouse_telemetry_record_transition(record->state, event, &next)) return ESP_ERR_INVALID_STATE;
    return append_state(journal, record, next, reason, NULL);
}

esp_err_t greenhouse_telemetry_journal_expire(
    greenhouse_telemetry_journal_t *journal, uint64_t now_utc_milliseconds, size_t *expired_count)
{
    if (journal == NULL || !journal->initialized) return ESP_ERR_INVALID_ARG;
    size_t count = 0;
    for (;;) {
        greenhouse_telemetry_queue_record_t *expired = NULL;
        for (size_t index = 0; index < journal->record_count; ++index) {
            greenhouse_telemetry_queue_record_t *candidate = &journal->records[index];
            if (candidate->state != GREENHOUSE_TELEMETRY_RECORD_COMPLETED &&
                candidate->state != GREENHOUSE_TELEMETRY_RECORD_DROPPED &&
                candidate->state != GREENHOUSE_TELEMETRY_RECORD_EXPIRED &&
                now_utc_milliseconds >= candidate->expires_at) {
                expired = candidate;
                break;
            }
        }
        if (expired == NULL) break;
        esp_err_t error = append_state(journal, expired,
            GREENHOUSE_TELEMETRY_RECORD_EXPIRED, "TTL_EXPIRED", NULL);
        if (error != ESP_OK) return error;
        count++;
    }
    if (expired_count != NULL) *expired_count = count;
    return ESP_OK;
}

esp_err_t greenhouse_telemetry_journal_read_diagnostic(
    greenhouse_telemetry_journal_t *journal,
    uint64_t record_id,
    char *diagnostic,
    size_t diagnostic_capacity,
    size_t *diagnostic_length)
{
    if (journal == NULL || !journal->initialized || diagnostic == NULL) return ESP_ERR_INVALID_ARG;
    const greenhouse_telemetry_queue_record_t *record = find_record(journal, record_id);
    if (record == NULL) return ESP_ERR_NOT_FOUND;
    const size_t length = record->rejection_diagnostic_length;
    if (diagnostic_capacity <= length) return ESP_ERR_INVALID_SIZE;
    if (length > 0) {
        esp_err_t error = journal_io_read(journal,
            record->rejection_diagnostic_offset, diagnostic, length);
        if (error != ESP_OK) return error;
    }
    diagnostic[length] = '\0';
    if (diagnostic_length != NULL) *diagnostic_length = length;
    return ESP_OK;
}

esp_err_t greenhouse_telemetry_journal_next_pending(
    const greenhouse_telemetry_journal_t *journal,
    greenhouse_telemetry_queue_record_t *record)
{
    if (journal == NULL || !journal->initialized || record == NULL) return ESP_ERR_INVALID_ARG;
    const greenhouse_telemetry_queue_record_t *selected = NULL;
    for (size_t index = 0; index < journal->record_count; ++index) {
        const greenhouse_telemetry_queue_record_t *candidate = &journal->records[index];
        if (candidate->state != GREENHOUSE_TELEMETRY_RECORD_PERSISTED &&
            candidate->state != GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING) continue;
        if (selected == NULL || candidate->record_id < selected->record_id) selected = candidate;
    }
    if (selected == NULL) return ESP_ERR_NOT_FOUND;
    *record = *selected;
    return ESP_OK;
}

esp_err_t greenhouse_telemetry_journal_list_records(
    const greenhouse_telemetry_journal_t *journal,
    greenhouse_telemetry_queue_record_t *records,
    size_t capacity,
    size_t *record_count)
{
    if (journal == NULL || !journal->initialized || record_count == NULL ||
        (journal->record_count > 0 && records == NULL)) return ESP_ERR_INVALID_ARG;
    *record_count = journal->record_count;
    if (capacity < journal->record_count) return ESP_ERR_INVALID_SIZE;
    if (journal->record_count > 0) {
        memcpy(records, journal->records,
               journal->record_count * sizeof(greenhouse_telemetry_queue_record_t));
    }
    return ESP_OK;
}

esp_err_t greenhouse_telemetry_journal_stats(
    const greenhouse_telemetry_journal_t *journal,
    greenhouse_telemetry_queue_stats_t *stats)
{
    if (journal == NULL || !journal->initialized || stats == NULL) return ESP_ERR_INVALID_ARG;
    memset(stats, 0, sizeof(*stats));
    stats->capacity_bytes = journal->bank_size;
    stats->recovered_torn_tail = journal->recovered_torn_tail;
    stats->recovered_corrupt_events = journal->recovered_corrupt_events;
    stats->free_bytes = journal->append_offset < journal->bank_size
                            ? journal->bank_size - journal->append_offset : 0;
    for (size_t index = 0; index < journal->record_count; ++index) {
        switch (journal->records[index].state) {
        case GREENHOUSE_TELEMETRY_RECORD_COMPLETED: stats->completed_count++; break;
        case GREENHOUSE_TELEMETRY_RECORD_EXPIRED: stats->expired_count++; break;
        case GREENHOUSE_TELEMETRY_RECORD_DROPPED: stats->dropped_count++; break;
        default: stats->pending_count++; break;
        }
    }
    return ESP_OK;
}

