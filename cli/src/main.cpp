// The one-shot command executable. A thin shell over the library: every command
// opens the project, does one thing, prints, and exits. See docs/cli-design.md
// section 6.
//
// Exit codes: 0 success, 1 error, 2 health ran and found problems.

#include "engine.h"
#include "plc.h"
#include "project.h"
#include "protocol.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DEFAULT_RUN_SECONDS     5
#define WRITE_RUN_MS            1000
#define DEFAULT_HISTORY_SECONDS 60
#define MAX_HISTORY_ROWS        2000
#define MAX_BROWSE              256

// Big enough for the whole project, and static because nothing here needs to be
// on the stack of a program that is about to exit anyway.
static Project  g_project;
static Value    g_values[MAX_TAGS];
static int64_t  g_times[MAX_HISTORY_ROWS];
static Value    g_history[MAX_HISTORY_ROWS];
static char     g_names[MAX_BROWSE][MAX_NAME];
static unsigned char g_types[MAX_BROWSE];

// ---------------------------------------------------------------------------
//  Small shared pieces.
// ---------------------------------------------------------------------------

// Every failure path in the library leaves its explanation in one buffer, so
// every failure path here looks the same.
static int fail(void)
{
    fprintf(stderr, "error: %s\n", plc_last_error());
    return 1;
}

static int open_project(const char *path)
{
    return project_open(&g_project, path);
}

// Walks PLC, group, tag by name, filling in whichever indices were asked for.
// Passing a null name stops the walk there, so the same function resolves
// "PLC1", "PLC1 Fast", and "PLC1 Fast SimInt0".
static int resolve(const char *plc_name, const char *group_name, const char *tag_name,
                   int *plc_out, int *group_out, int *tag_out)
{
    int pi = project_find_plc(&g_project, plc_name);
    if (pi < 0)
        return -1;
    if (plc_out)
        *plc_out = pi;
    if (!group_name)
        return 0;

    int gi = project_find_group(&g_project, pi, group_name);
    if (gi < 0)
        return -1;
    if (group_out)
        *group_out = gi;
    if (!tag_name)
        return 0;

    int ti = project_find_tag(&g_project, gi, tag_name);
    if (ti < 0)
        return -1;
    if (tag_out)
        *tag_out = ti;
    return 0;
}

static void print_wall_time(int64_t ms)
{
    time_t    secs = (time_t)(ms / 1000);
    struct tm tm;

    if (localtime_s(&tm, &secs) != 0) {
        printf("%-23lld", (long long)ms);
        return;
    }
    printf("%04d-%02d-%02d %02d:%02d:%02d.%03d",
           tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
           tm.tm_hour, tm.tm_min, tm.tm_sec, (int)(ms % 1000));
}

// ---------------------------------------------------------------------------
//  Information.
// ---------------------------------------------------------------------------

static int cmd_version(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("plc-toolbox %s (sqlite %s)\n", plc_version(), plc_sqlite_version());
    return 0;
}

static int cmd_create(int argc, char **argv)
{
    (void)argc;

    // Overwrites without asking. A mistyped path destroys a project; the GUI
    // gets the native save dialog's prompt, the CLI gets nothing.
    if (project_create(&g_project, argv[0]) < 0)
        return fail();

    printf("created %s\n", argv[0]);
    project_close(&g_project);
    return 0;
}

static int cmd_info(int argc, char **argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
        return fail();

    int rows = project_value_count(&g_project);

    printf("path            %s\n", g_project.path);
    printf("schema version  %d\n", SCHEMA_VERSION);
    printf("plcs            %d\n", g_project.plc_count);
    printf("groups          %d\n", g_project.group_count);
    printf("tags            %d\n", g_project.tag_count);
    if (rows >= 0)
        printf("value rows      %d\n", rows);

    project_close(&g_project);
    return 0;
}

static int cmd_list(int argc, char **argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
        return fail();

    if (g_project.plc_count == 0)
        printf("(no plcs configured)\n");

    for (int i = 0; i < g_project.plc_count; i++) {
        Plc *plc = &g_project.plcs[i];
        printf("%s  [%s]  %s\n", plc->name, plc_protocol_name(plc->protocol), plc->address);

        for (int gi = 0; gi < g_project.group_count; gi++) {
            Group *g = &g_project.groups[gi];
            if (g->plc_index != i)
                continue;
            printf("    %s  %d ms  (%d tag%s)\n",
                   g->name, g->period_ms, g->tag_count, g->tag_count == 1 ? "" : "s");

            for (int k = 0; k < g->tag_count; k++) {
                Tag *t = &g_project.tags[g->first_tag + k];
                printf("        %-32s %s\n", t->name, plc_type_name(t->type));
            }
        }
    }

    project_close(&g_project);
    return 0;
}

