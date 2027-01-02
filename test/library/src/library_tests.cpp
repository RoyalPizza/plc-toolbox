// Tests for the library. Plain functions that report each failure; exit code 1 if any failed.
//
//     library-tests.exe offline     everything that needs no PLC
//     library-tests.exe healthy     the Allen-Bradley driver, against library-sim.exe
//     library-tests.exe faults      the same, with processors that misbehave
//     library-tests.exe live        live tags (live.hpp), against the same virtual PLCs
//     library-tests.exe answers     answers that are wrong, late or missing, from PLCs of its own
//
// tools/run_tests.py runs them side by side; each has its own project file.

#include "abcip.hpp"
#include "engine.hpp"
#include "live.hpp"
#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "project.hpp"
#include "protocol.hpp"
#include "vplc.hpp"

#include "sqlite3.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

constexpr int64_t BASE_MS = 1700000000000;
constexpr int MANY_ROWS = 200000;
constexpr int SMOOTH_TICK_MS = 60; // a frame or three; longer is a visible stutter

// The same tag as LONG_TAG in sim/library_sim.cpp.
constexpr const char* LONG_TAG =
    "Program:Structure_Member_With_A_Long_Name_000000.Structure_Member_With_A_Long_Name_000001."
    "Structure_Member_With_A_Long_Name_000002.Structure_Member_With_A_Long_Name_000003."
    "Structure_Member_With_A_Long_Name_000004";

static int failures = 0;
static int checks = 0;
static Project project;
static char project_path[MAX_PATH_CHARS];
static double times[MAX_PLOT_POINTS];
static double values[MAX_PLOT_POINTS];
static Value live[MAX_TAGS];
static unsigned char have[MAX_TAGS];
static Live tags;
static int event_counts[LIVE_WRITE_FAILED + 1];
static char failed_text[MAX_EVENT];
static int longest_live_ms;
static int unconfirmed; // failed writes that say they may have landed
static char names[1024][MAX_NAME];
static unsigned char types[1024];

static void check(bool ok, const char* what)
{
    checks++;
    if (!ok)
    {
        failures++;
        log_error("FAILED: %s (last error: %s)", what, plc_last_error());
    }
}

static void test_values()
{
    Value v;
    check(plc_value_parse(TAG_DINT, "-2147483648", &v) == 0 && v.i == INT32_MIN, "smallest dint");
    check(plc_value_parse(TAG_DINT, "99999999999", &v) < 0, "a dint too big is refused");
    check(plc_value_parse(TAG_INT, "32768", &v) < 0, "an int too big is refused");
    check(plc_value_parse(TAG_REAL, "nan", &v) < 0, "nan is refused");
    check(plc_value_parse(TAG_REAL, "1e300", &v) < 0, "a real too big is refused");
    check(plc_value_parse(TAG_REAL, "2.5", &v) == 0 && v.f == 2.5f, "a real");
    check(plc_value_parse(TAG_BOOL, "On", &v) == 0 && v.i == 1, "a bool");
    check(plc_value_parse(TAG_BOOL, "2", &v) < 0, "2 is not a bool");
}

static void test_addresses()
{
    char ip[64];
    unsigned char route[32];
    check(abcip_parse_address("10.1.1.5", ip, 64, route, 32) == 2 && route[0] == 1 &&
              route[1] == 0 && strcmp(ip, "10.1.1.5") == 0,
          "a bare ip is slot 0");
    check(abcip_parse_address("10.1.1.5/1/3", ip, 64, route, 32) == 2 && route[1] == 3, "slot 3");
    check(abcip_parse_address("10.1.1.5/1/3/2/10.2.2.2", ip, 64, route, 32) == 12, "two hops");
    check(abcip_parse_address("10.1.1.5/1", ip, 64, route, 32) < 0, "half a route is refused");
    check(abcip_parse_address("", ip, 64, route, 32) < 0, "an empty address is refused");

    unsigned char path[256];
    const unsigned char expected[] = { 0x91, 5, 'S', 'p', 'e', 'e', 'd', 0, 0x28, 3 };
    check(abcip_build_tag_path("Speed[3]", path, 256) == 10 && memcmp(path, expected, 10) == 0,
          "an array element's path");
    check(abcip_build_tag_path("Program:Main.Run", path, 256) == 20, "a program tag's path");
    unsigned char studio[256];
    int length = abcip_build_tag_path("Program:Main.Line[2].Run", path, 256);
    check(length > 0 && abcip_build_tag_path("\\Main.Line[2].Run", studio, 256) == length &&
              memcmp(path, studio, (size_t)length) == 0,
          "Studio's spelling of a program tag is the same path");
    check(abcip_build_tag_path("\\Main", path, 256) < 0, "a program alone is refused");
    check(abcip_build_tag_path("\\.Run", path, 256) < 0, "an empty program name is refused");
    check(abcip_build_tag_path("A[300]", path, 256) == 8, "a wide index");
    check(abcip_build_tag_path("A..B", path, 256) < 0, "an empty component is refused");
    check(abcip_build_tag_path("A[", path, 256) < 0, "an open bracket is refused");

    Value v;
    const unsigned char minus_two[] = { 0xFE, 0xFF };
    check(abcip_decode_value(0xC3, minus_two, 2, TAG_DINT, &v) == 0 && v.i == -2, "INT into dint");
    check(abcip_decode_value(0xCA, minus_two, 2, TAG_REAL, &v) < 0 && !v.good, "a short read");
    check(abcip_decode_value(0x07C1, minus_two, 1, TAG_BOOL, &v) == 0 && v.i == 1,
          "a BOOL that says it is bit 7 of its byte");
    check(abcip_decode_value(0xC4, minus_two, 2, TAG_REAL, &v) < 0, "a type mismatch");
}

