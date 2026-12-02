#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include "nexora/timer/timer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../../src/timer/timer-internal.h"

static int parse_timer_text(const char *name, const char *text, nx_timer_unit *unit,
                            nx_unit_diag *diag)
{
    char dir[256];
    char file[96];
    char path[512];

    if (!nx_tmp_make(dir, sizeof(dir), "timercfg")) {
        return 0;
    }
    (void)snprintf(file, sizeof(file), "%s.timer", name);
    if (!nx_tmp_write(dir, file, text)) {
        return 0;
    }
    (void)snprintf(path, sizeof(path), "%s/%s", dir, file);
    return nx_timer_unit_parse_file(path, unit, diag) == NX_OK;
}

static void nx_test_full_timer_unit(void)
{
    static const char *text =
        "[Unit]\n"
        "Description=Backup timer\n"
        "[Timer]\n"
        "OnBootSec=1s\n"
        "OnStartupSec=2s\n"
        "OnActiveSec=3s\n"
        "OnUnitActiveSec=4s\n"
        "OnUnitInactiveSec=5s\n"
        "OnCalendar=daily\n"
        "Persistent=yes\n"
        "AccuracySec=100ms\n"
        "Unit=backup.service\n";
    nx_timer_unit unit;
    nx_unit_diag diag;

    NX_CHECK(parse_timer_text("backup-timer", text, &unit, &diag));
    NX_CHECK_STR(unit.name, "backup-timer");
    NX_CHECK_STR(unit.description, "Backup timer");
    NX_CHECK_STR(unit.service, "backup");
    NX_CHECK(unit.has_boot && unit.has_startup && unit.has_active);
    NX_CHECK(unit.has_unit_active && unit.has_unit_inactive);
    NX_CHECK_INT(unit.boot_us, 1000000);
    NX_CHECK_INT(unit.startup_us, 2000000);
    NX_CHECK_INT(unit.active_us, 3000000);
    NX_CHECK_INT(unit.unit_active_us, 4000000);
    NX_CHECK_INT(unit.unit_inactive_us, 5000000);
    NX_CHECK_INT(unit.accuracy_us, 100000);
    NX_CHECK(unit.calendar_set);
    NX_CHECK_INT(unit.calendar.kind, NX_CALENDAR_DAILY);
    NX_CHECK(unit.persistent);
}

static void nx_test_defaults(void)
{
    nx_timer_unit unit;
    nx_unit_diag diag;

    NX_CHECK(parse_timer_text("defaults", "[Timer]\nOnActiveSec=1\n", &unit, &diag));
    NX_CHECK_STR(unit.service, "defaults");
    NX_CHECK_INT(unit.active_us, 1000000);
    NX_CHECK_INT(unit.accuracy_us, 60ULL * 1000000ULL);
    NX_CHECK(!unit.calendar_set);
    NX_CHECK(!unit.persistent);
}

