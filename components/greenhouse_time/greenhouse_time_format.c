#include "greenhouse_time.h"

#include <string.h>
#include <stdint.h>

#define GREENHOUSE_TIME_MIN_VALID_EPOCH_MILLISECONDS UINT64_C(1577836800000)

static bool is_leap_year(int year)
{
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

bool greenhouse_time_is_valid_utc_timestamp(const char *timestamp)
{
    if (timestamp == NULL || strlen(timestamp) != 24 ||
        timestamp[4] != '-' || timestamp[7] != '-' || timestamp[10] != 'T' ||
        timestamp[13] != ':' || timestamp[16] != ':' || timestamp[19] != '.' ||
        timestamp[23] != 'Z') {
        return false;
    }
    for (size_t index = 0; index < 24; ++index) {
        if (index == 4 || index == 7 || index == 10 || index == 13 ||
            index == 16 || index == 19 || index == 23) {
            continue;
        }
        if (timestamp[index] < '0' || timestamp[index] > '9') {
            return false;
        }
    }
    const int year = (timestamp[0] - '0') * 1000 + (timestamp[1] - '0') * 100 +
                     (timestamp[2] - '0') * 10 + timestamp[3] - '0';
    const int month = (timestamp[5] - '0') * 10 + timestamp[6] - '0';
    const int day = (timestamp[8] - '0') * 10 + timestamp[9] - '0';
    const int hour = (timestamp[11] - '0') * 10 + timestamp[12] - '0';
    const int minute = (timestamp[14] - '0') * 10 + timestamp[15] - '0';
    const int second = (timestamp[17] - '0') * 10 + timestamp[18] - '0';
    const int milliseconds = (timestamp[20] - '0') * 100 +
                             (timestamp[21] - '0') * 10 + timestamp[22] - '0';
    static const int days_per_month[] = {31, 28, 31, 30, 31, 30,
                                         31, 31, 30, 31, 30, 31};
    if (year < 2020 || month < 1 || month > 12 || hour > 23 || minute > 59 ||
        second > 59 || milliseconds > 999) {
        return false;
    }
    int max_day = days_per_month[month - 1];
    if (month == 2 && is_leap_year(year)) {
        max_day = 29;
    }
    return day >= 1 && day <= max_day;
}

esp_err_t greenhouse_time_utc_timestamp_to_epoch_milliseconds(
    const char *timestamp, uint64_t *milliseconds)
{
    if (milliseconds == NULL || !greenhouse_time_is_valid_utc_timestamp(timestamp)) {
        return ESP_ERR_INVALID_ARG;
    }
    int year = (timestamp[0] - '0') * 1000 + (timestamp[1] - '0') * 100 +
               (timestamp[2] - '0') * 10 + timestamp[3] - '0';
    const unsigned month = (unsigned)((timestamp[5] - '0') * 10 + timestamp[6] - '0');
    const unsigned day = (unsigned)((timestamp[8] - '0') * 10 + timestamp[9] - '0');
    const unsigned hour = (unsigned)((timestamp[11] - '0') * 10 + timestamp[12] - '0');
    const unsigned minute = (unsigned)((timestamp[14] - '0') * 10 + timestamp[15] - '0');
    const unsigned second = (unsigned)((timestamp[17] - '0') * 10 + timestamp[18] - '0');
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned year_of_era = (unsigned)(year - era * 400);
    const unsigned adjusted_month = month > 2 ? month - 3U : month + 9U;
    const unsigned day_of_year = (153U * adjusted_month + 2U) / 5U + day - 1U;
    const unsigned day_of_era = year_of_era * 365U + year_of_era / 4U - year_of_era / 100U + day_of_year;
    const int64_t days = (int64_t)era * 146097 + (int64_t)day_of_era - 719468;
    const uint64_t epoch_seconds = (uint64_t)(days * 86400 + (int64_t)hour * 3600 +
                                               (int64_t)minute * 60 + second);
    const uint64_t milliseconds_part = (uint64_t)(timestamp[20] - '0') * 100U +
        (uint64_t)(timestamp[21] - '0') * 10U + (uint64_t)(timestamp[22] - '0');
    *milliseconds = epoch_seconds * 1000U + milliseconds_part;
    return ESP_OK;
}

bool greenhouse_time_utc_epoch_is_trusted(bool synchronized, uint64_t milliseconds)
{
    return synchronized && milliseconds >= GREENHOUSE_TIME_MIN_VALID_EPOCH_MILLISECONDS;
}
