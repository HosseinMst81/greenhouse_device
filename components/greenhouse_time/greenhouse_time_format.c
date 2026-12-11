#include "greenhouse_time.h"

#include <string.h>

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