static void nx_test_rejections(void)
{
    nx_timer_unit unit;
    nx_unit_diag diag;

    NX_CHECK(!parse_timer_text("bad1", "[Timer]\nAccuracySec=1s\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "missing On") != NULL);
    NX_CHECK(!parse_timer_text("bad2", "[Timer]\nOnActiveSec=-5s\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "duration") != NULL);
    NX_CHECK(!parse_timer_text("bad2space", "[Timer]\nOnActiveSec= -1us\n", &unit,
                               &diag));
    NX_CHECK(!parse_timer_text("bad3", "[Timer]\nOnActiveSec=5x\n", &unit, &diag));
    NX_CHECK(parse_timer_text("multi", "[Timer]\nOnActiveSec=1s\nOnActiveSec=2s\n", &unit,
                              &diag));
    NX_CHECK_INT(unit.trigger_count, 2);
    NX_CHECK(!parse_timer_text("bad5", "[Timer]\nPersistent=yes\nOnActiveSec=1s\n", &unit,
                               &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "Persistent") != NULL);
    NX_CHECK(parse_timer_text("weekday", "[Timer]\nOnCalendar=Mon..Fri 12:00:00\n", &unit,
                              &diag));
    NX_CHECK_INT(unit.calendar.kind, NX_CALENDAR_CUSTOM);
    NX_CHECK_INT(unit.calendar.weekdays, 0x3e);
    NX_CHECK(!parse_timer_text("bad7", "[Timer]\nOnCalendar=25:00\n", &unit, &diag));
    NX_CHECK(parse_timer_text("twocal", "[Timer]\nOnCalendar=daily\nOnCalendar=hourly\n",
                              &unit, &diag));
    NX_CHECK_INT(unit.calendar_count, 2);
    NX_CHECK(!parse_timer_text("bad9", "[Timer]\nOnActiveSec=1s\nBogus=1\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "unsupported") != NULL);
    NX_CHECK(!parse_timer_text("bad10", "[Install]\nWantedBy=x\n", &unit, &diag));
    NX_CHECK(!parse_timer_text("bad11", "[Timer]\nOnActiveSec=1s\nUnit=a\nUnit=b\n", &unit,
                               &diag));
    NX_CHECK(!parse_timer_text("bad12", "[Timer]\nOnCalendar=2023-02-30 00:00:00\n", &unit,
                               &diag));
    NX_CHECK(!parse_timer_text("bad13", "[Timer]\nOnActiveSec=1s\nRandomizedDelaySec=2x\n",
                               &unit, &diag));
    NX_CHECK(!parse_timer_text("bad14", "[Timer]\nOnActiveSec=1s\nWakeSystem=yes\n", &unit,
                               &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "WakeSystem=yes") != NULL);
    NX_CHECK(!parse_timer_text("bad15", "[Timer]\nOnCalendar=*-*-* 25:00:00\n", &unit, &diag));
    /* Regression: stepped values whose first value exceeds the field maximum
     * must be rejected instead of producing an empty bitset and a long search. */
    {
        nx_calendar cal;
        NX_CHECK_INT(nx_calendar_parse("*-*-* 7/2:7/5:72/2", &cal, &diag), NX_ERR_PARSE);
        NX_CHECK_INT(nx_calendar_parse("*-*-* 7/2:7/5:60/2", &cal, &diag), NX_ERR_PARSE);
        NX_CHECK_INT(nx_calendar_parse("*-*-* 24/2:00:00", &cal, &diag), NX_ERR_PARSE);
        NX_CHECK_INT(nx_calendar_parse("*-*-* 00:60/2:00", &cal, &diag), NX_ERR_PARSE);
    }
    NX_CHECK(parse_timer_text("nocc", "[Timer]\nOnClockChange=no\nOnTimezoneChange=no\n"
                               "OnActiveSec=1s\n", &unit, &diag));
    NX_CHECK_INT(unit.trigger_count, 1);
    NX_CHECK(!unit.on_clock_change);
    NX_CHECK(!unit.on_timezone_change);
}

static void nx_test_full_calendar_and_options(void)
{
    nx_timer_unit unit;
    nx_unit_diag diag;
    static const char *text =
        "[Timer]\n"
        "OnBootSec=1s\n"
        "OnBootSec=5s\n"
        "OnCalendar=Mon..Fri 09:00\n"
        "OnCalendar=*-*-* 18:30:00\n"
        "OnClockChange=yes\n"
        "OnTimezoneChange=yes\n"
        "RandomizedDelaySec=2s\n"
        "FixedRandomDelay=yes\n"
        "RemainAfterElapse=no\n"
        "WakeSystem=no\n"
        "Unit=job\n";

    NX_CHECK(parse_timer_text("fullcal", text, &unit, &diag));
    NX_CHECK_INT(unit.trigger_count, 6);
    NX_CHECK_INT(unit.calendar_count, 2);
    NX_CHECK_INT(unit.triggers[0].kind, NX_TIMER_TRIGGER_BOOT);
    NX_CHECK_INT(unit.triggers[1].offset_us, 5000000);
    NX_CHECK_INT(unit.triggers[2].kind, NX_TIMER_TRIGGER_CALENDAR);
    NX_CHECK_INT(unit.triggers[2].calendar.weekdays, 0x3e);
    NX_CHECK_INT(unit.triggers[4].kind, NX_TIMER_TRIGGER_CLOCK_CHANGE);
    NX_CHECK_INT(unit.triggers[5].kind, NX_TIMER_TRIGGER_TIMEZONE_CHANGE);
    NX_CHECK_INT(unit.randomized_delay_us, 2000000);
    NX_CHECK(unit.fixed_random_delay);
    NX_CHECK(!unit.remain_after_elapse);
}

static void nx_test_calendar_parser(void)
{
    nx_calendar cal;
    nx_unit_diag diag;
    time_t anchor = 1700000000; /* 2023-11-14 UTC */
    time_t next;

    NX_CHECK_INT(nx_calendar_parse("daily", &cal, &diag), NX_OK);
    NX_CHECK_INT(cal.kind, NX_CALENDAR_DAILY);
    next = nx_calendar_next(&cal, anchor);
    NX_CHECK(next > anchor);

    /* Public calendar structs can be corrupted by callers; impossible masks
     * must fail fast rather than scan the full supported year range. */
    cal.any_day = false;
    cal.last_day = false;
    cal.days = 0;
    NX_CHECK_INT(nx_calendar_next(&cal, anchor), (time_t)-1);

    NX_CHECK_INT(nx_calendar_parse("weekly", &cal, &diag), NX_OK);
    next = nx_calendar_next(&cal, anchor);
    {
        struct tm tm;
        localtime_r(&next, &tm);
        NX_CHECK_INT(tm.tm_wday, 1);
        NX_CHECK_INT(tm.tm_hour, 0);
    }

    NX_CHECK_INT(nx_calendar_parse("monthly", &cal, &diag), NX_OK);
    next = nx_calendar_next(&cal, anchor);
    {
        struct tm tm;
        localtime_r(&next, &tm);
        NX_CHECK_INT(tm.tm_mday, 1);
        NX_CHECK_INT(tm.tm_hour, 0);
    }

    NX_CHECK_INT(nx_calendar_parse("*-*-* 12:34:56", &cal, &diag), NX_OK);
    NX_CHECK_INT(cal.kind, NX_CALENDAR_TIME_OF_DAY);
    NX_CHECK_INT(cal.hour, 12);
    NX_CHECK_INT(cal.minute, 34);
    NX_CHECK_INT(cal.second, 56);
    next = nx_calendar_next(&cal, anchor);
    {
        struct tm tm;
        localtime_r(&next, &tm);
        NX_CHECK_INT(tm.tm_hour, 12);
        NX_CHECK_INT(tm.tm_min, 34);
        NX_CHECK_INT(tm.tm_sec, 56);
    }

    /* A date-only expression means midnight on that date; do not let the
     * daily shorthand overwrite the parsed year/month/day masks. */
    NX_CHECK_INT(nx_calendar_parse("2027-01-02", &cal, &diag), NX_OK);
    NX_CHECK(!cal.any_year);
    NX_CHECK_INT(cal.year, 2027);
    next = nx_calendar_next(&cal, anchor);
    {
        struct tm tm;
        localtime_r(&next, &tm);
        NX_CHECK_INT(tm.tm_year + 1900, 2027);
        NX_CHECK_INT(tm.tm_mon + 1, 1);
        NX_CHECK_INT(tm.tm_mday, 2);
        NX_CHECK_INT(tm.tm_hour, 0);
        NX_CHECK_INT(tm.tm_min, 0);
        NX_CHECK_INT(tm.tm_sec, 0);
    }

    NX_CHECK_INT(nx_calendar_parse("2027-01-02 03:04:05", &cal, &diag), NX_OK);
    NX_CHECK_INT(cal.kind, NX_CALENDAR_DATE_TIME);
    next = nx_calendar_next(&cal, anchor);
    {
        struct tm tm;
        localtime_r(&next, &tm);
        NX_CHECK_INT(tm.tm_year, 2027 - 1900);
        NX_CHECK_INT(tm.tm_mon, 0);
        NX_CHECK_INT(tm.tm_mday, 2);
    }
}

static void nx_test_calendar_ranges_and_utc(void)
{
    nx_calendar cal;
    nx_unit_diag diag;
    time_t anchor = 1700000000;
    time_t next;
    struct tm tm;

    NX_CHECK_INT(nx_calendar_parse("Mon..Fri *-*-* 09:00", &cal, &diag), NX_OK);
    NX_CHECK_INT(cal.weekdays, 0x3e);
    next = nx_calendar_next(&cal, anchor);
    localtime_r(&next, &tm);
    NX_CHECK(tm.tm_wday >= 1 && tm.tm_wday <= 5);
    NX_CHECK_INT(tm.tm_hour, 9);
    NX_CHECK_INT(tm.tm_min, 0);

    NX_CHECK_INT(nx_calendar_parse("*-*-* *:0/15:00", &cal, &diag), NX_OK);
    next = nx_calendar_next(&cal, anchor);
    localtime_r(&next, &tm);
    NX_CHECK_INT(tm.tm_min % 15, 0);
    NX_CHECK_INT(tm.tm_sec, 0);

    NX_CHECK_INT(nx_calendar_parse("2027-01-02 03:04:05 UTC", &cal, &diag), NX_OK);
    NX_CHECK(cal.utc);
    next = nx_calendar_next(&cal, anchor);
    gmtime_r(&next, &tm);
    NX_CHECK_INT(tm.tm_year, 2027 - 1900);
    NX_CHECK_INT(tm.tm_mon, 0);
    NX_CHECK_INT(tm.tm_mday, 2);
    NX_CHECK_INT(tm.tm_hour, 3);
    NX_CHECK_INT(tm.tm_min, 4);
    NX_CHECK_INT(tm.tm_sec, 5);
    NX_CHECK_INT(nx_calendar_parse("UTC 12:00:00", &cal, &diag), NX_OK);
    NX_CHECK_INT(nx_calendar_parse("Mon UTC 12:00:00", &cal, &diag), NX_OK);
    NX_CHECK_INT(nx_calendar_parse("12:00:00 UTC UTC", &cal, &diag), NX_ERR_PARSE);
    NX_CHECK_INT(nx_calendar_parse("Monday 12:00:00", &cal, &diag), NX_OK);
    NX_CHECK_INT(nx_calendar_parse("Monkey 12:00:00", &cal, &diag), NX_ERR_PARSE);
    NX_CHECK_INT(nx_calendar_parse("2024,,2026-*-* 00:00:00", &cal, &diag), NX_ERR_PARSE);
    NX_CHECK_INT(nx_calendar_parse("Mon,,Tue 12:00:00", &cal, &diag), NX_ERR_PARSE);

    NX_CHECK_INT(nx_calendar_parse("2023-02-30 00:00:00", &cal, &diag), NX_ERR_PARSE);
    NX_CHECK_INT(nx_calendar_parse("2023-02-29 00:00:00", &cal, &diag), NX_ERR_PARSE);
    NX_CHECK_INT(nx_calendar_parse("2024-02-29 00:00:00", &cal, &diag), NX_OK);
    NX_CHECK_INT(nx_calendar_parse("2023-02-last 00:00:00", &cal, &diag), NX_OK);
    next = nx_calendar_next(&cal, 1672531200);
    localtime_r(&next, &tm);
    NX_CHECK_INT(tm.tm_mday, 28);
}

static void nx_test_load_dir(void)
{
    char dir[256];
    nx_timers timers;
    nx_unit_diag diag;

    if (!nx_tmp_make(dir, sizeof(dir), "timerdir")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(dir, "a.timer", "[Timer]\nOnActiveSec=1s\n"));
    NX_CHECK(nx_tmp_write(dir, "b.timer", "[Timer]\nOnCalendar=daily\nUnit=svc\n"));
    NX_CHECK(nx_tmp_write(dir, "ignored.service", "[Service]\nExecStart=/bin/true\n"));
    nx_timers_init(&timers);
    NX_CHECK_INT(nx_timers_load_dir(&timers, dir, &diag), NX_OK);
    NX_CHECK_INT(timers.unit_count, 2);
    {
        size_t i;
        int a = 0;
        int b = 0;
        for (i = 0; i < timers.unit_count; i++) {
            if (strcmp(timers.units[i].name, "a") == 0) {
                a = 1;
            }
            if (strcmp(timers.units[i].name, "b") == 0) {
                b = 1;
            }
        }
        NX_CHECK(a && b);
    }
}

static void nx_test_calendar_year_sets_are_not_ranges(void)
{
    nx_calendar cal;
    nx_unit_diag diag;
    time_t anchor = (time_t)1735689600; /* 2025-01-01 00:00:00 UTC */
    time_t next;
    struct tm tm;

    setenv("TZ", "UTC0", 1);
    tzset();

    NX_CHECK_INT(nx_calendar_parse("2024,2026-*-* 00:00:00 UTC", &cal, &diag), NX_OK);
    next = nx_calendar_next(&cal, anchor);
    gmtime_r(&next, &tm);
    NX_CHECK_INT(tm.tm_year + 1900, 2026);
    NX_CHECK_INT(tm.tm_mon + 1, 1);
    NX_CHECK_INT(tm.tm_mday, 1);

    NX_CHECK_INT(nx_calendar_parse("2024/2-*-* 00:00:00 UTC", &cal, &diag), NX_OK);
    next = nx_calendar_next(&cal, anchor);
    gmtime_r(&next, &tm);
    NX_CHECK_INT(tm.tm_year + 1900, 2026);
    NX_CHECK_INT(tm.tm_mon + 1, 1);
    NX_CHECK_INT(tm.tm_mday, 1);

    NX_CHECK_INT(nx_calendar_parse("2024..2026-*-* 00:00:00 UTC", &cal, &diag), NX_OK);
    next = nx_calendar_next(&cal, anchor);
    gmtime_r(&next, &tm);
    NX_CHECK_INT(tm.tm_year + 1900, 2025);
    NX_CHECK_INT(tm.tm_mon + 1, 1);
    NX_CHECK_INT(tm.tm_mday, 2);
}

static void nx_test_calendar_midnight_anchor(void)
{
    nx_calendar cal;
    nx_unit_diag diag;
    struct tm anchor_tm;
    struct tm got;
    time_t anchor;
    time_t next;

    setenv("TZ", "UTC0", 1);
    tzset();
    memset(&anchor_tm, 0, sizeof(anchor_tm));
    anchor_tm.tm_year = 126;
    anchor_tm.tm_mon = 10;
    anchor_tm.tm_mday = 27;
    anchor_tm.tm_hour = 0;
    anchor_tm.tm_min = 45;
    anchor = mktime(&anchor_tm);
    NX_CHECK(anchor > 0);

    NX_CHECK_INT(nx_calendar_parse("*-*-* 00:30:00", &cal, &diag), NX_OK);
    next = nx_calendar_next(&cal, anchor);
    gmtime_r(&next, &got);
    NX_CHECK_INT(got.tm_mday, 28);
    NX_CHECK_INT(got.tm_hour, 0);
    NX_CHECK_INT(got.tm_min, 30);

    NX_CHECK_INT(nx_calendar_parse("daily", &cal, &diag), NX_OK);
    next = nx_calendar_next(&cal, anchor);
    gmtime_r(&next, &got);
    NX_CHECK_INT(got.tm_mday, 28);
    NX_CHECK_INT(got.tm_hour, 0);
    NX_CHECK_INT(got.tm_min, 0);

    NX_CHECK_INT(nx_calendar_parse("*-*-* 00:15:00", &cal, &diag), NX_OK);
    next = nx_calendar_next(&cal, anchor);
    gmtime_r(&next, &got);
    NX_CHECK_INT(got.tm_mday, 28);
    NX_CHECK_INT(got.tm_hour, 0);
    NX_CHECK_INT(got.tm_min, 15);

    NX_CHECK_INT(nx_calendar_parse("*-*-* 00:30:00 UTC", &cal, &diag), NX_OK);
    next = nx_calendar_next(&cal, anchor);
    gmtime_r(&next, &got);
    NX_CHECK_INT(got.tm_mday, 28);
    NX_CHECK_INT(got.tm_hour, 0);
    NX_CHECK_INT(got.tm_min, 30);
}


static uint64_t tz_identity(const char *localtime_path, const char *timezone_path)
{
    uint64_t id = 0;
    NX_CHECK(nx_timer_timezone_identity_at(localtime_path, timezone_path, &id));
    return id;
}

static void nx_test_timezone_dst_and_identity(void)
{
    char dir[256];
    char zone_a[320];
    char zone_b[320];
    char link_a[320];
    char tzfile[320];
    const char *old_tz = getenv("TZ");
    uint64_t id_regular;
    uint64_t id_link;

    if (!nx_tmp_make(dir, sizeof(dir), "timerdst")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(zone_a, sizeof(zone_a), "%s/zone-a", dir);
    (void)snprintf(zone_b, sizeof(zone_b), "%s/zone-b", dir);
    (void)snprintf(link_a, sizeof(link_a), "%s/link-a", dir);
    (void)snprintf(tzfile, sizeof(tzfile), "%s/timezone", dir);
    NX_CHECK(nx_tmp_write(dir, "zone-a", "TZif-a"));
    NX_CHECK(nx_tmp_write(dir, "timezone", "Test/Zone\n"));
    NX_CHECK(symlink(zone_a, link_a) == 0);
    id_regular = tz_identity(zone_a, tzfile);
    id_link = tz_identity(link_a, tzfile);
    NX_CHECK(id_regular != 0);
    {
        uint64_t id = 0;
        NX_CHECK(!nx_timer_timezone_identity_at(dir, tzfile, &id));
    }
    NX_CHECK(id_regular == tz_identity(zone_a, tzfile));
    NX_CHECK(id_regular != id_link);
    {
        char dangling[320];
        uint64_t a = 0;
        uint64_t b = 0;
        (void)snprintf(dangling, sizeof(dangling), "%s/dangling", dir);
        NX_CHECK(symlink(zone_b, dangling) == 0);
        NX_CHECK(nx_timer_timezone_identity_at(dangling, tzfile, &a));
        NX_CHECK(nx_timer_timezone_identity_at(dangling, tzfile, &b));
        NX_CHECK(a == b);
    }
    NX_CHECK(id_link == tz_identity(link_a, tzfile));
    NX_CHECK(nx_tmp_write(dir, "zone-a", "TZif-aaaaaaaaaaaa"));
    {
        struct stat st;
        struct timespec times[2];
        uint64_t before;

        NX_CHECK(stat(zone_a, &st) == 0);
        times[0] = st.st_atim;
        times[1] = st.st_mtim;
        before = tz_identity(link_a, tzfile);
        NX_CHECK(nx_tmp_write(dir, "zone-a", "TZif-bbbbbbbbbbbb"));
        NX_CHECK(utimensat(AT_FDCWD, zone_a, times, 0) == 0);
        NX_CHECK(before != tz_identity(link_a, tzfile));
    }

    NX_CHECK(setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1) == 0);
    tzset();
    NX_CHECK_INT(nx_timer_local_tz_offset(1782907200), -4 * 3600);
    NX_CHECK_INT(nx_timer_local_tz_offset(1767268800), -5 * 3600);
    if (old_tz != NULL) {
        (void)setenv("TZ", old_tz, 1);
    } else {
        (void)unsetenv("TZ");
    }
    tzset();
}

static void nx_test_random_delay_bounds(void)
{
    nx_timer_unit unit;
    nx_unit_diag diag;
    char text[160];

    (void)snprintf(text, sizeof(text), "[Timer]\nOnBootSec=1s\nRandomizedDelaySec=%lluus\n",
                   (unsigned long long)NX_TIMER_RANDOM_DELAY_MAX_US);
    NX_CHECK(parse_timer_text("delaymax", text, &unit, &diag));
    NX_CHECK_INT(unit.randomized_delay_us, NX_TIMER_RANDOM_DELAY_MAX_US);

    (void)snprintf(text, sizeof(text), "[Timer]\nOnBootSec=1s\nRandomizedDelaySec=%lluus\n",
                   (unsigned long long)(NX_TIMER_RANDOM_DELAY_MAX_US + 1ULL));
    NX_CHECK(!parse_timer_text("delayover", text, &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "10 year maximum") != NULL);

    NX_CHECK(!parse_timer_text("delaywrap", "[Timer]\nOnBootSec=1s\nRandomizedDelaySec=18446744073709551615us\n",
                               &unit, &diag));
}

static void nx_test_shared_syntax_and_link(void)
{
    nx_timer_unit unit;
    nx_unit_diag diag;

    NX_CHECK(parse_timer_text("bom",
                              "\xEF\xBB\xBF[Timer]\r\nOnBootSec=5\r\n"
                              "Unit=backup.service\r\n", &unit, &diag));
    NX_CHECK_STR(unit.service, "backup");

    NX_CHECK(!parse_timer_text("badkey", "[Timer]\nOnBootSec=5\nBad Key=1\n",
                               &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "invalid directive name") != NULL);
    NX_CHECK_INT(diag.line, 3);

    NX_CHECK(!parse_timer_text("socklink", "[Timer]\nOnBootSec=5\nUnit=mail.socket\n",
                               &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "must name a .service unit") != NULL);

    NX_CHECK(!parse_timer_text("outsection", "OnBootSec=5\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "outside a section") != NULL);
}

static void nx_test_calendar_32bit_horizon_is_not_wrapped(void)
{
    nx_calendar cal;
    nx_unit_diag diag;
    time_t after = (time_t)1699959600; /* 2023-11-14 11:00:00 UTC */
    time_t next;

    NX_CHECK_INT(nx_calendar_parse("2100-01-01 00:00:00 UTC", &cal, &diag), NX_OK);
    next = nx_calendar_next(&cal, after);
    if (sizeof(time_t) <= 4) {
        NX_CHECK_INT(next, (time_t)-1);
    } else {
        NX_CHECK(next != (time_t)-1);
        NX_CHECK(next > after);
    }
}

static void nx_test_calendar_y2k_and_year_horizon(void)
{
    nx_calendar cal;
    nx_unit_diag diag;
    time_t after = (time_t)946681200; /* 1999-12-31 23:00:00 UTC */
    time_t next;
    struct tm tm;

    NX_CHECK_INT(nx_calendar_parse("2000-02-29 00:00:00 UTC", &cal, &diag), NX_OK);
    next = nx_calendar_next(&cal, after);
    NX_CHECK_INT(next, (time_t)951782400); /* 2000-02-29 00:00:00 UTC */
    gmtime_r(&next, &tm);
    NX_CHECK_INT(tm.tm_year + 1900, 2000);
    NX_CHECK_INT(tm.tm_mon + 1, 2);
    NX_CHECK_INT(tm.tm_mday, 29);

    /* 2100 is not a leap year and 10000 is outside the supported calendar
     * horizon; both must be rejected rather than overflowed into a date. */
    NX_CHECK(nx_calendar_parse("2100-02-29 00:00:00 UTC", &cal, &diag) != NX_OK);
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "day") != NULL);
    NX_CHECK(nx_calendar_parse("10000-01-01 00:00:00 UTC", &cal, &diag) != NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_full_timer_unit);
    NX_RUN(nx_test_defaults);
    NX_RUN(nx_test_rejections);
    NX_RUN(nx_test_full_calendar_and_options);
    NX_RUN(nx_test_calendar_parser);
    NX_RUN(nx_test_calendar_ranges_and_utc);
    NX_RUN(nx_test_calendar_year_sets_are_not_ranges);
    NX_RUN(nx_test_load_dir);
    NX_RUN(nx_test_calendar_midnight_anchor);
    NX_RUN(nx_test_timezone_dst_and_identity);
    NX_RUN(nx_test_random_delay_bounds);
    NX_RUN(nx_test_shared_syntax_and_link);
    NX_RUN(nx_test_calendar_32bit_horizon_is_not_wrapped);
    NX_RUN(nx_test_calendar_y2k_and_year_horizon);
    NX_TEST_END();
}