// One simulated PLC, one group, one tag, one chart.
static bool make_project(int protocol, const char* address, int period_ms, const char* tag,
                         int type)
{
    project_close(&project);
    return project_create(&project, project_path) == 0 &&
           project_add_plc(&project, "P", protocol, address) == 0 &&
           project_add_group(&project, 0, "G", period_ms) == 0 &&
           project_add_tag(&project, 0, tag, type) == 0;
}

static Value dint(int32_t number)
{
    Value v = {};
    v.type = TAG_DINT;
    v.good = 1;
    v.i = number;
    return v;
}

static void test_project()
{
    check(make_project(PROTO_SIM, "", 5, "T", TAG_DINT), "make a project");
    check(project.groups[0].period_ms == MIN_PERIOD_MS, "the poll rate is clamped");
    check(project_add_plc(&project, "P", PROTO_SIM, "") < 0 && project.plc_count == 1,
          "a repeated name is refused and changes nothing");
    check(project_add_chart(&project, "C", 60000, 100) == 0, "add a chart");
    check(project_add_chart_tag(&project, 0, 0, 0x112233) == 0, "add a series");
    project_insert_value(&project, 0, BASE_MS, dint(5));
    project_close(&project);

    check(project_open(&project, project_path) == 0, "open it again");
    check(project.value_rows == 1 && project.recorded_to_ms == BASE_MS, "totals after opening");
    check(project.chart_tag_count == 1 && project.chart_tags[0].color == 0x112233, "the series");
    check(project_delete_tag(&project, 0) == 0 && project.value_rows == 0 &&
              project.chart_tag_count == 0,
          "deleting a tag takes its history and series");
    project_close(&project);

    check(project_open(&project, "obj\\no-such-file.plcproj") < 0, "a missing file");
    check(project_open(&project, "build.bat") < 0, "a file that is not a project");
}

static void test_series()
{
    check(make_project(PROTO_SIM, "", 100, "T", TAG_DINT), "make a project");
    project_insert_value(&project, 0, BASE_MS, dint(1));
    project_insert_value(&project, 0, BASE_MS + 5000, dint(2));
    Value bad = {};
    bad.type = TAG_DINT;
    project_insert_value(&project, 0, BASE_MS + 8000, bad);

    int count = project_series(&project, 0, BASE_MS - 1000, BASE_MS + 10000, 1000, times, values,
                               MAX_PLOT_POINTS);
    check(count == 12, "one point a second");
    check(isnan(values[0]), "nothing before the first row");
    check(values[1] == 1.0 && values[5] == 1.0 && values[6] == 2.0, "values are held");
    check(isnan(values[count - 1]), "a bad value is a gap");
    check(times[count - 1] == (BASE_MS + 10000) / 1000.0, "the line reaches the window's end");

    // An hour at 100 ms is far more points than fit. The newest data must survive.
    count = project_series(&project, 0, BASE_MS - 3600000, BASE_MS + 6000, 100, times, values,
                           MAX_PLOT_POINTS);
    check(count > MAX_PLOT_POINTS / 2 && count <= MAX_PLOT_POINTS, "a long window fits");
    check(values[count - 1] == 2.0, "a long window keeps its newest data");
}

static void test_curve()
{
    check(make_project(PROTO_SIM, "", 100, "T", TAG_DINT), "make a project");
    project_insert_value(&project, 0, BASE_MS, dint(1));
    project_insert_value(&project, 0, BASE_MS + 100, dint(2));
    project_insert_value(&project, 0, BASE_MS + 1000, dint(5));
    Value bad = {};
    bad.type = TAG_DINT;
    project_insert_value(&project, 0, BASE_MS + 2000, bad);
    project_insert_value(&project, 0, BASE_MS + 3000, dint(7));

    // 1, 2, held 2, 5, held 5, gap, 7, held 7
    const double at[] = { 0, 100, 900, 1000, 2000, 2000, 3000, 4000 };
    const double expected[] = { 1, 2, 2, 5, 5, NAN, 7, 7 };
    int count =
        project_curve(&project, 0, BASE_MS - 500, BASE_MS + 4000, times, values, MAX_PLOT_POINTS);
    check(count == 8, "a point per row, and one where each hold ended");
    for (int i = 0; i < count && i < 8; i++)
    {
        check(fabs(times[i] * 1000.0 - (double)BASE_MS - at[i]) < 1.0, "a curve point's time");
        check(isnan(expected[i]) ? isnan(values[i]) : values[i] == expected[i],
              "a curve point's value");
    }

    Value v = {};
    check(project_value_at(&project, 0, BASE_MS - 1, &v) == 0, "no value before the first row");
    check(project_value_at(&project, 0, BASE_MS + 999, &v) == 1 && v.good && v.i == 2,
          "the value in force between rows");
    check(project_value_at(&project, 0, BASE_MS + 2500, &v) == 1 && !v.good, "a bad stretch");

    count =
        project_curve(&project, 0, BASE_MS + 500, BASE_MS + 800, times, values, MAX_PLOT_POINTS);
    check(count == 2 && values[0] == 2.0 && values[1] == 2.0, "a window inside a hold");
    count = project_curve(&project, 0, BASE_MS - 500, BASE_MS + 4000, times, values, 6);
    check(count == 0, "no room for a curve");
}

