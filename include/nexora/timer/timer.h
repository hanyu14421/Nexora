/* Timer units: compute due times and submit starts, without owning processes.
 *
 * Supported runtime schedules: OnBootSec, OnStartupSec, OnActiveSec,
 * OnUnitActiveSec, OnUnitInactiveSec and a deliberately small OnCalendar
 * subset. Every due event goes through nx_manager_start(), so the Service
 * Manager remains the only lifecycle owner.
 */
#ifndef NEXORA_TIMER_TIMER_H
#define NEXORA_TIMER_TIMER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "nexora/common/error.h"
#include "nexora/config/unit.h"
#include "nexora/service/manager.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_TIMER_MAX 8
#define NX_TIMER_NAME_MAX 48
#define NX_TIMER_CAL_MAX 192
#define NX_TIMER_CALENDAR_MAX 8
#define NX_TIMER_TRIGGER_MAX 16
#define NX_TIMER_PATH_MAX 512
/* Upper bound for RandomizedDelaySec. Ten years is far beyond any useful
 * jitter but keeps delay+1 and due-time arithmetic away from uint64 wraparound. */
#define NX_TIMER_RANDOM_DELAY_MAX_US (3650ULL * 24ULL * 60ULL * 60ULL * 1000000ULL)

typedef enum {
    NX_CALENDAR_NONE = 0,
    NX_CALENDAR_MINUTELY,
    NX_CALENDAR_HOURLY,     /* top of every hour */
    NX_CALENDAR_DAILY,      /* midnight every day */
    NX_CALENDAR_WEEKLY,     /* Monday 00:00 */
    NX_CALENDAR_MONTHLY,    /* first day of every month 00:00 */
    NX_CALENDAR_QUARTERLY,
    NX_CALENDAR_SEMIANNUALLY,
    NX_CALENDAR_YEARLY,
    NX_CALENDAR_TIME_OF_DAY,/* HH:MM[:SS] or *-*-* HH:MM:SS, every day */
    NX_CALENDAR_DATE_TIME,  /* YYYY-MM-DD HH:MM:SS, one shot */
    NX_CALENDAR_CUSTOM      /* ranges, lists, steps, weekday sets */
} nx_calendar_kind;

/* systemd.time calendar expression expanded into sets. Scalars are kept for
 * simple exact expressions (and for the public parser tests); the sets are the
 * source of truth for nx_calendar_next(). */
typedef struct {
    nx_calendar_kind kind;
    int hour;
    int minute;
    int second;
    int year;
    int month;
    int day;
    bool utc;

    bool any_year;
    bool any_month;
    bool any_day;
    bool any_hour;
    bool any_minute;
    bool any_second;
    bool any_weekday;
    bool last_day;
    int year_start;
    int year_end;
    int year_step;
    uint64_t years[4]; /* bits for 1970..2200, offset 1970 */
    uint32_t months;   /* bit month, 1..12 */
    uint32_t days;     /* bit day, 1..31 */
    uint32_t hours;    /* bit hour */
    uint64_t minutes;  /* bit minute */
    uint64_t seconds;  /* bit second */
    uint8_t weekdays;  /* bit 0 = Sunday */
} nx_calendar;

typedef enum {
    NX_TIMER_TRIGGER_BOOT = 0,
    NX_TIMER_TRIGGER_STARTUP,
    NX_TIMER_TRIGGER_ACTIVE,
    NX_TIMER_TRIGGER_UNIT_ACTIVE,
    NX_TIMER_TRIGGER_UNIT_INACTIVE,
    NX_TIMER_TRIGGER_CALENDAR,
    NX_TIMER_TRIGGER_CLOCK_CHANGE,
    NX_TIMER_TRIGGER_TIMEZONE_CHANGE
} nx_timer_trigger_kind;

typedef struct {
    nx_timer_trigger_kind kind;
    uint64_t offset_us; /* relative triggers */
    nx_calendar calendar; /* CALENDAR */
} nx_timer_trigger;

