/* Calendars (kly/celestial.h): Gregorian dates from seconds since
 * 2000-01-01 00:00 UTC, and designed calendars whose years grow by
 * intercalary days. Integer arithmetic from the day number on; the only
 * float step is the day itself (floor of time / day length). */
#include "celestial_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static void set_name(char *dst, const char *src) {
    size_t n = strlen(src);
    if (n >= KLY_CELESTIAL_NAME) n = KLY_CELESTIAL_NAME - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

void kly_calendar_default(KlyCalendarDesc *c, KlyCalendarKind kind) {
    memset(c, 0, sizeof *c);
    c->kind = kind;
    c->day_seconds = 86400.0;
    static const char *const units[3] = { "hour", "minute", "second" };
    static const uint32_t counts[3] = { 24, 60, 60 };
    c->unit_count = 3;
    for (uint32_t i = 0; i < 3; ++i) {
        set_name(c->units[i].name, units[i]);
        c->units[i].count = counts[i];
    }
    if (kind == KLY_CALENDAR_GREGORIAN) {
        static const char *const names[12] = { "January", "February", "March",     "April",   "May",      "June",
                                               "July",    "August",   "September", "October", "November", "December" };
        static const uint32_t days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        c->month_count = 12;
        for (uint32_t i = 0; i < 12; ++i) {
            set_name(c->months[i].name, names[i]);
            c->months[i].days = days[i];
        }
        return;
    }
    c->month_count = 12;
    for (uint32_t i = 0; i < 12; ++i) {
        char name[KLY_CELESTIAL_NAME];
        snprintf(name, sizeof name, "Month %u", i + 1);
        set_name(c->months[i].name, name);
        c->months[i].days = 30;
    }
    set_name(c->intercalary_name, "Intercalary day");
}

double kly_calendar_day_seconds(const KlyCalendarDesc *c) {
    if (c->kind == KLY_CALENDAR_GREGORIAN) return 86400.0;
    return c->day_seconds > 0 ? c->day_seconds : 86400.0;
}

/* ---- Gregorian (Howard Hinnant's days_from_civil / civil_from_days) ---- */

static int64_t days_from_civil(int64_t y, uint32_t m, uint32_t d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    uint32_t yoe = (uint32_t)(y - era * 400);
    uint32_t doy = (153 * (m + (m > 2 ? (uint32_t)-3 : 9)) + 2) / 5 + d - 1;
    uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int64_t *y, uint32_t *m, uint32_t *d) {
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint32_t doe = (uint32_t)(z - era * 146097);
    uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = (int64_t)yoe + era * 400;
    uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint32_t mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = yy + (*m <= 2);
}

static const int64_t EPOCH_UNIX_DAYS = 10957; /* 2000-01-01 */

static bool leap(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

double kly_calendar_gregorian_time(int32_t year, uint32_t month, uint32_t day, double hours) {
    int64_t days = days_from_civil(year, month ? month : 1, day ? day : 1) - EPOCH_UNIX_DAYS;
    return (double)days * 86400.0 + hours * 3600.0;
}

/* ---- custom years ---- */

static uint32_t regular_days(const KlyCalendarDesc *c) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < c->month_count && i < KLY_CALENDAR_MAX_MONTHS; ++i) n += c->months[i].days;
    return n ? n : 1;
}

static uint32_t extra_days(const KlyCalendarDesc *c, uint64_t seed, int32_t year) {
    uint32_t e = 0;
    if (c->leap_every && c->leap_days && ((int64_t)year % (int64_t)c->leap_every) == 0) e += c->leap_days;
    if (c->intercalary_max > 0) {
        uint32_t lo = KLY_MIN(c->intercalary_min, c->intercalary_max), hi = c->intercalary_max;
        e += lo + (uint32_t)(celestial_hash(seed, 0x9ea5u, (uint64_t)(int64_t)year) % (uint64_t)(hi - lo + 1));
    }
    return e;
}

static const KlyCalendarYear *authored(const KlyCalendarDesc *c, int32_t year) {
    for (uint32_t i = 0; i < c->year_count && i < KLY_CALENDAR_MAX_YEARS; ++i)
        if (c->years[i].year == year) return &c->years[i];
    return NULL;
}