// Many times more rows than points: a week of a short pulse every ten seconds.
static void test_thinned_curve()
{
    const int pulses = 60000;
    const int apart_ms = 10000;
    check(make_project(PROTO_SIM, "", 20, "T", TAG_BOOL), "make a project");
    project_begin(&project);
    for (int i = 0; i < pulses; i++)
    {
        Value v = dint(1);
        v.type = TAG_BOOL;
        project_insert_value(&project, 0, BASE_MS + (int64_t)i * apart_ms, v);
        v.i = 0;
        project_insert_value(&project, 0, BASE_MS + (int64_t)i * apart_ms + 20, v);
    }
    project_commit(&project);

    int64_t end_ms = BASE_MS + (int64_t)pulses * apart_ms;
    int64_t start = plc_monotonic_ms();
    int count = 0;
    for (int i = 0; i < 10; i++)
    {
        count = project_curve(&project, 0, BASE_MS, end_ms, times, values, MAX_PLOT_POINTS);
    }
    int64_t took = plc_monotonic_ms() - start;
    check(count > 1000 && count <= MAX_PLOT_POINTS, "a long recording fits the curve");
    check(took < 1000, "and is quick to read");
    log_output("  10 curves over %d rows: %d ms", 2 * pulses, (int)took);

    int in_order = 1;
    int ones = 0;
    int widest_ms = 0;
    double last_one = (double)BASE_MS / 1000.0;
    for (int i = 0; i < count; i++)
    {
        in_order = in_order && (i == 0 || times[i] >= times[i - 1]);
        if (values[i] == 1.0)
        {
            int since_ms = (int)((times[i] - last_one) * 1000.0);
            widest_ms = since_ms > widest_ms ? since_ms : widest_ms;
            last_one = times[i];
            ones++;
        }
    }
    check(in_order, "its points are in time order");
    check(ones > 500 && widest_ms < 3 * 600000, "pulses shorter than a pixel still show");
    check(times[count - 1] * 1000.0 >= (double)(end_ms - 2 * apart_ms), "it reaches the end");
    count = project_curve(&project, 0, BASE_MS, end_ms, times, values, 40);
    check(count > 0 && count <= 40, "it keeps to a small limit");
}

// A real that is not a number, or infinite, is a gap; it is kept as what it was.
static void test_not_a_number()
{
    check(make_project(PROTO_SIM, "", 100, "T", TAG_REAL), "make a project");
    Value v = {};
    v.type = TAG_REAL;
    v.good = 1;
    v.f = NAN;
    check(!plc_value_changed(v, v), "the same NaN twice is no change");
    project_insert_value(&project, 0, BASE_MS, v);
    v.f = INFINITY;
    project_insert_value(&project, 0, BASE_MS + 100, v);
    v.f = 5.0f;
    project_insert_value(&project, 0, BASE_MS + 200, v);
    int count = project_curve(&project, 0, BASE_MS - 10, BASE_MS + 210, times, values, 100);
    check(count == 3 && isnan(values[0]) && isnan(values[1]) && values[2] == 5.0,
          "neither is drawn");
    check(project_value_at(&project, 0, BASE_MS, &v) == 1 && isnan(v.f), "it reads back as NaN");
    check(project_value_at(&project, 0, BASE_MS + 100, &v) == 1 && isinf(v.f), "and infinity");
}

static void test_long_history()
{
    check(make_project(PROTO_SIM, "", 100, "T", TAG_DINT), "make a project");
    project_begin(&project);
    for (int i = 0; i < MANY_ROWS; i++)
    {
        project_insert_value(&project, 0, BASE_MS + i * 100, dint(i));
    }
    check(project_commit(&project) == 0 && project.value_rows == MANY_ROWS, "many rows");

    int64_t start = plc_monotonic_ms();
    for (int i = 0; i < 1000; i++)
    {
        project_last_values(&project, live, have, MAX_TAGS);
    }
    int64_t took = plc_monotonic_ms() - start;
    check(have[0] && live[0].i == MANY_ROWS - 1, "the newest value");
    check(took < 1000, "live values stay fast with a long history");
    log_output("  1000 live-value reads over %d rows: %d ms", MANY_ROWS, (int)took);
}

static void run_engine(int ms)
{
    int64_t end = plc_monotonic_ms() + ms;
    while (plc_monotonic_ms() < end)
    {
        engine_tick(&project);
    }
}

// Editing keeps the history and the charts.
static void test_update()
{
    check(make_project(PROTO_SIM, "", 20, "Old", TAG_DINT), "make a project");
    check(project_add_tag(&project, 0, "Zebra", TAG_DINT) == 1, "a second tag");
    check(project_add_chart(&project, "C", 60000, 100) == 0 &&
              project_add_chart_tag(&project, 0, 0, 0x112233) == 0,
          "put it on a chart");
    project_insert_value(&project, 0, BASE_MS, dint(5));

    check(project_update_tag(&project, 0, "New", TAG_REAL) == 0, "rename it and change its type");
    Value v = {};
    check(strcmp(project.tags[0].name, "New") == 0 && project.tags[0].type == TAG_REAL, "it took");
    check(project_value_at(&project, 0, BASE_MS, &v) == 1 && v.good && v.f == 5.0f,
          "the old value reads as the new type");
    check(project.chart_tag_count == 1 && project.chart_tags[0].tag_index == 0, "still charted");
    check(project_update_tag(&project, 0, "Zebra", TAG_REAL) < 0 &&
              strcmp(project.tags[0].name, "New") == 0,
          "a name already in the group is refused and changes nothing");
    check(strstr(plc_last_error(), "already used") != nullptr, "and says why");
    check(project_update_tag(&project, 0, "", TAG_REAL) < 0, "an empty name is refused");

    check(project_update_group(&project, 0, "Fast", 1) == 0 &&
              project.groups[0].period_ms == MIN_PERIOD_MS && project.groups[0].tag_count == 2,
          "a group's rate is clamped and it keeps its tags");
    check(project_update_plc(&project, 0, "Press", PROTO_ABCIP, "10.1.1.5/1/3") == 0 &&
              project.plcs[0].protocol == PROTO_ABCIP &&
              strcmp(project.plcs[0].address, "10.1.1.5/1/3") == 0 && project.group_count == 1,
          "a PLC's address changes and it keeps its groups");
}