#define NX_TIMER_DEPS_MAX 8

typedef struct {
    char name[NX_TIMER_NAME_MAX];
    char description[128];
    char service[NX_TIMER_NAME_MAX];
    char requires[NX_TIMER_DEPS_MAX][NX_TIMER_NAME_MAX];
    char wants[NX_TIMER_DEPS_MAX][NX_TIMER_NAME_MAX];
    char after[NX_TIMER_DEPS_MAX][NX_TIMER_NAME_MAX];
    char before[NX_TIMER_DEPS_MAX][NX_TIMER_NAME_MAX];
    char conflicts[NX_TIMER_DEPS_MAX][NX_TIMER_NAME_MAX];
    size_t requires_count;
    size_t wants_count;
    size_t after_count;
    size_t before_count;
    size_t conflicts_count;
    char calendar_text[NX_TIMER_CAL_MAX];

    bool has_boot;
    bool has_startup;
    bool has_active;
    bool has_unit_active;
    bool has_unit_inactive;
    uint64_t boot_us;
    uint64_t startup_us;
    uint64_t active_us;
    uint64_t unit_active_us;
    uint64_t unit_inactive_us;

    bool calendar_set;
    nx_calendar calendar; /* first calendar, kept for compatibility */
    size_t calendar_count;
    nx_calendar calendars[NX_TIMER_CALENDAR_MAX];
    size_t trigger_count;
    nx_timer_trigger triggers[NX_TIMER_TRIGGER_MAX];
    bool persistent;
    uint64_t accuracy_us;
    uint64_t randomized_delay_us;
    bool fixed_random_delay;
    bool remain_after_elapse;
    bool on_clock_change;
    bool on_timezone_change;
} nx_timer_unit;

typedef struct {
    bool scheduled;
    uint64_t due;       /* monotonic microseconds */
    bool calendar;
    time_t calendar_wall;
    /* T1 slot identity: the transition (or occurrence cycle) that armed
     * this slot, and the last source sequence consumed from it. Replayed
     * transitions at or below this watermark must not re-arm the slot. */
    uint64_t source_seq;
    uint64_t consumed_source_seq;
} nx_timer_trigger_runtime;

typedef struct {
    nx_timer_trigger_runtime triggers[NX_TIMER_TRIGGER_MAX];
    uint64_t random_offset_us; /* FixedRandomDelay=yes */
    time_t last_wall;
    uint64_t last_mono;
    /* Boot-time baseline includes suspend, unlike CLOCK_MONOTONIC. It lets a
     * normal resume be distinguished from a real wall-clock jump. */
    uint64_t last_boot;
    long last_tz_offset;
    uint64_t last_tz_identity;
    bool last_tz_identity_valid;
    bool have_clock_baseline;
    bool elapsed;

    bool have_service_state;
    /* The manager can be reinitialized in-place. The incarnation prevents
     * a cursor from an old manager lifetime being applied to a fresh log. */
    uint64_t service_incarnation;
    /* Cursor and per-kind sequence watermarks preserve ordering even when
     * several transitions share the same millisecond timestamp. */
    uint64_t transition_cursor;
    uint64_t observed_active_ms;
    uint64_t observed_inactive_ms;
    uint64_t observed_active_seq;
    uint64_t observed_inactive_seq;
    bool active_observed;
    bool have_last_trigger;
    time_t last_trigger_wall;
    /* A unit whose durable cursor is unusable is isolated, not fatal to the
     * whole Timer collection. Re-reading on stop/start re-evaluates it. */
    bool disabled;

    /* Two-phase persistent commit: a calendar trigger is only written to the
     * stamp file once the Manager accepted the start request. Until then the
     * occurrence is kept as pending so a failed start is retried instead of
     * being silently consumed. */
    bool commit_pending;
    bool persistence_degraded; /* last stamp write failed; on-disk cursor is stale */
    uint64_t commit_retry_ms;  /* monotonic deadline for the next retry */
    time_t commit_wall;        /* wall time to persist once the start is accepted */
    /* A pending persistent occurrence has its own request identity. Other
     * triggers may fire while it waits; they must not overwrite this token. */
    nx_start_request_token commit_token;
    bool commit_token_valid;

    /* T3/T4 Manager association. Each running Timer generation owns one
     * producer. An occurrence keeps its request token across retries; only
     * Manager acceptance (CREATED/ATTACHED) may advance the Persistent stamp. */
    nx_timer_producer_ref producer;
    bool producer_registered;
    nx_start_request_token occurrence_token;
    bool occurrence_token_valid;
    bool commit_accepted;      /* stamp-only retry after Manager acceptance */
    uint64_t accepted_high_water;
    uint64_t pending_high_water;
    /* T5 Service-level STARTING diagnostic. Bound to one Manager/service
     * STARTING round; invalid or future baselines never start the clock. */
    uint64_t startup_stall_baseline_ms;
    uint64_t startup_stall_incarnation;
    bool startup_stall_baseline_valid;
    bool startup_stall_reported;
} nx_timer_runtime;

