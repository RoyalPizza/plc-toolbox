// The one-shot command executable. A thin shell over the library: every command
// opens the project, does one thing, prints, and exits. See docs/cli-design.md
// section 6.
//
// Exit codes: 0 success, 1 error, 2 health ran and found problems.

#include "engine.hpp"
#include "log.hpp"
#include "plc.hpp"
#include "project.hpp"
#include "protocol.hpp"
#include "utf8.hpp"

#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <string>
#include <vector>

#define DEFAULT_RUN_SECONDS 5
#define WRITE_RUN_MS 1000
#define MAX_RUN_SECONDS 86400
#define DEFAULT_HISTORY_SECONDS 60
#define MAX_HISTORY_ROWS 2000
#define MAX_BROWSE 256

// Big enough for the whole project, and static because nothing here needs to be
// on the stack of a program that is about to exit anyway.
static Project project;
static Value read_values[MAX_TAGS];
static int64_t history_times[MAX_HISTORY_ROWS];
static Value history_values[MAX_HISTORY_ROWS];
static char browse_names[MAX_BROWSE][MAX_NAME];
static unsigned char browse_types[MAX_BROWSE];

// ---------------------------------------------------------------------------
//  Small shared pieces.
// ---------------------------------------------------------------------------

// Every failure path in the library leaves its explanation in one buffer, so
// every failure path here looks the same.
static int fail(void)
{
    log_error("%s", plc_last_error());
    return 1;
}

static int open_project(const char* path)
{
    return project_open(&project, path);
}

// Walks PLC, group, tag by name, filling in whichever indices were asked for.
// Passing a null name stops the walk there, so the same function resolves
// "PLC1", "PLC1 Fast", and "PLC1 Fast SimInt0".
static int resolve(const char* plc_name, const char* group_name, const char* tag_name,
                   int* plc_out, int* group_out, int* tag_out)
{
    int plc_index = project_find_plc(&project, plc_name);
    if (plc_index < 0)
    {
        return -1;
    }
    if (plc_out)
    {
        *plc_out = plc_index;
    }
    if (!group_name)
    {
        return 0;
    }

    int group_index = project_find_group(&project, plc_index, group_name);
    if (group_index < 0)
    {
        return -1;
    }
    if (group_out)
    {
        *group_out = group_index;
    }
    if (!tag_name)
    {
        return 0;
    }

    int tag_index = project_find_tag(&project, group_index, tag_name);
    if (tag_index < 0)
    {
        return -1;
    }
    if (tag_out)
    {
        *tag_out = tag_index;
    }
    return 0;
}

static void print_wall_time(int64_t ms)
{
    time_t secs = (time_t)(ms / 1000);
    struct tm tm;

    if (localtime_s(&tm, &secs) != 0)
    {
        log_output_part("%-23lld", (long long)ms);
        return;
    }
    log_output_part("%04d-%02d-%02d %02d:%02d:%02d.%03d", tm.tm_year + 1900, tm.tm_mon + 1,
                    tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, (int)(ms % 1000));
}

// ---------------------------------------------------------------------------
//  Information.
// ---------------------------------------------------------------------------

static int cmd_version(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    log_output("suii-cli %s (sqlite %s)", plc_version(), plc_sqlite_version());
    return 0;
}

static int cmd_create(int argc, char** argv)
{
    (void)argc;

    // Overwrites without asking. A mistyped path destroys a project; the GUI
    // gets the native save dialog's prompt, the CLI gets nothing.
    if (project_create(&project, argv[0]) < 0)
    {
        return fail();
    }

    log_output("created %s", argv[0]);
    project_close(&project);
    return 0;
}

static int cmd_info(int argc, char** argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    log_output("path            %s", project.path);
    log_output("schema version  %d", SCHEMA_VERSION);
    log_output("plcs            %d", project.plc_count);
    log_output("groups          %d", project.group_count);
    log_output("tags            %d", project.tag_count);
    log_output("value rows      %d", project.value_rows);

    project_close(&project);
    return 0;
}

static int cmd_list(int argc, char** argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    if (project.plc_count == 0)
    {
        log_output("(no plcs configured)");
    }

    for (int i = 0; i < project.plc_count; i++)
    {
        Plc* plc = &project.plcs[i];
        log_output("%s  [%s]  %s", plc->name, plc_protocol_name(plc->protocol), plc->address);

        for (int group_index = 0; group_index < project.group_count; group_index++)
        {
            Group* g = &project.groups[group_index];
            if (g->plc_index != i)
            {
                continue;
            }
            log_output("    %s  %d ms  (%d tag%s)", g->name, g->period_ms, g->tag_count,
                       g->tag_count == 1 ? "" : "s");

            for (int k = 0; k < g->tag_count; k++)
            {
                Tag* t = &project.tags[g->first_tag + k];
                log_output("        %-32s %s", t->name, plc_type_name(t->type));
            }
        }
    }

    project_close(&project);
    return 0;
}