uint32_t kly_calendar_year_days(const KlyCalendarDesc *c, uint64_t seed, int32_t year) {
    if (c->kind == KLY_CALENDAR_GREGORIAN) return leap(year) ? 366 : 365;
    const KlyCalendarYear *a = authored(c, year);
    if (a) return KLY_MAX(a->days, regular_days(c));
    return regular_days(c) + extra_days(c, seed, year);
}

/* The year holding `day` (days since the epoch) and the day it starts on.
 * Walks year by year from the epoch: years are short beside the times
 * games run for. */
static int32_t custom_year(const KlyCalendarDesc *c, uint64_t seed, int64_t day, int64_t *start) {
    int32_t y = c->first_year;
    int64_t s = 0;
    if (day >= 0) {
        for (;;) {
            int64_t n = kly_calendar_year_days(c, seed, y);
            if (day < s + n) break;
            s += n;
            y++;
        }
    } else {
        while (day < s) {
            y--;
            s -= kly_calendar_year_days(c, seed, y);
        }
    }
    *start = s;
    return y;
}

/* Where the k-th of e intercalary days sits among a year's days: after
 * floor((k + 1) * regular / (e + 1)) regular days. */
static uint32_t intercalary_slot(uint32_t regular, uint32_t e, uint32_t k) {
    return (uint32_t)(((uint64_t)(k + 1) * regular) / (e + 1)) + k;
}

static void fill_units(const KlyCalendarDesc *c, double frac, KlyCalendarDate *out) {
    uint32_t n = KLY_MIN(c->unit_count, KLY_CALENDAR_MAX_UNITS);
    out->unit_count = n;
    /* the smallest unit's count of the day, as an integer */
    uint64_t total = 1;
    for (uint32_t i = 0; i < n; ++i) total *= KLY_MAX(c->units[i].count, 1u);
    uint64_t v = (uint64_t)floor(frac * (double)total);
    if (v >= total) v = total - 1;
    for (uint32_t i = n; i-- > 0;) {
        uint32_t cnt = KLY_MAX(c->units[i].count, 1u);
        out->units[i] = (uint32_t)(v % cnt);
        v /= cnt;
    }
}

void kly_calendar_date(const KlyCalendarDesc *c, uint64_t seed, double time, KlyCalendarDate *out) {
    memset(out, 0, sizeof *out);
    double ds = kly_calendar_day_seconds(c);
    double local = time + (c->kind == KLY_CALENDAR_GREGORIAN ? (double)c->utc_offset * 3600.0 : 0.0);
    double fd = floor(local / ds);
    int64_t day = (int64_t)fd;
    double frac = (local - fd * ds) / ds;
    if (frac < 0) frac = 0;
    if (frac >= 1) frac = nextafter(1.0, 0.0);
    out->day = day;
    out->day_fraction = frac;
    if (c->kind == KLY_CALENDAR_GREGORIAN) {
        int64_t y;
        uint32_t m, d;
        civil_from_days(day + EPOCH_UNIX_DAYS, &y, &m, &d);
        out->year = (int32_t)y;
        out->month = m - 1;
        out->day_of_month = d - 1;
        out->day_of_year = (uint32_t)(day + EPOCH_UNIX_DAYS - days_from_civil(y, 1, 1));
        out->year_days = leap(y) ? 366 : 365;
    } else {
        int64_t start;
        out->year = custom_year(c, seed, day, &start);
        out->day_of_year = (uint32_t)(day - start);
        out->year_days = kly_calendar_year_days(c, seed, out->year);
        uint32_t reg = regular_days(c), e = out->year_days - reg;
        const KlyCalendarYear *a = authored(c, out->year);
        if (a && a->intercalary && a->intercalary < e) {
            /* fewer intercalary days than the year has beyond its months:
             * the rest lengthen the last month */
            e = a->intercalary;
        }
        /* intercalary days before (or at) this one */
        uint32_t before = 0;
        out->month = 0;
        for (uint32_t k = 0; k < e; ++k) {
            uint32_t slot = intercalary_slot(reg, e, k);
            if (slot == out->day_of_year) {
                out->intercalary = true;
                out->month = KLY_CALENDAR_INTERCALARY;
                out->day_of_month = k;
                break;
            }
            if (slot < out->day_of_year) before++;
        }
        if (!out->intercalary) {
            uint32_t r = out->day_of_year - before;
            uint32_t m = 0;
            while (m + 1 < c->month_count && r >= c->months[m].days) r -= c->months[m++].days;
            (void)reg;
            out->month = m;
            out->day_of_month = r;
        }
    }
    out->year_fraction = (float)(((double)out->day_of_year + frac) / (double)KLY_MAX(out->year_days, 1u));
    fill_units(c, frac, out);
}