#define NX_TIMER_STARTUP_STALL_MS 30000ULL

typedef struct {
    nx_timer_unit units[NX_TIMER_MAX];
    nx_timer_runtime runtimes[NX_TIMER_MAX];
    size_t unit_count;

    bool started;
    bool state_dir_set;
    char state_dir[NX_TIMER_PATH_MAX];
    char last_error[256];
} nx_timers;

typedef struct {
    char service[NX_TIMER_NAME_MAX];
    bool due;
    nx_error error;
} nx_timer_event;

/* Call nx_timers_init() before loading or starting. nx_timers_load_dir()
 * rejects a set whose timers are already started with NX_ERR_CONFLICT. */
void nx_timers_init(nx_timers *timers);
nx_error nx_timers_load_dir(nx_timers *timers, const char *dir, nx_unit_diag *diag);
nx_error nx_timer_unit_parse_file(const char *path, nx_timer_unit *unit, nx_unit_diag *diag);
void nx_timers_set_state_dir(nx_timers *timers, const char *dir);
const char *nx_timers_error(const nx_timers *timers);

/* Starts schedules relative to manager startup; validates Persistent state
 * storage; applies manager's current service states as the initial snapshot. */
nx_error nx_timers_start(nx_timers *timers, nx_manager *mgr);

/* Observe service state transitions, fire at most one due timer per call,
 * then submit nx_manager_start(). A timeout with no due timer returns OK and
 * event->due=false. */
nx_error nx_timers_poll(nx_timers *timers, nx_manager *mgr, unsigned timeout_ms,
                        nx_timer_event *event);
/* Runtime variant: submits starts asynchronously and never waits for jobs. */
nx_error nx_timers_poll_async(nx_timers *timers, nx_manager *mgr, unsigned timeout_ms,
                              nx_timer_event *event);

/* Drop calculated schedules and mark timers stopped. Parsed units and the
 * state directory are retained so a later nx_timers_start() can retry. */
nx_error nx_timers_stop(nx_timers *timers);
/* Close every producer generation through the Manager, then clear runtime.
 * On close failure the Timer runtime is retained so the caller can retry. */
nx_error nx_timers_stop_with_manager(nx_timers *timers, nx_manager *mgr);

/* Milliseconds until the next due timer, capped by cap_ms. 0 means due now. */
unsigned nx_timers_next_delay_ms(const nx_timers *timers, unsigned cap_ms);

/* OnCalendar parser and next-occurrence calculation, exposed for unit tests. */
nx_error nx_calendar_parse(const char *text, nx_calendar *calendar, nx_unit_diag *diag);
time_t nx_calendar_next(const nx_calendar *calendar, time_t after);
const char *nx_calendar_kind_name(nx_calendar_kind kind);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_TIMER_TIMER_H */