// ---------------------------------------------------------------------------
//  Configuration. Stopped only, which every one of these is by construction.
// ---------------------------------------------------------------------------

static int cmd_add_plc(int argc, char** argv)
{
    (void)argc;

    int protocol = plc_protocol_from_name(argv[2]);
    if (!protocol_is_supported(protocol))
    {
        log_error("'%s' is not a protocol; use sim or abcip", argv[2]);
        return 1;
    }

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    if (project_add_plc(&project, argv[1], protocol, argv[3]) < 0)
    {
        project_close(&project);
        return fail();
    }

    log_output("added plc %s", argv[1]);
    project_close(&project);
    return 0;
}

static int cmd_add_group(int argc, char** argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    int plc_index = project_find_plc(&project, argv[1]);
    if (plc_index < 0)
    {
        project_close(&project);
        return fail();
    }

    int period = atoi(argv[3]);
    if (project_add_group(&project, plc_index, argv[2], period) < 0)
    {
        project_close(&project);
        return fail();
    }

    // The clamp succeeds and leaves its explanation behind, so say so rather
    // than letting somebody believe they configured 1 ms.
    if (period < MIN_PERIOD_MS)
    {
        log_output("note: %s", plc_last_error());
    }

    log_output("added group %s", argv[2]);
    project_close(&project);
    return 0;
}

static int cmd_add_tag(int argc, char** argv)
{
    (void)argc;

    int type = plc_type_from_name(argv[4]);
    if (type < 0)
    {
        log_error("'%s' is not a tag type; use bool, int, dint or real", argv[4]);
        return 1;
    }

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    int group_index = -1;
    if (resolve(argv[1], argv[2], 0, 0, &group_index, 0) < 0)
    {
        project_close(&project);
        return fail();
    }

    if (project_add_tag(&project, group_index, argv[3], type) < 0)
    {
        project_close(&project);
        return fail();
    }

    log_output("added tag %s", argv[3]);
    project_close(&project);
    return 0;
}

static int cmd_del_plc(int argc, char** argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    int plc_index = project_find_plc(&project, argv[1]);
    if (plc_index < 0 || project_delete_plc(&project, plc_index) < 0)
    {
        project_close(&project);
        return fail();
    }

    log_output("deleted plc %s, and everything under it", argv[1]);
    project_close(&project);
    return 0;
}

static int cmd_del_group(int argc, char** argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    int group_index = -1;
    if (resolve(argv[1], argv[2], 0, 0, &group_index, 0) < 0 ||
        project_delete_group(&project, group_index) < 0)
    {
        project_close(&project);
        return fail();
    }

    log_output("deleted group %s, and its tags", argv[2]);
    project_close(&project);
    return 0;
}

static int cmd_del_tag(int argc, char** argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    int tag_index = -1;
    if (resolve(argv[1], argv[2], argv[3], 0, 0, &tag_index) < 0 ||
        project_delete_tag(&project, tag_index) < 0)
    {
        project_close(&project);
        return fail();
    }

    // The cascade takes the history with it and nothing asked first.
    log_output("deleted tag %s, and its history", argv[3]);
    project_close(&project);
    return 0;
}

// ---------------------------------------------------------------------------
//  Diagnostics. These connect, look, and leave no trace -- nothing here writes
//  a value row.
// ---------------------------------------------------------------------------

static int cmd_browse(int argc, char** argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    int plc_index = project_find_plc(&project, argv[1]);
    if (plc_index < 0)
    {
        project_close(&project);
        return fail();
    }

    int count = plc_browse(&project, plc_index, browse_names, browse_types, MAX_BROWSE);
    if (count < 0)
    {
        project_close(&project);
        return fail();
    }

    for (int i = 0; i < count; i++)
    {
        log_output("%-32s %s", browse_names[i], plc_type_name(browse_types[i]));
    }
    log_output("%d tag%s on %s", count, count == 1 ? "" : "s", argv[1]);

    // Deliberately does not add them. Copy a name into add-tag to keep one.
    project_close(&project);
    return 0;
}

static int cmd_read(int argc, char** argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    int count = plc_read_all(&project, read_values, MAX_TAGS);
    if (count < 0)
    {
        project_close(&project);
        return fail();
    }

    for (int i = 0; i < count; i++)
    {
        Tag* t = &project.tags[i];
        Group* g = &project.groups[t->group_index];
        char text[64];

        plc_value_text(read_values[i], text, sizeof(text));
        log_output("%-12s %-12s %-32s %-6s %s", project.plcs[g->plc_index].name, g->name, t->name,
                   plc_type_name(t->type), text);
    }

    project_close(&project);
    return 0;
}