double kly_calendar_time(const KlyCalendarDesc *c, uint64_t seed, int32_t year, uint32_t day_of_year, double seconds) {
    if (c->kind == KLY_CALENDAR_GREGORIAN)
        return (double)(days_from_civil(year, 1, 1) - EPOCH_UNIX_DAYS + day_of_year) * 86400.0 + seconds -
               (double)c->utc_offset * 3600.0;
    int64_t s = 0;
    if (year >= c->first_year)
        for (int32_t y = c->first_year; y < year; ++y) s += kly_calendar_year_days(c, seed, y);
    else
        for (int32_t y = c->first_year; y > year;) s -= kly_calendar_year_days(c, seed, --y);
    return (double)(s + day_of_year) * kly_calendar_day_seconds(c) + seconds;
}

/* ---- authored years from JSON ---- */

static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    return p;
}

static int year_cmp(const void *a, const void *b) {
    int32_t x = ((const KlyCalendarYear *)a)->year, y = ((const KlyCalendarYear *)b)->year;
    return x < y ? -1 : x > y;
}

bool kly_calendar_import_years(KlyCalendarDesc *c, const char *json, char *err, size_t err_size) {
    KlyCalendarYear years[KLY_CALENDAR_MAX_YEARS];
    uint32_t n = 0;
    const char *p = skip_ws(json ? json : "");
#define FAIL(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); return false; } while (0)
    if (*p != '[') FAIL("expected a list of years");
    p = skip_ws(p + 1);
    while (*p && *p != ']') {
        if (*p != '{') FAIL("expected an object at offset %d", (int)(p - json));
        p = skip_ws(p + 1);
        int64_t year = INT64_MIN, days = -1, inter = -1;
        while (*p && *p != '}') {
            if (*p != '"') FAIL("expected a key at offset %d", (int)(p - json));
            const char *k = ++p;
            while (*p && *p != '"') ++p;
            size_t kl = (size_t)(p - k);
            if (!*p) FAIL("unterminated key");
            p = skip_ws(p + 1);
            if (*p != ':') FAIL("expected ':' at offset %d", (int)(p - json));
            p = skip_ws(p + 1);
            char *end;
            double v = strtod(p, &end);
            if (end == p) {
                /* skip a value that isn't a number: a string */
                if (*p != '"') FAIL("expected a number at offset %d", (int)(p - json));
                ++p;
                while (*p && *p != '"') ++p;
                if (*p) ++p;
            } else {
                p = end;
                if (kl == 4 && strncmp(k, "year", 4) == 0) year = (int64_t)v;
                else if (kl == 4 && strncmp(k, "days", 4) == 0) days = (int64_t)v;
                else if (kl == 11 && strncmp(k, "intercalary", 11) == 0) inter = (int64_t)v;
            }
            p = skip_ws(p);
            if (*p == ',') p = skip_ws(p + 1);
        }
        if (*p != '}') FAIL("unterminated object");
        p = skip_ws(p + 1);
        if (year == INT64_MIN || days <= 0) FAIL("a year needs \"year\" and \"days\"");
        if (n < KLY_CALENDAR_MAX_YEARS) {
            uint32_t reg = regular_days(c);
            years[n++] = (KlyCalendarYear){ (int32_t)year, (uint32_t)days,
                                            inter >= 0 ? (uint32_t)inter : (uint32_t)(days > (int64_t)reg ? days - reg : 0) };
        }
        if (*p == ',') p = skip_ws(p + 1);
    }
    if (*p != ']') FAIL("unterminated list");
#undef FAIL
    qsort(years, n, sizeof years[0], year_cmp);
    memcpy(c->years, years, sizeof years[0] * n);
    c->year_count = n;
    return true;
}
