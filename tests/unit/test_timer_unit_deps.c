#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include "nexora/timer/timer.h"

#include <stdio.h>
#include <string.h>

static int parse_timer_text(const char *name, const char *text, nx_timer_unit *unit,
                            nx_unit_diag *diag)
{
    char dir[256];
    char file[96];
    char path[512];

    if (!nx_tmp_make(dir, sizeof(dir), "timerdeps")) {
        return 0;
    }
    (void)snprintf(file, sizeof(file), "%s.timer", name);
    if (!nx_tmp_write(dir, file, text)) {
        return 0;
    }
    (void)snprintf(path, sizeof(path), "%s/%s", dir, file);
    return nx_timer_unit_parse_file(path, unit, diag) == NX_OK;
}

static void nx_test_timer_unit_dependencies(void)
{
    nx_timer_unit unit;
    nx_unit_diag diag;
    static const char *text =
        "[Unit]\n"
        "Description=With deps\n"
        "Requires=db.service db.socket\n"
        "Wants=cache.timer\n"
        "After=db.socket\n"
        "Before=bundle.target\n"
        "Conflicts=other.service\n"
        "[Timer]\n"
        "OnActiveSec=1s\n"
        "Unit=job\n";

    NX_CHECK(parse_timer_text("withdeps", text, &unit, &diag));
    NX_CHECK_INT(unit.requires_count, 2);
    NX_CHECK_STR(unit.requires[0], "db");
    NX_CHECK_STR(unit.requires[1], "db.socket");
    NX_CHECK_INT(unit.wants_count, 1);
    NX_CHECK_STR(unit.wants[0], "cache.timer");
    NX_CHECK_INT(unit.after_count, 1);
    NX_CHECK_STR(unit.after[0], "db.socket");
    NX_CHECK_INT(unit.before_count, 1);
    NX_CHECK_STR(unit.before[0], "bundle.target");
    NX_CHECK_INT(unit.conflicts_count, 1);

    NX_CHECK(!parse_timer_text("dupdep",
                               "[Unit]\nRequires=db\nRequires=db.service\n"
                               "[Timer]\nOnActiveSec=1s\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "duplicate dependency") != NULL);
    NX_CHECK(!parse_timer_text("manydeps",
                               "[Unit]\nRequires=a b c d e f g h i\n"
                               "[Timer]\nOnActiveSec=1s\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "too many dependencies") != NULL);
    NX_CHECK(!parse_timer_text("badname",
                               "[Unit]\nRequires=/abs\n[Timer]\nOnActiveSec=1s\n",
                               &unit, &diag));
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_timer_unit_dependencies);
    NX_TEST_END();
}