static int cmd_health(int argc, char** argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    int problems = plc_health_check(&project);
    if (problems < 0)
    {
        project_close(&project);
        return fail();
    }

    for (int i = 0; i < project.plc_count; i++)
    {
        Plc* plc = &project.plcs[i];
        log_output("%-12s %-8s %s", plc->name, plc_health_name(plc->health), plc->health_text);

        for (int group_index = 0; group_index < project.group_count; group_index++)
        {
            Group* g = &project.groups[group_index];
            if (g->plc_index != i)
            {
                continue;
            }
            for (int k = 0; k < g->tag_count; k++)
            {
                Tag* t = &project.tags[g->first_tag + k];
                log_output("    %-32s %s", t->name, plc_health_name(t->health));
            }
        }
    }

    log_output("%d problem%s", problems, problems == 1 ? "" : "s");
    project_close(&project);

    // The library already separates "could not check" from "checked, found
    // faults". Collapsing them here would throw that away at the last step.
    return problems > 0 ? 2 : 0;
}

// ---------------------------------------------------------------------------
//  Recording. These run the genuine engine under an auto-stop budget, so
//  everything behaves exactly as it will under the GUI's record button.
// ---------------------------------------------------------------------------

// Starts the engine and ticks it until every PLC has answered or given up, so a budget set
// afterwards is spent recording and not connecting.
static int start_recording()
{
    if (engine_start(&project) < 0)
    {
        return -1;
    }
    do
    {
        engine_tick(&project);
    } while (engine_connecting_count(&project) > 0);
    return engine_connected_count(&project);
}

static void run_for(int budget_ms)
{
    engine_stop_after(&project, budget_ms);
    while (project.running)
    {
        engine_tick(&project);
    }
}

static int cmd_run(int argc, char** argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : DEFAULT_RUN_SECONDS;

    if (seconds <= 0 || seconds > MAX_RUN_SECONDS)
    {
        log_error("run needs a number of seconds from 1 to %d", MAX_RUN_SECONDS);
        return 1;
    }

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    int before = project.value_rows;
    int connected = start_recording();
    if (connected < 0)
    {
        project_close(&project);
        return fail();
    }

    log_output("recording for %d s, %d of %d plc%s connected", seconds, connected,
               project.plc_count, project.plc_count == 1 ? "" : "s");
    run_for(seconds * 1000);

    int wrote = project.value_rows - before;
    log_output("wrote %d row%s", wrote, wrote == 1 ? "" : "s");

    project_close(&project);
    return 0;
}

static int cmd_write(int argc, char** argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    int tag_index = -1;
    Value v;
    if (resolve(argv[1], argv[2], argv[3], nullptr, nullptr, &tag_index) < 0 ||
        plc_value_parse(project.tags[tag_index].type, argv[4], &v) < 0)
    {
        project_close(&project);
        return fail();
    }

    // A write is queued and drained by the tick loop, so the CLI runs the loop
    // for a moment rather than growing a second write path of its own.
    if (start_recording() < 0 || engine_write_tag(&project, tag_index, v) < 0)
    {
        project_close(&project);
        return fail();
    }
    run_for(WRITE_RUN_MS);

    // The engine already printed what happened, refusals included.
    int ok = project.writes_done > 0 && project.writes_failed == 0;
    if (!ok && project.writes_failed == 0)
    {
        log_error("the write was not sent within %d ms", WRITE_RUN_MS);
    }

    // Against the simulator this is mostly noise: it moves a tag one poll in
    // four, so what comes back is usually its own value. Section 6.5.
    if (ok && project.tags[tag_index].have_last)
    {
        char back[64];
        plc_value_text(project.tags[tag_index].last, back, sizeof(back));
        log_output("reads back %s", back);
    }

    project_close(&project);
    return ok ? 0 : 1;
}

static int cmd_history(int argc, char** argv)
{
    int seconds = argc > 4 ? atoi(argv[4]) : DEFAULT_HISTORY_SECONDS;

    if (seconds <= 0)
    {
        log_error("history needs a positive number of seconds");
        return 1;
    }

    if (open_project(argv[0]) < 0)
    {
        return fail();
    }

    int tag_index = -1;
    if (resolve(argv[1], argv[2], argv[3], 0, 0, &tag_index) < 0)
    {
        project_close(&project);
        return fail();
    }

    int64_t to = plc_wall_ms();
    int64_t from = to - (int64_t)seconds * 1000;

    int count = project_history(&project, tag_index, from, to, history_times, history_values,
                                MAX_HISTORY_ROWS);
    if (count < 0)
    {
        project_close(&project);
        return fail();
    }

    for (int i = 0; i < count; i++)
    {
        char text[64];
        plc_value_text(history_values[i], text, sizeof(text));
        print_wall_time(history_times[i]);
        log_output("  %s", text);
    }

    log_output("%d row%s in the last %d s", count, count == 1 ? "" : "s", seconds);
    if (count == MAX_HISTORY_ROWS)
    {
        log_output("(stopped at %d; narrow the window)", MAX_HISTORY_ROWS);
    }

    project_close(&project);
    return 0;
}

