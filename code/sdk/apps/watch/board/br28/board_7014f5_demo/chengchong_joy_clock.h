#ifndef CHENGCHONG_JOY_CLOCK_H
#define CHENGCHONG_JOY_CLOCK_H

#include <string.h>

static int cc_joy_clock_pair(const char *p)
{
    if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9') {
        return -1;
    }
    return (p[0] - '0') * 10 + p[1] - '0';
}

/* ML307Y AT guide 6.5/6.7: mode 2 reports GMT even when CCLK includes the
 * local zone. Mode 1 reports local wall time. Mode 0 disables network updates. */
static int cc_joy_clock_parse(const char *line, unsigned ctzu, unsigned long long *utc_ms)
{
    static const unsigned char month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (!line || !utc_ms || (ctzu != 1 && ctzu != 2) || strncmp(line, "+CCLK:", 6)) {
        return -1;
    }
    const char *p = line + 6;
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p++ != '"' || strlen(p) < 18 || p[2] != '/' || p[5] != '/' ||
        p[8] != ',' || p[11] != ':' || p[14] != ':') {
        return -1;
    }
    int yy = cc_joy_clock_pair(p), month = cc_joy_clock_pair(p + 3), day = cc_joy_clock_pair(p + 6);
    int hour = cc_joy_clock_pair(p + 9), minute = cc_joy_clock_pair(p + 12), second = cc_joy_clock_pair(p + 15);
    // The modem's two-digit years cover 1970..2069. JD requires a 13-digit epoch.
    if (yy < 1 || yy >= 70 || month < 1 || month > 12 || hour < 0 || hour > 23 ||
        minute < 0 || minute > 59 || second < 0 || second > 59) {
        return -1;
    }
    int year = 2000 + yy;
    int leap = (year % 4 == 0);  // No non-leap century occurs in the accepted range.
    if (day < 1 || day > month_days[month - 1] + (month == 2 && leap)) {
        return -1;
    }
    p += 17;
    int quarter_hours = 0;
    if (*p == '+' || *p == '-') {
        int sign = *p++ == '-' ? -1 : 1;
        int quarters = cc_joy_clock_pair(p);
        if (quarters < 0 || quarters > (sign < 0 ? 48 : 56)) {
            return -1;
        }
        quarter_hours = sign * quarters;
        p += 2;
    } else if (ctzu == 1) {
        return -1;
    }
    if (*p++ != '"') {
        return -1;
    }
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p) {
        return -1;
    }
    unsigned days = (year - 1970) * 365 + (year - 1) / 4 - 1969 / 4;
    for (int i = 1; i < month; ++i) {
        days += month_days[i - 1] + (i == 2 && leap);
    }
    int seconds_in_day = hour * 3600 + minute * 60 + second;
    if (ctzu == 1) {
        seconds_in_day -= quarter_hours * 900;
    }
    unsigned long long epoch = ((long long)(days + day - 1) * 86400 + seconds_in_day) * 1000;
    if (epoch < 1000000000000ULL) {
        return -1;
    }
    *utc_ms = epoch;
    return 0;
}

#endif