// ---------------------------------------------------------------------------
//  Configuration. Stopped only, which every one of these is by construction.
// ---------------------------------------------------------------------------

static int cmd_add_plc(int argc, char **argv)
{
    (void)argc;

    int protocol = plc_protocol_from_name(argv[2]);
    if (protocol < 0) {
        fprintf(stderr, "error: '%s' is not a protocol. Try: ", argv[2]);
        for (int i = 0; i < PROTO_COUNT; i++)
            fprintf(stderr, "%s%s", i ? ", " : "", plc_protocol_name(i));
        fprintf(stderr, "\n");
        return 1;
    }

    if (open_project(argv[0]) < 0)
        return fail();

    if (project_add_plc(&g_project, argv[1], protocol, argv[3]) < 0) {
        project_close(&g_project);
        return fail();
    }

    printf("added plc %s\n", argv[1]);
    project_close(&g_project);
    return 0;
}

static int cmd_add_group(int argc, char **argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
        return fail();

    int pi = project_find_plc(&g_project, argv[1]);
    if (pi < 0) {
        project_close(&g_project);
        return fail();
    }

    int period = atoi(argv[3]);
    if (project_add_group(&g_project, pi, argv[2], period) < 0) {
        project_close(&g_project);
        return fail();
    }

    // The clamp succeeds and leaves its explanation behind, so say so rather
    // than letting somebody believe they configured 1 ms.
    if (period < MIN_PERIOD_MS)
        printf("note: %s\n", plc_last_error());

    printf("added group %s\n", argv[2]);
    project_close(&g_project);
    return 0;
}

static int cmd_add_tag(int argc, char **argv)
{
    (void)argc;

    int type = plc_type_from_name(argv[4]);
    if (type < 0) {
        fprintf(stderr, "error: '%s' is not a tag type. Try: ", argv[4]);
        for (int i = 0; i < TAG_TYPE_COUNT; i++)
            fprintf(stderr, "%s%s", i ? ", " : "", plc_type_name(i));
        fprintf(stderr, "\n");
        return 1;
    }

    if (open_project(argv[0]) < 0)
        return fail();

    int gi = -1;
    if (resolve(argv[1], argv[2], 0, 0, &gi, 0) < 0) {
        project_close(&g_project);
        return fail();
    }

    if (project_add_tag(&g_project, gi, argv[3], type) < 0) {
        project_close(&g_project);
        return fail();
    }

    printf("added tag %s\n", argv[3]);
    project_close(&g_project);
    return 0;
}

static int cmd_del_plc(int argc, char **argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
        return fail();

    int pi = project_find_plc(&g_project, argv[1]);
    if (pi < 0 || project_delete_plc(&g_project, pi) < 0) {
        project_close(&g_project);
        return fail();
    }

    printf("deleted plc %s, and everything under it\n", argv[1]);
    project_close(&g_project);
    return 0;
}

static int cmd_del_group(int argc, char **argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
        return fail();

    int gi = -1;
    if (resolve(argv[1], argv[2], 0, 0, &gi, 0) < 0 ||
        project_delete_group(&g_project, gi) < 0) {
        project_close(&g_project);
        return fail();
    }

    printf("deleted group %s, and its tags\n", argv[2]);
    project_close(&g_project);
    return 0;
}

static int cmd_del_tag(int argc, char **argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
        return fail();

    int ti = -1;
    if (resolve(argv[1], argv[2], argv[3], 0, 0, &ti) < 0 ||
        project_delete_tag(&g_project, ti) < 0) {
        project_close(&g_project);
        return fail();
    }

    // The cascade takes the history with it and nothing asked first.
    printf("deleted tag %s, and its history\n", argv[3]);
    project_close(&g_project);
    return 0;
}

// ---------------------------------------------------------------------------
//  Diagnostics. These connect, look, and leave no trace -- nothing here writes
//  a value row.
// ---------------------------------------------------------------------------

static int cmd_browse(int argc, char **argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
        return fail();

    int pi = project_find_plc(&g_project, argv[1]);
    if (pi < 0) {
        project_close(&g_project);
        return fail();
    }

    int count = plc_browse(&g_project, pi, g_names, g_types, MAX_BROWSE);
    if (count < 0) {
        project_close(&g_project);
        return fail();
    }

    for (int i = 0; i < count; i++)
        printf("%-32s %s\n", g_names[i], plc_type_name(g_types[i]));
    printf("%d tag%s on %s\n", count, count == 1 ? "" : "s", argv[1]);

    // Deliberately does not add them. Copy a name into add-tag to keep one.
    project_close(&g_project);
    return 0;
}