// ---------------------------------------------------------------------------
//  The command table. Same shape as the protocol table: a plain array, found by
//  a linear scan. min_args and max_args count everything after the command
//  word, so the project path is argument zero for all but version and help.
// ---------------------------------------------------------------------------

static int cmd_help(int argc, char** argv);

struct Command
{
    const char* name;
    int min_args, max_args;
    const char* usage;
    int (*fn)(int argc, char** argv);
};

static Command COMMANDS[] = {
    { "version", 0, 0, "version", cmd_version },
    { "help", 0, 1, "help [command]", cmd_help },
    { "create", 1, 1, "create <project>", cmd_create },
    { "info", 1, 1, "info <project>", cmd_info },
    { "list", 1, 1, "list <project>", cmd_list },
    { "add-plc", 4, 4, "add-plc <project> <name> <protocol> <address>", cmd_add_plc },
    { "add-group", 4, 4, "add-group <project> <plc> <name> <period_ms>", cmd_add_group },
    { "add-tag", 5, 5, "add-tag <project> <plc> <group> <name> <type>", cmd_add_tag },
    { "del-plc", 2, 2, "del-plc <project> <plc>", cmd_del_plc },
    { "del-group", 3, 3, "del-group <project> <plc> <group>", cmd_del_group },
    { "del-tag", 4, 4, "del-tag <project> <plc> <group> <tag>", cmd_del_tag },
    { "browse", 2, 2, "browse <project> <plc>", cmd_browse },
    { "read", 1, 1, "read <project>", cmd_read },
    { "health", 1, 1, "health <project>", cmd_health },
    { "run", 1, 2, "run <project> [seconds]", cmd_run },
    { "write", 5, 5, "write <project> <plc> <group> <tag> <value>", cmd_write },
    { "history", 4, 5, "history <project> <plc> <group> <tag> [seconds]", cmd_history },
};

static const int COMMAND_COUNT = (int)(sizeof(COMMANDS) / sizeof(COMMANDS[0]));

static Command* find_command(const char* name)
{
    for (int i = 0; i < COMMAND_COUNT; i++)
    {
        if (strcmp(COMMANDS[i].name, name) == 0)
        {
            return &COMMANDS[i];
        }
    }
    return 0;
}

static int cmd_help(int argc, char** argv)
{
    if (argc == 1)
    {
        Command* c = find_command(argv[0]);
        if (!c)
        {
            log_error("there is no '%s' command", argv[0]);
            return 1;
        }
        log_output("suii-cli %s", c->usage);
        return 0;
    }

    log_output("suii-cli %s\n", plc_version());
    log_output("usage: suii-cli <command> <project> [args...]\n");
    for (int i = 0; i < COMMAND_COUNT; i++)
    {
        log_output("  %s", COMMANDS[i].usage);
    }
    log_output("\nProject files are named *.plcproj by convention.");
    log_output_part("Protocols: ");
    log_output_part("sim, abcip");
    log_output_part("\nTag types: ");
    for (int i = 0; i < TAG_TYPE_COUNT; i++)
    {
        log_output_part("%s%s", i ? ", " : "", plc_type_name(i));
    }
    log_output("\n\nread and health never record. run and write drive the engine, so they do.");
    return 0;
}

static int run_command(int argc, char** argv)
{
    if (argc < 2)
    {
        cmd_help(0, 0);
        return 1;
    }

    Command* c = find_command(argv[1]);
    if (!c)
    {
        log_error("there is no '%s' command. Try: suii-cli help", argv[1]);
        return 1;
    }

    int args = argc - 2;
    char** rest = argv + 2;

    if (args < c->min_args || args > c->max_args)
    {
        log_error("usage: suii-cli %s", c->usage);
        return 1;
    }

    return c->fn(args, rest);
}

// Wide arguments, so a project path with any character in it arrives whole.
int wmain(int argc, wchar_t** wide_argv)
{
    SetConsoleOutputCP(CP_UTF8);

    std::vector<std::string> arguments;
    for (int i = 0; i < argc; i++)
    {
        arguments.push_back(utf8_from_wide(wide_argv[i]));
    }
    std::vector<char*> argv;
    for (std::string& argument : arguments)
    {
        argv.push_back(argument.data());
    }
    return run_command(argc, argv.data());
}