static void test_name_limit()
{
    char name[MAX_NAME + 1];
    memset(name, 'a', sizeof(name));
    name[MAX_NAME] = 0;
    check(make_project(PROTO_SIM, "", 20, "T", TAG_DINT), "make a project");
    check(project_add_tag(&project, 0, name, TAG_DINT) < 0, "a name too long is refused, not cut");
    name[MAX_NAME - 1] = 0;
    check(project_add_tag(&project, 0, name, TAG_DINT) == 1, "the longest name fits");
    check(strcmp(project.tags[1].name, name) == 0, "the longest name is kept whole");
}

static void test_engine()
{
    check(make_project(PROTO_SIM, "", 20, "T", TAG_DINT), "make a project");
    check(engine_start(&project) == 0, "start");
    check(project_add_plc(&project, "Q", PROTO_SIM, "") < 0, "configuration is frozen");
    run_engine(1000);
    check(project.value_rows >= 5 && project.value_rows <= 51, "changes are logged");
    check(engine_write_tag(&project, 0, dint(7)) == 0, "queue a write");
    run_engine(100);
    check(project.writes_done == 1 && project.writes_failed == 0, "the write is done");

    // Another program locks the file: recording must say so, then carry on by itself.
    sqlite3* locker = nullptr;
    sqlite3_open(project_path, &locker);
    sqlite3_exec(locker, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    run_engine(1500);
    check(project.event_failed && strstr(project.event_text, "not recording") != nullptr,
          "a locked file is reported");
    sqlite3_exec(locker, "COMMIT", nullptr, nullptr, nullptr);
    sqlite3_close(locker);
    int rows = project.value_rows;
    run_engine(1000);
    check(project.value_rows > rows, "recording carries on after the lock");
    engine_stop(&project);

    sqlite3_stmt* statement = nullptr;
    sqlite3_prepare_v2(project.db, "SELECT COUNT(*) FROM tag_values", -1, &statement, nullptr);
    sqlite3_step(statement);
    check(sqlite3_column_int(statement, 0) == project.value_rows, "the row count is the truth");
    sqlite3_finalize(statement);
}

// Time nobody recorded must be a gap on the chart, not a flat line.
static void test_gap()
{
    check(make_project(PROTO_SIM, "", 20, "T", TAG_DINT), "make a project");
    check(engine_start(&project) == 0, "start");
    run_engine(300);
    engine_stop(&project);
    int64_t stopped_ms = project.recorded_to_ms;
    check(project_last_values(&project, live, have, MAX_TAGS) == 1 && live[0].good,
          "the last value stays good after stopping");
    net_sleep(600);
    check(engine_start(&project) == 0, "start again");
    run_engine(300);
    engine_stop(&project);

    int count = project_series(&project, 0, stopped_ms - 100, stopped_ms + 1000, 100, times,
                               values, MAX_PLOT_POINTS);
    check(count >= 8, "a series across the gap");
    for (int i = 0; i < count; i++)
    {
        int64_t since_stop = (int64_t)(times[i] * 1000.0) - stopped_ms;
        if (since_stop < 0)
        {
            check(!isnan(values[i]), "good up to the stop");
        }
        else if (since_stop > 10 && since_stop < 600)
        {
            check(isnan(values[i]), "nothing while stopped");
        }
    }
    check(!isnan(values[count - 1]), "good again after the restart");
}

// What a sleeping computer looks like to the engine: a minute between two ticks.
static void test_lost_time()
{
    check(make_project(PROTO_SIM, "", 20, "T", TAG_DINT), "make a project");
    check(engine_start(&project) == 0, "start");
    run_engine(200);
    project.recorded_to_ms -= 60000;
    int events = project.event_count;
    int64_t slept_ms = project.recorded_to_ms;
    run_engine(200);
    check(project.event_count > events, "lost time is reported");
    Value v = {};
    check(project_value_at(&project, 0, slept_ms + 30000, &v) == 1 && !v.good,
          "and nothing is claimed for it");
    check(project_value_at(&project, 0, plc_wall_ms(), &v) == 1 && v.good, "it carries on after");
    engine_stop(&project);
}

// Longest single tick, which is how long a window drawn from the same loop would freeze.
static int longest_tick(int ms)
{
    int longest = 0;
    int64_t end = plc_monotonic_ms() + ms;
    while (plc_monotonic_ms() < end)
    {
        int64_t start = plc_monotonic_ms();
        engine_tick(&project);
        int took = (int)(plc_monotonic_ms() - start);
        longest = took > longest ? took : longest;
    }
    return longest;
}

static void test_fake_healthy(const char* address)
{
    log_output("fake PLC at %s", address);
    check(make_project(PROTO_ABCIP, address, 50, "Counter", TAG_DINT), "make a project");
    check(project_add_tag(&project, 0, "Temperature", TAG_REAL) == 1, "add a real");
    check(project_add_tag(&project, 0, "Locked", TAG_DINT) == 2, "add a locked tag");
    check(project_add_tag(&project, 0, "Missing", TAG_DINT) == 3, "add a tag that is not there");

    // Nearly the longest name there can be. A small connection cannot carry it, and it must
    // not cost the tags after it their values.
    char longest[MAX_NAME] = "";
    for (int i = 0; i < 12; i++)
    {
        strcat(longest, i ? ".Structure_Member_With_A_Long_Name_00000" : "Structure_Member");
    }
    check(project_add_tag(&project, 0, longest, TAG_DINT) == 4, "add a very long name");
    check(project_add_tag(&project, 0, LONG_TAG, TAG_DINT) == 5, "add a long name");
    check(strcmp(project.tags[5].name, LONG_TAG) == 0, "a long name is kept whole");

    int count = plc_browse(&project, 0, names, types, 1024);
    check(count == 605, "browse finds every tag, across full-size replies");
    check(strcmp(names[0], "Counter") == 0 && types[1] == TAG_REAL, "browse names and types");
    check(plc_health_check(&project) == 2, "health finds the two missing tags and only those");

    check(engine_start(&project) == 0, "start");
    run_engine(1500);
    check(engine_connected_count(&project) == 1, "connected");
    check(project.tags[0].last.good && project.tags[1].last.good, "values are good");
    check(project.value_rows > 20, "changes are logged");
    check(!project.tags[3].last.good, "the missing tag is bad");
    check(project.tags[5].last.good && project.tags[5].last.i == 1234, "a long name is read");

    engine_write_tag(&project, 0, dint(1234));
    run_engine(300);
    check(project.writes_done == 1 && project.tags[0].last.i == 1234, "a write arrives");
    engine_write_tag(&project, 2, dint(1));
    run_engine(300);
    check(project.writes_failed == 1 && strstr(project.event_text, "privilege") != nullptr,
          "a refused write says why");
    check(engine_connected_count(&project) == 1, "a refused write keeps the connection");
    engine_stop(&project);
}

static void test_fake_faults()
{
    log_output("fake PLCs that misbehave");
    check(make_project(PROTO_SIM, "", 20, "T", TAG_DINT), "make a project");
    project_add_plc(&project, "Silent", PROTO_ABCIP, "127.0.0.22");
    project_add_plc(&project, "Absent", PROTO_ABCIP, "192.0.2.1"); // reserved: never answers
    int quiet = project_add_plc(&project, "Quiet", PROTO_ABCIP, "127.0.0.24");
    int group = project_add_group(&project, quiet, "G", 50);
    int tag = project_add_tag(&project, group, "Counter", TAG_DINT);
    check(tag > 0, "add the quiet PLC");

    check(engine_start(&project) == 0, "start");
    int longest = longest_tick(12000);
    log_output("  longest tick with three bad PLCs: %d ms", longest);
    check(longest < SMOOTH_TICK_MS, "bad PLCs do not hold up the loop");
    check(project.plcs[1].health == HEALTH_BAD && project.plcs[2].health == HEALTH_BAD,
          "the bad PLCs are marked bad");

    // It went silent after 20 requests and still holds the abandoned connection, so having
    // good data again proves the reconnect used new serials.
    int64_t stamps[MAX_PLOT_POINTS / 4];
    static Value history[MAX_PLOT_POINTS / 4];
    int count =
        project_history(&project, tag, 0, plc_wall_ms(), stamps, history, MAX_PLOT_POINTS / 4);
    bool lost = false;
    bool back = false;
    for (int i = 0; i < count; i++)
    {
        back = back || (lost && history[i].good);
        lost = lost || !history[i].good;
    }
    check(lost, "a lost PLC logs a bad value");
    check(back, "and it reconnects by itself");

    int64_t start = plc_monotonic_ms();
    engine_stop(&project);
    check(plc_monotonic_ms() - start < 1200, "stopping is quick");
}

// Ticks until an event of this type about this tag (-1 for the PLC itself), or the time is up.
static bool live_until(int type, int tag_index, int ms)
{
    int64_t end = plc_monotonic_ms() + ms;
    bool found = false;
    while (!found && plc_monotonic_ms() < end)
    {
        int64_t start = plc_monotonic_ms();
        live_tick(&tags);
        int took = (int)(plc_monotonic_ms() - start);
        longest_live_ms = took > longest_live_ms ? took : longest_live_ms;
        for (int i = 0; i < tags.event_count; i++)
        {
            const LiveEvent* event = &tags.events[i];
            event_counts[event->type]++;
            found = found || (event->type == type && event->tag_index == tag_index);
            if (event->type == LIVE_WRITE_FAILED)
            {
                snprintf(failed_text, sizeof(failed_text), "%s", event->text);
                unconfirmed += strstr(event->text, "not confirmed") != nullptr ? 1 : 0;
            }
        }
        net_sleep(1);
    }
    return found;
}

static void live_run(int ms)
{
    live_until(-1, -1, ms);
}

static void test_live_sim()
{
    live_init(&tags, "Sim", PROTO_SIM, "", 1);
    check(tags.period_ms == MIN_PERIOD_MS, "the poll rate is clamped");
    int speed = live_add_tag(&tags, "Speed", TAG_DINT);
    check(live_write(&tags, speed, dint(1)) < 0, "a write before connecting is refused");
    check(live_until(LIVE_CONNECTED, -1, 100), "the simulator connects");
    check(live_until(LIVE_CHANGED, speed, 500) && tags.tags[speed].last.good, "a first value");
    check(live_write(&tags, speed, dint(5)) == 0 && live_until(LIVE_WRITTEN, speed, 100),
          "a write");
    check(live_write_bool(&tags, speed, true) < 0, "the wrong type is refused");
    for (int i = 0; i < LIVE_MAX_WRITES; i++)
    {
        check(live_write(&tags, speed, dint(i)) == 0, "fill the queue");
    }
    check(live_write(&tags, speed, dint(0)) < 0, "a full queue refuses");
    live_run(1500); // one a tick, and a sleeping tick can be 16 ms
    check(live_writes_pending(&tags) == 0, "the queue drains");
    live_close(&tags);
    live_close(&tags);
}

static void test_live_healthy()
{
    memset(event_counts, 0, sizeof(event_counts));
    live_init(&tags, "Healthy", PROTO_ABCIP, "127.0.0.23", 50);
    int counter = live_add_tag(&tags, "Counter", TAG_DINT);
    int locked = live_add_tag(&tags, "Locked", TAG_DINT);
    int missing = live_add_tag(&tags, "Missing", TAG_DINT);
    int speed = live_add_tag(&tags, "Speed", TAG_INT);
    check(live_until(LIVE_CONNECTED, -1, 3000), "connects");
    check(live_until(LIVE_CHANGED, counter, 1000) && tags.tags[counter].last.good, "a value");
    check(tags.tags[missing].have_last && !tags.tags[missing].last.good, "a missing tag is bad");
    check(tags.tags[locked].last.good && tags.tags[speed].last.good, "the ones round it are not");

    memset(event_counts, 0, sizeof(event_counts));
    live_run(1000);
    check(event_counts[LIVE_CHANGED] >= 8 && event_counts[LIVE_CHANGED] <= 45,
          "only changes are events");

    Value value = {};
    value.type = TAG_INT;
    value.i = 321;
    check(live_write(&tags, speed, value) == 0, "queue a write");
    check(live_until(LIVE_WRITTEN, speed, 1000), "it is written");
    live_run(200);
    check(tags.tags[speed].last.i == 321, "and read back");
    check(live_write(&tags, locked, dint(1)) == 0 && live_until(LIVE_WRITE_FAILED, locked, 1000),
          "a refused write fails");
    check(strstr(failed_text, "privilege") != nullptr, "and says why");
    check(tags.plc.connected, "and keeps the connection");
    live_close(&tags);
}

static void test_live_faults()
{
    memset(event_counts, 0, sizeof(event_counts));
    live_init(&tags, "Silent", PROTO_ABCIP, "127.0.0.22", 50);
    live_add_tag(&tags, "Counter", TAG_DINT);
    live_run(9000); // two tries
    check(event_counts[LIVE_CONNECT_FAILED] == 1, "a PLC that does not answer is said once");
    check(event_counts[LIVE_CONNECTED] == 0 && !tags.plc.connected, "and is not connected");
    live_close(&tags);

    // Goes silent after 20 requests, polls and writes alike.
    live_init(&tags, "Quiet", PROTO_ABCIP, "127.0.0.24", 50);
    int counter = live_add_tag(&tags, "Counter", TAG_DINT);
    int running = live_add_tag(&tags, "Running", TAG_BOOL);
    check(live_until(LIVE_CONNECTED, -1, 3000), "connects");
    memset(event_counts, 0, sizeof(event_counts));
    unconfirmed = 0;
    for (int i = 0; i < 22; i++) // writes go first, so the 21st is the one it never answers
    {
        check(live_write_bool(&tags, running, i & 1) == 0, "queue a write");
    }
    check(live_until(LIVE_LOST, -1, 6000), "lost");
    check(event_counts[LIVE_WRITTEN] == 20 && event_counts[LIVE_WRITE_FAILED] == 2,
          "the writes it did not answer fail");
    check(unconfirmed == 1, "only the one that was sent may have landed, and says so");
    check(!tags.tags[counter].last.good, "its values go bad");
    check(live_write_bool(&tags, running, true) < 0, "a write while away is refused");

    memset(event_counts, 0, sizeof(event_counts));
    check(live_until(LIVE_CONNECTED, -1, 8000), "it reconnects by itself");
    check(live_until(LIVE_CHANGED, counter, 1000) && tags.tags[counter].last.good, "good again");
    check(event_counts[LIVE_WRITTEN] == 0 && live_writes_pending(&tags) == 0,
          "nothing old is written after a reconnect");
    live_close(&tags);

    log_output("  longest live tick: %d ms", longest_live_ms);
    check(longest_live_ms < SMOOTH_TICK_MS, "nothing holds up the loop, writes included");
}

// A PLC with one INT tag that holds 5, and with one thing wrong. Enough of the protocol for that.
enum class Odd
{
    BAD_SESSION,    // answers every request "invalid session"
    SHORT_REPLY,    // its answer to a write is cut off
    SOMEBODY_ELSES, // its answer to a write is numbered for another request
    DEAF_TO_WRITES, // reads are answered, writes never
};

struct OddPlc
{
    Odd odd = Odd::BAD_SESSION;
    int listener = -1;
    int client = -1;
    unsigned char received[8192] = {};
    int received_len = 0;
};

static OddPlc odd_plc;

// Answers the request at the start of received. Fills body, and returns its length, or -1 for
// none.
static int odd_plc_answer(unsigned char* header, unsigned char* body)
{
    const unsigned char* asked = odd_plc.received;
    int command = asked[0] | asked[1] << 8;
    if (command == 0x65) // RegisterSession
    {
        header[4] = 7;
        memcpy(body, asked + 24, 4);
        return 4;
    }
    if (command == 0x6F && asked[40] != 0x4E) // a Forward Open
    {
        body[6] = 2;
        body[12] = 0xB2;
        body[14] = 30;
        body[16] = (unsigned char)(asked[40] | 0x80);
        body[20] = 9; // the connection's number
        body[24] = 1;
        return 46;
    }
    if (command != 0x70)
    {
        return -1;
    }

    if (odd_plc.odd == Odd::BAD_SESSION)
    {
        header[8] = 0x64;
        return 0;
    }
    body[6] = 2;
    body[8] = 0xA1;
    body[10] = 4;
    body[16] = 0xB1;
    body[20] = asked[44]; // the sequence count
    body[21] = asked[45];
    if (asked[46] == 0x0A) // the poll
    {
        const unsigned char reply[] = { 0x8A, 0, 0, 0, 1, 0, 4, 0, 0xCC, 0, 0, 0, 0xC3, 0, 5, 0 };
        memcpy(body + 22, reply, sizeof(reply));
        body[18] = 2 + sizeof(reply);
        return 22 + (int)sizeof(reply);
    }
    if (odd_plc.odd == Odd::DEAF_TO_WRITES)
    {
        return -1;
    }
    const unsigned char written[] = { 0xCD, 0, 0, 0 };
    int size = odd_plc.odd == Odd::SHORT_REPLY ? 3 : 4;
    memcpy(body + 22, written, (size_t)size);
    body[18] = (unsigned char)(2 + size);
    body[20] = (unsigned char)(body[20] + (odd_plc.odd == Odd::SOMEBODY_ELSES ? 1 : 0));
    return 22 + size;
}

static void odd_plc_tick()
{
    if (odd_plc.client < 0)
    {
        odd_plc.client = net_accept(odd_plc.listener);
        odd_plc.received_len = 0;
        return;
    }
    int got = net_recv(odd_plc.client, odd_plc.received + odd_plc.received_len,
                       (int)sizeof(odd_plc.received) - odd_plc.received_len);
    if (got < 0)
    {
        net_close(odd_plc.client);
        odd_plc.client = -1;
        return;
    }
    odd_plc.received_len += got;
    while (odd_plc.received_len >= 24)
    {
        int whole = 24 + (odd_plc.received[2] | odd_plc.received[3] << 8);
        if (odd_plc.received_len < whole)
        {
            return;
        }
        unsigned char reply[256] = {};
        memcpy(reply, odd_plc.received, 24);
        int size = odd_plc_answer(reply, reply + 24);
        reply[2] = (unsigned char)size;
        reply[3] = 0;
        if (size >= 0)
        {
            net_send(odd_plc.client, reply, 24 + size);
        }
        odd_plc.received_len -= whole;
        memmove(odd_plc.received, odd_plc.received + whole, (size_t)odd_plc.received_len);
    }
}

static Value int_value(int32_t number)
{
    Value value = dint(number);
    value.type = TAG_INT;
    return value;
}

static void test_odd_answers()
{
    odd_plc.listener = net_listen("127.0.7.91", 44818);
    check(odd_plc.listener >= 0, "the odd PLC listens");
    for (Odd odd : { Odd::BAD_SESSION, Odd::SHORT_REPLY, Odd::SOMEBODY_ELSES })
    {
        odd_plc.odd = odd;
        memset(event_counts, 0, sizeof(event_counts));
        unconfirmed = 0;
        longest_live_ms = 0;
        live_init(&tags, "Odd", PROTO_ABCIP, "127.0.7.91", 50);
        live_add_tag(&tags, "A", TAG_INT);
        int64_t end = plc_monotonic_ms() + 800;
        bool written = false;
        while (plc_monotonic_ms() < end)
        {
            odd_plc_tick();
            live_until(-1, -1, 1);
            if (!written && odd != Odd::BAD_SESSION && tags.tags[0].last.good)
            {
                check(tags.tags[0].last.i == 5 && live_write(&tags, 0, int_value(6)) == 0,
                      "read, then write");
                written = true;
            }
        }
        check(event_counts[LIVE_LOST] == 1,
              "an answer that can't be believed ends the connection");
        check(longest_live_ms < SMOOTH_TICK_MS, "without waiting for a goodbye");
        check(!written || (event_counts[LIVE_WRITTEN] == 0 && unconfirmed == 1),
              "and the write is not confirmed");
        live_close(&tags);
        net_close(odd_plc.client);
        odd_plc.client = -1;
    }

    // The engine, which is Suii's window too.
    odd_plc.odd = Odd::DEAF_TO_WRITES;
    check(make_project(PROTO_ABCIP, "127.0.7.91", 50, "A", TAG_INT), "make a project");
    check(engine_start(&project) == 0, "start");
    int longest = 0;
    bool asked = false;
    int64_t end = plc_monotonic_ms() + 9500;
    while (plc_monotonic_ms() < end)
    {
        odd_plc_tick();
        int64_t start = plc_monotonic_ms();
        engine_tick(&project);
        longest = (int)(plc_monotonic_ms() - start) > longest ? (int)(plc_monotonic_ms() - start)
                                                              : longest;
        if (!asked && project.tags[0].last.good)
        {
            asked = engine_write_tag(&project, 0, int_value(6)) == 0;
        }
    }
    log_output("  longest engine tick with a write never answered: %d ms", longest);
    check(asked && longest < SMOOTH_TICK_MS, "a write without an answer does not stop the window");
    check(project.writes_failed == 1 && project.writes_done == 0, "it fails once");
    check(engine_connected_count(&project) == 1 && project.tags[0].last.good,
          "and recording carries on after a reconnect");
    engine_stop(&project);
    net_close(odd_plc.client);
    net_close(odd_plc.listener);
}

static void test_write_range()
{
    Vplc* plc = vplc_create();
    int tag = vplc_add_tag(plc, "A", TAG_INT, 1);
    check(vplc_listen(plc, "127.0.7.92") == 0, "a virtual PLC");
    live_init(&tags, "Range", PROTO_ABCIP, "127.0.7.92", 50);
    live_add_tag(&tags, "A", TAG_INT);
    int64_t end = plc_monotonic_ms() + 3000;
    while (!tags.tags[0].last.good && plc_monotonic_ms() < end)
    {
        vplc_tick(plc);
        live_until(-1, -1, 1);
    }
    check(live_write(&tags, 0, int_value(70000)) < 0 &&
              strstr(plc_last_error(), "does not fit") != nullptr,
          "70000 does not go into an INT");
    check(live_write(&tags, 0, int_value(-32769)) < 0, "nor -32769");
    check(live_write(&tags, 0, int_value(-32768)) == 0, "but -32768 does");
    end = plc_monotonic_ms() + 300;
    while (plc_monotonic_ms() < end)
    {
        vplc_tick(plc);
        live_until(-1, -1, 1);
    }
    check(vplc_get(plc, tag, 0).i == -32768, "and arrives whole");
    Tag direct = tags.tags[0];
    check(protocol_write_begin(&tags.plc, &direct, int_value(70000)) == WRITE_REFUSED,
          "the driver refuses it too");
    check(tags.tags[0].last.good, "a good value");
    vplc_drop_clients(plc);
    live_close(&tags);
    check(!tags.tags[0].last.good, "no value is good once closed");
    vplc_destroy(plc);

    check(make_project(PROTO_SIM, "", 20, "T", TAG_INT) && engine_start(&project) == 0, "start");
    check(engine_write_tag(&project, 0, int_value(70000)) < 0, "the engine refuses it at once");
    run_engine(50);
    check(protocol_write(&project.plcs[0], &project.tags[0], int_value(70000)) == WRITE_REFUSED,
          "and the simulated PLC");
    engine_stop(&project);
}

// A poll of many messages on a slow PLC, and an answer that is looked at too late.
static void test_poll_time()
{
    Vplc* plc = vplc_create();
    vplc_set_refuse_large_open(plc, true); // 500 bytes a message
    live_init(&tags, "Slow", PROTO_ABCIP, "127.0.7.93", 1000);
    for (int i = 0; i < LIVE_MAX_TAGS; i++)
    {
        char name[MAX_NAME];
        snprintf(name, sizeof(name),
                 "Conveyor_Section_Number_With_A_Long_Name_%03d.Motor_Drive_Status_Word."
                 "Speed_Feedback_Filtered_Value_Scaled",
                 i);
        vplc_add_tag(plc, name, TAG_DINT, 1);
        live_add_tag(&tags, name, TAG_DINT);
    }
    check(vplc_listen(plc, "127.0.7.93") == 0, "a virtual PLC");
    memset(event_counts, 0, sizeof(event_counts));
    int64_t end = plc_monotonic_ms() + 9000;
    int64_t next = 0;
    while (plc_monotonic_ms() < end)
    {
        if (plc_monotonic_ms() >= next) // 35 ms to each answer
        {
            vplc_tick(plc);
            next = plc_monotonic_ms() + 35;
        }
        live_until(-1, -1, 1);
    }
    log_output("  polls of more than 2 s: %d finished, %d lost", tags.polls,
               event_counts[LIVE_LOST]);
    check(tags.polls >= 1 && event_counts[LIVE_LOST] == 0, "a long poll has its time");
    vplc_drop_clients(plc);
    live_close(&tags);
    vplc_destroy(plc);

    plc = vplc_create();
    int tag = vplc_add_tag(plc, "A", TAG_DINT, 1);
    vplc_listen(plc, "127.0.7.93");
    live_init(&tags, "Late", PROTO_ABCIP, "127.0.7.93", 20);
    live_add_tag(&tags, "A", TAG_DINT);
    end = plc_monotonic_ms() + 3000;
    while (!tags.tags[0].last.good && plc_monotonic_ms() < end)
    {
        vplc_tick(plc);
        live_until(-1, -1, 1);
    }
    vplc_set(plc, tag, 0, dint(8));
    int64_t requests = vplc_request_count(plc);
    while (vplc_request_count(plc) == requests)
    {
        live_tick(&tags);
        vplc_tick(plc);
    }
    vplc_set(plc, tag, 0, dint(9));
    net_sleep(2500); // the answer, 8, is waiting
    live_tick(&tags);
    check(!(tags.tags[0].last.good && tags.tags[0].last.i == 8),
          "an answer looked at too late is not a value");
    vplc_drop_clients(plc);
    live_close(&tags);
    vplc_destroy(plc);
}

int main(int argc, char** argv)
{
    const char* part = argc > 1 ? argv[1] : "offline";
    snprintf(project_path, sizeof(project_path), "obj\\tests-%s.plcproj", part);
    if (strcmp(part, "healthy") == 0)
    {
        test_fake_healthy("127.0.0.21");
        test_fake_healthy("127.0.0.23");
    }
    else if (strcmp(part, "faults") == 0)
    {
        test_fake_faults();
    }
    else if (strcmp(part, "live") == 0)
    {
        test_live_sim();
        test_live_healthy();
        test_live_faults();
    }
    else if (strcmp(part, "answers") == 0)
    {
        test_odd_answers();
        test_write_range();
        test_poll_time();
    }
    else
    {
        test_values();
        test_addresses();
        test_project();
        test_series();
        test_curve();
        test_long_history();
        test_name_limit();
        test_update();
        test_engine();
        test_gap();
        test_lost_time();
        test_thinned_curve();
        test_not_a_number();
    }
    project_close(&project);

    log_output("%d checks, %d failed", checks, failures);
    return failures > 0 ? 1 : 0;
}