static int cmd_read(int argc, char **argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
        return fail();

    int count = plc_read_all(&g_project, g_values, MAX_TAGS);
    if (count < 0) {
        project_close(&g_project);
        return fail();
    }

    for (int i = 0; i < count; i++) {
        Tag   *t = &g_project.tags[i];
        Group *g = &g_project.groups[t->group_index];
        char   text[64];

        plc_value_text(g_values[i], text, sizeof(text));
        printf("%-12s %-12s %-32s %-6s %s\n",
               g_project.plcs[g->plc_index].name, g->name, t->name,
               plc_type_name(t->type), text);
    }

    project_close(&g_project);
    return 0;
}

static int cmd_health(int argc, char **argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
        return fail();

    int problems = plc_health_check(&g_project);
    if (problems < 0) {
        project_close(&g_project);
        return fail();
    }

    for (int i = 0; i < g_project.plc_count; i++) {
        Plc *plc = &g_project.plcs[i];
        printf("%-12s %-8s %s\n", plc->name, plc_health_name(plc->health), plc->health_text);

        for (int gi = 0; gi < g_project.group_count; gi++) {
            Group *g = &g_project.groups[gi];
            if (g->plc_index != i)
                continue;
            for (int k = 0; k < g->tag_count; k++) {
                Tag *t = &g_project.tags[g->first_tag + k];
                printf("    %-32s %s\n", t->name, plc_health_name(t->health));
            }
        }
    }

    printf("%d problem%s\n", problems, problems == 1 ? "" : "s");
    project_close(&g_project);

    // The library already separates "could not check" from "checked, found
    // faults". Collapsing them here would throw that away at the last step.
    return problems > 0 ? 2 : 0;
}

// ---------------------------------------------------------------------------
//  Recording. These run the genuine engine under an auto-stop budget, so
//  everything behaves exactly as it will under the GUI's record button.
// ---------------------------------------------------------------------------

static int cmd_run(int argc, char **argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : DEFAULT_RUN_SECONDS;

    if (seconds <= 0) {
        fprintf(stderr, "error: run needs a positive number of seconds\n");
        return 1;
    }

    if (open_project(argv[0]) < 0)
        return fail();

    int before = project_value_count(&g_project);

    int connected = engine_start(&g_project, seconds * 1000);
    if (connected < 0) {
        project_close(&g_project);
        return fail();
    }

    printf("recording for %d s, %d of %d plc%s connected\n",
           seconds, connected, g_project.plc_count, g_project.plc_count == 1 ? "" : "s");

    while (g_project.running)
        engine_tick(&g_project);

    engine_stop(&g_project);

    int after = project_value_count(&g_project);
    if (before >= 0 && after >= 0)
        printf("wrote %d row%s\n", after - before, (after - before) == 1 ? "" : "s");

    project_close(&g_project);
    return 0;
}

static int cmd_write(int argc, char **argv)
{
    (void)argc;

    if (open_project(argv[0]) < 0)
        return fail();

    int ti = -1;
    if (resolve(argv[1], argv[2], argv[3], 0, 0, &ti) < 0) {
        project_close(&g_project);
        return fail();
    }

    Value v;
    if (plc_value_parse(g_project.tags[ti].type, argv[4], &v) < 0) {
        project_close(&g_project);
        return fail();
    }

    // A write is queued and drained by the tick loop, so the CLI runs the loop
    // for a moment rather than growing a second write path of its own. The
    // first tick drains the queue and the rest poll.
    if (engine_start(&g_project, WRITE_RUN_MS) < 0) {
        project_close(&g_project);
        return fail();
    }

    if (engine_write_tag(&g_project, ti, v) < 0) {
        engine_stop(&g_project);
        project_close(&g_project);
        return fail();
    }

    while (g_project.running)
        engine_tick(&g_project);

    engine_stop(&g_project);

    char wrote[64], back[64];
    plc_value_text(v, wrote, sizeof(wrote));
    printf("wrote %s = %s\n", g_project.tags[ti].name, wrote);

    // Do not read much into this line. Against the simulator it is mostly
    // noise: the RNG moves a tag one poll in four, so over a run this long the
    // value that comes back is usually the simulator's own and not the one just
    // written. A read-back that disagrees is the simulator being dumb on
    // purpose, not evidence about the write. Left as is deliberately -- what a
    // useful read-back looks like is a question for the first real protocol,
    // not for a device that randomises its own tags. Section 6.5.
    if (g_project.tags[ti].have_last) {
        plc_value_text(g_project.tags[ti].last, back, sizeof(back));
        printf("reads back %s\n", back);
    }

    project_close(&g_project);
    return 0;
}

static int cmd_history(int argc, char **argv)
{
    int seconds = argc > 4 ? atoi(argv[4]) : DEFAULT_HISTORY_SECONDS;

    if (seconds <= 0) {
        fprintf(stderr, "error: history needs a positive number of seconds\n");
        return 1;
    }

    if (open_project(argv[0]) < 0)
        return fail();

    int ti = -1;
    if (resolve(argv[1], argv[2], argv[3], 0, 0, &ti) < 0) {
        project_close(&g_project);
        return fail();
    }

    int64_t to   = plc_wall_ms();
    int64_t from = to - (int64_t)seconds * 1000;

    int count = project_history(&g_project, ti, from, to, g_times, g_history,
                                MAX_HISTORY_ROWS);
    if (count < 0) {
        project_close(&g_project);
        return fail();
    }

    for (int i = 0; i < count; i++) {
        char text[64];
        plc_value_text(g_history[i], text, sizeof(text));
        print_wall_time(g_times[i]);
        printf("  %s\n", text);
    }

    printf("%d row%s in the last %d s\n", count, count == 1 ? "" : "s", seconds);
    if (count == MAX_HISTORY_ROWS)
        printf("(stopped at %d; narrow the window)\n", MAX_HISTORY_ROWS);

    project_close(&g_project);
    return 0;
}

// ---------------------------------------------------------------------------
//  The command table. Same shape as the protocol table: a plain array, found by
//  a linear scan. min_args and max_args count everything after the command
//  word, so the project path is argument zero for all but version and help.
// ---------------------------------------------------------------------------

static int cmd_help(int argc, char **argv);

struct Command {
    const char *name;
    int         min_args, max_args;
    const char *usage;
    int       (*fn)(int argc, char **argv);
};

static Command g_commands[] = {
    { "version",   0, 0, "version",                                              cmd_version   },
    { "help",      0, 1, "help [command]",                                       cmd_help      },
    { "create",    1, 1, "create <project>",                                     cmd_create    },
    { "info",      1, 1, "info <project>",                                       cmd_info      },
    { "list",      1, 1, "list <project>",                                       cmd_list      },
    { "add-plc",   4, 4, "add-plc <project> <name> <protocol> <address>",        cmd_add_plc   },
    { "add-group", 4, 4, "add-group <project> <plc> <name> <period_ms>",         cmd_add_group },
    { "add-tag",   5, 5, "add-tag <project> <plc> <group> <name> <type>",        cmd_add_tag   },
    { "del-plc",   2, 2, "del-plc <project> <plc>",                              cmd_del_plc   },
    { "del-group", 3, 3, "del-group <project> <plc> <group>",                    cmd_del_group },
    { "del-tag",   4, 4, "del-tag <project> <plc> <group> <tag>",                cmd_del_tag   },
    { "browse",    2, 2, "browse <project> <plc>",                               cmd_browse    },
    { "read",      1, 1, "read <project>",                                       cmd_read      },
    { "health",    1, 1, "health <project>",                                     cmd_health    },
    { "run",       1, 2, "run <project> [seconds]",                              cmd_run       },
    { "write",     5, 5, "write <project> <plc> <group> <tag> <value>",          cmd_write     },
    { "history",   4, 5, "history <project> <plc> <group> <tag> [seconds]",      cmd_history   },
};

static const int g_command_count = (int)(sizeof(g_commands) / sizeof(g_commands[0]));

static Command *find_command(const char *name)
{
    for (int i = 0; i < g_command_count; i++)
        if (strcmp(g_commands[i].name, name) == 0)
            return &g_commands[i];
    return 0;
}

static int cmd_help(int argc, char **argv)
{
    if (argc == 1) {
        Command *c = find_command(argv[0]);
        if (!c) {
            fprintf(stderr, "error: there is no '%s' command\n", argv[0]);
            return 1;
        }
        printf("plc %s\n", c->usage);
        return 0;
    }

    printf("plc-toolbox %s\n\n", plc_version());
    printf("usage: plc <command> <project> [args...]\n\n");
    for (int i = 0; i < g_command_count; i++)
        printf("  %s\n", g_commands[i].usage);
    printf("\nProject files are named *.plcproj by convention.\n");
    printf("Protocols: ");
    for (int i = 0; i < PROTO_COUNT; i++)
        printf("%s%s", i ? ", " : "", plc_protocol_name(i));
    printf("\nTag types: ");
    for (int i = 0; i < TAG_TYPE_COUNT; i++)
        printf("%s%s", i ? ", " : "", plc_type_name(i));
    printf("\n\nread and health never record. run and write drive the engine, so they do.\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        cmd_help(0, 0);
        return 1;
    }

    Command *c = find_command(argv[1]);
    if (!c) {
        fprintf(stderr, "error: there is no '%s' command. Try: plc help\n", argv[1]);
        return 1;
    }

    int    args = argc - 2;
    char **rest = argv + 2;

    if (args < c->min_args || args > c->max_args) {
        fprintf(stderr, "usage: plc %s\n", c->usage);
        return 1;
    }

    return c->fn(args, rest);
}
