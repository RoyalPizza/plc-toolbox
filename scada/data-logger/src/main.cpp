// datalogger.exe: polls PLCs, writes what changed to a SQLite file, and raises alarms. Design in
// docs/datalogger-design.md. Run it without arguments for the commands.

#include "abcip.hpp"
#include "decide.hpp"
#include "log.hpp"
#include "logger.hpp"
#include "plc.hpp"
#include "store.hpp"
#include "utf8.hpp"

#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <timeapi.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

constexpr int STATUS_EVERY_MS = 60000;
constexpr int SHORTEST_PERIOD_MS = 10;
constexpr int DEFAULT_ROWS = 50;
constexpr int MAX_KEEP_DAYS = 36500;
constexpr int64_t DAY_MS = 86400000;
constexpr int CLOSE_WAIT_MS = 4500; // Windows ends the program 5 s after its console closes
constexpr long MAX_NAMES_FILE = 64 * 1024 * 1024;

static const char* USAGE =
    "datalogger: logs what changes in PLCs to a file, and raises alarms.\n"
    "\n"
    "  datalogger create <file>\n"
    "  datalogger add-plc <file> <plc> <address>             192.168.1.10, or 192.168.1.10/1/3\n"
    "  datalogger add-group <file> <plc> <group> <period ms>\n"
    "  datalogger add-tag <file> <plc> <group> <tag> [--deadband <amount>]\n"
    "  datalogger add-tags <file> <plc> <group> <text file>  one tag name per line, as browse "
    "prints\n"
    "  datalogger set-deadband <file> <plc> <name> <amount>  0 for none\n"
    "  datalogger add-alarm <file> <plc> <name> <condition> [options]\n"
    "       condition: true | false | above <limit> | below <limit> | outside <low> <high>\n"
    "       options:   --severity low|medium|high   --message <text>\n"
    "                  --deadband <amount>   --delay <ms>\n"
    "  datalogger keep <file> <days>|forever [--yes]         how long values are kept; for ever\n"
    "                                                        unless set here\n"
    "  datalogger remove <file> plc <plc> --with-history\n"
    "  datalogger remove <file> group <plc> <group>          what was logged stays\n"
    "  datalogger remove <file> tag <plc> <tag>\n"
    "  datalogger remove <file> alarm <number>\n"
    "  datalogger list <file>                                what is set up\n"
    "  datalogger browse <file> <plc>                        the PLC's tags, and what each is\n"
    "\n"
    "  datalogger run <file> [--for <seconds>]               until Ctrl+C\n"
    "\n"
    "  datalogger status <file>                              PLCs and tags that can't be read\n"
    "  datalogger values <file> [<plc>]                      the last value of everything\n"
    "  datalogger history <file> <plc> <name> [--last <n>]\n"
    "  datalogger alarms <file> [--on] [--last <n>]";

static volatile LONG stopping = 0;
static volatile LONG stopped = 0;

static int run_command(const std::vector<std::string>& args);
static int command_create(const std::vector<std::string>& args);
static int command_add_plc(const std::vector<std::string>& args);
static int command_add_group(const std::vector<std::string>& args);
static int add_names(const std::vector<std::string>& args, const std::vector<std::string>& names,
                     double deadband);
static int command_add_tag(const std::vector<std::string>& args);
static int command_add_tags(const std::vector<std::string>& args);
static int command_set_deadband(const std::vector<std::string>& args);
static int command_add_alarm(const std::vector<std::string>& args);
static int command_keep(const std::vector<std::string>& args);
static int command_remove(const std::vector<std::string>& args);
static int command_list(const std::vector<std::string>& args);
static int command_browse(const std::vector<std::string>& args);
static void print_status(Logger& logger);
static int command_run(const std::vector<std::string>& args);
static int command_status(const std::vector<std::string>& args);
static int command_values(const std::vector<std::string>& args);
static int command_history(const std::vector<std::string>& args);
static int command_alarms(const std::vector<std::string>& args);
static int usage();
static int fail_store();
static bool say_store_error();
static bool open_file(const std::string& path, StoreUse use, Store& store, Config& config);
static int find_plc(const Config& config, const std::string& name);
static int find_group(const Config& config, int plc, const std::string& name);
static bool read_number(const std::string& text, double& number);
static bool read_whole(const std::string& text, int least, int& number);
static bool read_condition(const std::vector<std::string>& args, size_t& at, Alarm& alarm);
static bool good_name(const std::string& name);
static bool good_address(const std::string& address);
static bool read_names(const std::string& path, std::vector<std::string>& names);
static void stop_freezing();
static std::string time_text(int64_t time_ms);
static std::string keep_text(int days);
static BOOL WINAPI on_console_event(DWORD event);

int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> args;
    for (int i = 1; i < argc; i++)
    {
        args.push_back(utf8_from_wide(argv[i]));
    }
    return run_command(args);
}

static int run_command(const std::vector<std::string>& args)
{
    if (args.size() < 2)
    {
        return usage();
    }
    struct Command
    {
        const char* name;
        int (*run)(const std::vector<std::string>& args);
    };
    static const Command COMMANDS[] = {
        { "create", command_create },       { "add-plc", command_add_plc },
        { "add-group", command_add_group }, { "add-tag", command_add_tag },
        { "add-tags", command_add_tags },   { "set-deadband", command_set_deadband },
        { "add-alarm", command_add_alarm }, { "keep", command_keep },
        { "remove", command_remove },       { "list", command_list },
        { "browse", command_browse },       { "run", command_run },
        { "status", command_status },       { "values", command_values },
        { "history", command_history },     { "alarms", command_alarms },
    };
    for (const Command& command : COMMANDS)
    {
        if (args[0] == command.name)
        {
            return command.run(args);
        }
    }
    return usage();
}

static int command_create(const std::vector<std::string>& args)
{
    if (args.size() != 2)
    {
        return usage();
    }
    if (!store_create(args[1].c_str()))
    {
        return fail_store();
    }
    log_info("'%s' made: next, add-plc", args[1].c_str());
    return 0;
}

static int command_add_plc(const std::vector<std::string>& args)
{
    if (args.size() != 4)
    {
        return usage();
    }
    Store store;
    Config config;
    if (!good_name(args[2]) || !good_address(args[3]) ||
        !open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }
    bool ok = find_plc(config, args[2]) < 0;
    if (!ok)
    {
        log_error("there is a plc '%s' already", args[2].c_str());
    }
    else
    {
        ok = store_add_plc(store, args[2], args[3]) || say_store_error();
        if (ok)
        {
            log_info("plc '%s' at %s added", args[2].c_str(), args[3].c_str());
        }
    }
    store_close(store);
    return ok ? 0 : 1;
}

static int command_add_group(const std::vector<std::string>& args)
{
    int period_ms = 0;
    if (args.size() != 5)
    {
        return usage();
    }
    if (!read_whole(args[4], SHORTEST_PERIOD_MS, period_ms))
    {
        log_error("the period is in milliseconds, %d or more", SHORTEST_PERIOD_MS);
        return 1;
    }
    Store store;
    Config config;
    if (!good_name(args[3]) || !open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }
    int plc = find_plc(config, args[2]);
    bool ok = plc >= 0;
    if (ok && find_group(config, plc, args[3]) >= 0)
    {
        ok = false;
        log_error("plc '%s' has a group '%s' already", args[2].c_str(), args[3].c_str());
    }
    else if (ok)
    {
        ok = store_add_group(store, config, plc, args[3], period_ms) || say_store_error();
        if (ok)
        {
            log_info("group '%s' added, read every %d ms", args[3].c_str(), period_ms);
        }
    }
    else
    {
        log_error("there is no plc '%s'", args[2].c_str());
    }
    store_close(store);
    return ok ? 0 : 1;
}

static int add_names(const std::vector<std::string>& args, const std::vector<std::string>& names,
                     double deadband)
{
    Store store;
    Config config;
    for (const std::string& name : names)
    {
        if (!good_name(name))
        {
            return 1;
        }
    }
    if (!open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }

    int plc = find_plc(config, args[2]);
    int group = plc < 0 ? -1 : find_group(config, plc, args[3]);
    int skipped = 0;
    bool ok = group >= 0;
    if (!ok)
    {
        log_error("there is no plc '%s' with a group '%s'", args[2].c_str(), args[3].c_str());
    }
    else if (!store_add_tags(store, config, group, names, skipped))
    {
        ok = false;
        fail_store();
    }
    else
    {
        log_info("%d tags added", (int)names.size() - skipped);
        if (skipped > 0)
        {
            log_info("%d skipped: this plc has them already", skipped);
        }
        if (deadband > 0.0)
        {
            ok = store_set_deadband(store, config.plcs[plc].id, names[0], deadband) ||
                 say_store_error();
        }
    }
    store_close(store);
    return ok ? 0 : 1;
}

static int command_add_tag(const std::vector<std::string>& args)
{
    double deadband = 0.0;
    bool with_deadband = args.size() == 7 && args[5] == "--deadband";
    if (args.size() != 5 && !with_deadband)
    {
        return usage();
    }
    if (with_deadband && (!read_number(args[6], deadband) || deadband < 0.0))
    {
        log_error("'%s' is not an amount", args[6].c_str());
        return 1;
    }
    return add_names(args, { args[4] }, deadband);
}

static int command_add_tags(const std::vector<std::string>& args)
{
    if (args.size() != 5)
    {
        return usage();
    }
    std::vector<std::string> names;
    if (!read_names(args[4], names))
    {
        return 1;
    }
    if (names.empty())
    {
        log_error("'%s' holds no names", args[4].c_str());
        return 1;
    }
    return add_names(args, names, 0.0);
}

static int command_set_deadband(const std::vector<std::string>& args)
{
    double amount = 0.0;
    if (args.size() != 5)
    {
        return usage();
    }
    if (!read_number(args[4], amount) || amount < 0.0)
    {
        log_error("'%s' is not an amount", args[4].c_str());
        return 1;
    }
    Store store;
    Config config;
    if (!open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }
    int plc = find_plc(config, args[2]);
    bool ok = plc >= 0;
    if (ok)
    {
        ok = store_set_deadband(store, config.plcs[plc].id, args[3], amount) || say_store_error();
        if (ok && amount > 0.0)
        {
            log_info("changes of less than %g in '%s' are not logged now", amount,
                     args[3].c_str());
        }
        else if (ok)
        {
            log_info("every change in '%s' is logged now", args[3].c_str());
        }
    }
    else
    {
        log_error("there is no plc '%s'", args[2].c_str());
    }
    store_close(store);
    return ok ? 0 : 1;
}

static int command_add_alarm(const std::vector<std::string>& args)
{
    Alarm alarm;
    size_t at = 4;
    if (args.size() < 5 || !read_condition(args, at, alarm))
    {
        return usage();
    }
    for (; at + 1 < args.size(); at += 2)
    {
        const std::string& option = args[at];
        const std::string& value = args[at + 1];
        bool ok = true;
        if (option == "--message")
        {
            alarm.message = value;
        }
        else if (option == "--deadband")
        {
            ok = read_number(value, alarm.deadband) && alarm.deadband >= 0.0;
        }
        else if (option == "--delay")
        {
            ok = read_whole(value, 0, alarm.delay_ms);
        }
        else if (option == "--severity")
        {
            ok = value == "low" || value == "medium" || value == "high";
            alarm.severity = value == "low"    ? Severity::LOW
                             : value == "high" ? Severity::HIGH
                                               : Severity::MEDIUM;
        }
        else
        {
            return usage();
        }
        if (!ok)
        {
            log_error("'%s' is not right for %s", value.c_str(), option.c_str());
            return 1;
        }
    }
    if (at != args.size())
    {
        return usage();
    }
    if (alarm.kind == AlarmKind::OUTSIDE &&
        alarm.low + alarm.deadband > alarm.high - alarm.deadband)
    {
        log_error("with these limits and deadband the alarm could never end");
        return 1;
    }

    Store store;
    Config config;
    if (!open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }
    alarm.name = args[3];
    int plc = find_plc(config, args[2]);
    int64_t id = 0;
    bool ok = plc >= 0;
    if (!ok)
    {
        log_error("there is no plc '%s'", args[2].c_str());
    }
    else if (!store_add_alarm(store, config.plcs[plc].id, alarm, id))
    {
        ok = false;
        fail_store();
    }
    else
    {
        log_info("alarm %lld added", (long long)id);
    }
    store_close(store);
    return ok ? 0 : 1;
}

// Only sets how long. A running logger does the deleting.
static int command_keep(const std::vector<std::string>& args)
{
    int days = 0;
    bool yes = args.size() == 4 && args[3] == "--yes";
    if (args.size() != 3 && !yes)
    {
        return usage();
    }
    if (args[2] != "forever" && (!read_whole(args[2], 1, days) || days > MAX_KEEP_DAYS))
    {
        log_error("keep for how long? A number of days from 1 to %d, or forever", MAX_KEEP_DAYS);
        return 1;
    }
    Store store;
    Config config;
    if (!open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }

    bool shorter = days > 0 && (config.keep_days == 0 || days < config.keep_days);
    bool ok = true;
    if (shorter && !yes)
    {
        StoreOld old;
        int64_t before_ms = plc_wall_ms() - days * DAY_MS;
        ok = store_count_old(store, before_ms, old) || say_store_error();
        if (ok && old.values + old.alarms + old.states > 0)
        {
            log_error(
                "nothing is changed yet. Keeping %d days deletes what is from before %s: %lld "
                "of %lld values, %lld alarms and %lld PLC states, for good, when the logger "
                "runs next. Add --yes to do it",
                days, time_text(before_ms).c_str(), (long long)old.values,
                (long long)old.all_values, (long long)old.alarms, (long long)old.states);
            ok = false;
        }
    }
    if (ok)
    {
        ok = store_set_keep(store, days) || say_store_error();
    }
    if (ok)
    {
        log_info("%s", keep_text(days).c_str());
    }
    store_close(store);
    return ok ? 0 : 1;
}

static int command_remove(const std::vector<std::string>& args)
{
    if (args.size() < 4)
    {
        return usage();
    }
    const std::string& what = args[2];
    bool right = (what == "plc" && (args.size() == 4 || args.size() == 5)) ||
                 (what == "alarm" && args.size() == 4) ||
                 ((what == "group" || what == "tag") && args.size() == 5);
    if (!right)
    {
        return usage();
    }

    Store store;
    Config config;
    if (!open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }
    int64_t now_ms = plc_wall_ms();
    bool found = false;
    bool ok = false;
    int plc = what == "alarm" ? -1 : find_plc(config, args[3]);
    if (what == "plc" && plc >= 0)
    {
        found = true;
        if (args.size() == 5 && args[4] == "--with-history")
        {
            ok = store_remove_plc(store, config.plcs[plc].id) || say_store_error();
        }
        else
        {
            log_error("this deletes everything logged from '%s' too: add --with-history to do it",
                      args[3].c_str());
        }
    }
    else if (what == "group" && plc >= 0 && find_group(config, plc, args[4]) >= 0)
    {
        found = true;
        int group = find_group(config, plc, args[4]);
        ok = store_remove_group(store, config.groups[group].id) || say_store_error();
    }
    else if (what == "tag" && plc >= 0)
    {
        for (const ConfigTag& tag : config.tags)
        {
            if (config.groups[tag.group].plc == plc &&
                decide_fold(tag.name) == decide_fold(args[4]))
            {
                found = true;
                ok = store_remove_tag(store, tag.id) || say_store_error();
            }
        }
    }
    else if (what == "alarm")
    {
        for (const Alarm& alarm : config.alarms)
        {
            if (std::to_string(alarm.id) == args[3])
            {
                found = true;
                ok = store_remove_alarm(store, alarm.id, now_ms) || say_store_error();
            }
        }
    }
    if (!found)
    {
        log_error("there is no such %s", what.c_str());
    }
    else if (ok)
    {
        ok = store_end_unwatched_alarms(store, now_ms) || say_store_error();
        log_info("%s removed", what.c_str());
    }
    store_close(store);
    return ok ? 0 : 1;
}

static int command_list(const std::vector<std::string>& args)
{
    Store store;
    Config config;
    if (args.size() != 2)
    {
        return usage();
    }
    if (!open_file(args[1], StoreUse::READ, store, config))
    {
        return 1;
    }
    log_output("%s", keep_text(config.keep_days).c_str());
    for (size_t p = 0; p < config.plcs.size(); p++)
    {
        log_output("plc %s at %s", config.plcs[p].name.c_str(), config.plcs[p].address.c_str());
        for (size_t g = 0; g < config.groups.size(); g++)
        {
            if (config.groups[g].plc != (int)p)
            {
                continue;
            }
            log_output("  group %s every %d ms", config.groups[g].name.c_str(),
                       config.groups[g].period_ms);
            for (const ConfigTag& tag : config.tags)
            {
                if (tag.group == (int)g)
                {
                    log_output("    %s", tag.name.c_str());
                }
            }
        }
        for (const ConfigDeadband& deadband : config.deadbands)
        {
            if (deadband.plc == (int)p)
            {
                log_output("  deadband %s %g", deadband.name.c_str(), deadband.amount);
            }
        }
        for (const Alarm& alarm : config.alarms)
        {
            if (alarm.plc == (int)p)
            {
                log_output("  alarm %lld: %s %s, %s, deadband %g, delay %d ms  %s",
                           (long long)alarm.id, alarm.name.c_str(),
                           decide_condition_text(alarm).c_str(),
                           decide_severity_name(alarm.severity), alarm.deadband, alarm.delay_ms,
                           alarm.message.c_str());
            }
        }
    }
    store_close(store);
    return 0;
}

static int command_browse(const std::vector<std::string>& args)
{
    Store store;
    Config config;
    if (args.size() != 3)
    {
        return usage();
    }
    if (!open_file(args[1], StoreUse::READ, store, config))
    {
        return 1;
    }
    store_close(store);
    int index = find_plc(config, args[2]);
    if (index < 0)
    {
        log_error("there is no plc '%s'", args[2].c_str());
        return 1;
    }

    std::vector<BulkListed> listed;
    std::string error;
    if (!bulk_list(config.plcs[index].address.c_str(), listed, error))
    {
        log_error("%s", error.c_str());
        return 1;
    }
    int udts = 0;
    for (const BulkListed& tag : listed)
    {
        std::string size;
        for (int dimension : tag.dimensions)
        {
            size += dimension > 0 ? (size.empty() ? "[" : ",") + std::to_string(dimension) : "";
        }
        size += size.empty() ? "" : "]";
        log_output("%s\t%s%s%s", tag.name.c_str(), tag.is_udt ? "UDT " : "", tag.type.c_str(),
                   size.c_str());
        udts += tag.is_udt ? 1 : 0;
    }
    log_info("%d tags, %d of them UDTs. add-tags takes this list as it is", (int)listed.size(),
             udts);
    return 0;
}

static void print_status(Logger& logger)
{
    log_info("%d of %d PLCs, %d values watched, %lld read and %lld logged in the last minute, "
             "longest pass %d ms, longest write %d ms",
             logger_plcs_up(logger), (int)logger.plcs.size(), logger_points_watched(logger),
             (long long)logger.counts.reads, (long long)logger.counts.changes,
             logger.counts.longest_pass_ms, logger.counts.longest_write_ms);
    logger.counts = LoggerCounts();
}

static int command_run(const std::vector<std::string>& args)
{
    int seconds = 0;
    bool limited = args.size() == 4 && args[2] == "--for" && read_whole(args[3], 1, seconds);
    if (args.size() != 2 && !limited)
    {
        return usage();
    }
    SetConsoleCtrlHandler(on_console_event, TRUE);

    static Logger logger;
    int64_t start_ms = plc_monotonic_ms();
    if (!logger_start(logger, args[1].c_str()))
    {
        InterlockedExchange(&stopped, 1);
        return fail_store();
    }
    log_open_file((args[1] + ".log").c_str());
    if (logger.config.tags.empty())
    {
        log_error("there are no tags to log yet: see add-plc, add-group and add-tag");
        logger_stop(logger);
        InterlockedExchange(&stopped, 1);
        return 1;
    }
    log_info("logging %d tags of %d PLCs to %s, ready in %d ms. Ctrl+C to stop",
             (int)logger.config.tags.size(), (int)logger.config.plcs.size(), args[1].c_str(),
             (int)(plc_monotonic_ms() - start_ms));

    stop_freezing();
    timeBeginPeriod(1);
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED); // the computer stays awake
    int64_t end_ms = limited ? start_ms + seconds * 1000LL : INT64_MAX;
    int64_t status_ms = start_ms + STATUS_EVERY_MS;
    while (!stopping && plc_monotonic_ms() < end_ms)
    {
        logger_tick(logger);
        if (plc_monotonic_ms() >= status_ms)
        {
            print_status(logger);
            status_ms += STATUS_EVERY_MS;
        }
        logger_wait(logger);
    }
    timeEndPeriod(1);

    print_status(logger);
    bool written = logger_stop(logger);
    if (written)
    {
        log_info("stopped");
    }
    else
    {
        log_error("stopped, but %d rows could not be written", (int)logger_waiting_rows(logger));
    }
    InterlockedExchange(&stopped, 1);
    return written ? 0 : 1;
}

static int command_status(const std::vector<std::string>& args)
{
    Store store;
    Config config;
    int64_t alive_ms = 0;
    if (args.size() != 2)
    {
        return usage();
    }
    bool running = store_is_running(args[1].c_str());
    if (!open_file(args[1], StoreUse::READ, store, config))
    {
        return 1;
    }
    store_last_alive(store, alive_ms);
    log_output("%s", running    ? "a logger is running"
                     : alive_ms ? ("not running, last ran until " + time_text(alive_ms)).c_str()
                                : "never ran");
    log_output("%s", keep_text(config.keep_days).c_str());
    for (size_t p = 0; p < config.plcs.size(); p++)
    {
        PlcNow now;
        store_plc_now(store, config.plcs[p].id, now);
        const char* mode = now.mode == BulkMode::PROGRAM   ? ", IN PROGRAM MODE"
                           : now.mode == BulkMode::FAULTED ? ", FAULTED"
                           : now.mode == BulkMode::RUN     ? ", run mode"
                                                           : "";
        const char* name = config.plcs[p].name.c_str();
        if (!now.known)
        {
            log_output("plc %s: never reached", name);
        }
        else if (now.up)
        {
            log_output("plc %s: read%s since %s, %d%% busy", name, mode,
                       time_text(now.since_ms).c_str(), now.busy_percent);
        }
        else
        {
            log_output("plc %s: NOT REACHABLE since %s: %s", name, time_text(now.since_ms).c_str(),
                       now.error.c_str());
        }
        for (const ConfigTag& tag : config.tags)
        {
            if (config.groups[tag.group].plc == (int)p && !tag.error.empty())
            {
                log_output("  %s: %s", tag.name.c_str(), tag.error.c_str());
            }
        }
        for (const Alarm& alarm : config.alarms)
        {
            if (alarm.plc == (int)p && !alarm.problem.empty())
            {
                log_output("  alarm %lld on %s DOES NOTHING: %s", (long long)alarm.id,
                           alarm.name.c_str(), alarm.problem.c_str());
            }
        }
        for (const ConfigDeadband& deadband : config.deadbands)
        {
            if (deadband.plc == (int)p && !deadband.problem.empty())
            {
                log_output("  deadband on %s DOES NOTHING: %s", deadband.name.c_str(),
                           deadband.problem.c_str());
            }
        }
    }
    store_close(store);
    return 0;
}

static int command_values(const std::vector<std::string>& args)
{
    Store store;
    Config config;
    std::vector<Point> points;
    if (args.size() != 2 && args.size() != 3)
    {
        return usage();
    }
    if (!open_file(args[1], StoreUse::READ, store, config))
    {
        return 1;
    }
    int only = args.size() == 3 ? find_plc(config, args[2]) : -1;
    if (args.size() == 3 && only < 0)
    {
        log_error("there is no plc '%s'", args[2].c_str());
        store_close(store);
        return 1;
    }
    bool ok = store_load_points(store, config, points) || say_store_error();
    for (const Point& point : points)
    {
        const std::string& plc = config.plcs[point.plc].name;
        if (point.have_last && (only < 0 || point.plc == only))
        {
            log_output("%s  %s  %s = %s", time_text(point.last_ms).c_str(), plc.c_str(),
                       point.name.c_str(), decide_value_text(point.last).c_str());
        }
    }
    store_close(store);
    return ok ? 0 : 1;
}

static int command_history(const std::vector<std::string>& args)
{
    Store store;
    Config config;
    std::vector<Point> points;
    std::vector<HistoryRow> rows;
    int count = DEFAULT_ROWS;
    bool with_count = args.size() == 6 && args[4] == "--last" && read_whole(args[5], 1, count);
    if (args.size() != 4 && !with_count)
    {
        return usage();
    }
    if (!open_file(args[1], StoreUse::READ, store, config))
    {
        return 1;
    }
    bool ok = store_load_points(store, config, points) || say_store_error();
    bool found = false;
    for (const Point& point : points)
    {
        if (point.plc != find_plc(config, args[2]) ||
            decide_fold(point.name) != decide_fold(args[3]))
        {
            continue;
        }
        found = true;
        ok = store_history(store, point, count, rows) || say_store_error();
        for (const HistoryRow& row : rows)
        {
            log_output("%s  %s", time_text(row.time_ms).c_str(),
                       decide_value_text(row.value).c_str());
        }
    }
    if (ok && !found)
    {
        log_error("nothing was logged for '%s' on plc '%s'", args[3].c_str(), args[2].c_str());
    }
    store_close(store);
    return ok && found ? 0 : 1;
}

static int command_alarms(const std::vector<std::string>& args)
{
    Store store;
    Config config;
    std::vector<AlarmRow> rows;
    bool only_on = false;
    int count = 0;
    for (size_t i = 2; i < args.size(); i++)
    {
        if (args[i] == "--on")
        {
            only_on = true;
        }
        else if (args[i] == "--last" && i + 1 < args.size() && read_whole(args[i + 1], 1, count))
        {
            i++;
        }
        else
        {
            return usage();
        }
    }
    if (!open_file(args[1], StoreUse::READ, store, config))
    {
        return 1;
    }
    // Those that are on are shown all, unless asked otherwise. One more is read than is shown, to
    // know whether there are more.
    int shown = count > 0 ? count : only_on ? INT_MAX - 1 : DEFAULT_ROWS;
    bool ok = store_alarm_rows(store, shown + 1, only_on, rows) || say_store_error();
    if ((int)rows.size() > shown)
    {
        rows.erase(rows.begin());
        log_info("only the last %d are shown: --last <n> for more", shown);
    }
    for (const AlarmRow& row : rows)
    {
        std::string end = row.alarm.on ? "STILL ON" : "to " + time_text(row.ended_ms);
        log_output("%s %s%s  %-6s  %s %s = %s (%s)  %s", time_text(row.alarm.began_ms).c_str(),
                   end.c_str(), row.alarm.on || row.end_seen ? "" : " at the latest",
                   decide_severity_name(row.alarm.severity), row.plc.c_str(),
                   row.alarm.name.c_str(), decide_value_text(row.value).c_str(),
                   decide_condition_text(row.alarm).c_str(), row.alarm.message.c_str());
    }
    store_close(store);
    return ok ? 0 : 1;
}

static int usage()
{
    log_output("%s", USAGE);
    return 1;
}

static int fail_store()
{
    log_error("%s", store_error());
    return 1;
}

static bool say_store_error()
{
    fail_store();
    return false;
}

static bool open_file(const std::string& path, StoreUse use, Store& store, Config& config)
{
    if (!store_open(store, path.c_str(), use))
    {
        fail_store();
        return false;
    }
    if (!store_load_config(store, config))
    {
        fail_store();
        store_close(store);
        return false;
    }
    return true;
}

static int find_plc(const Config& config, const std::string& name)
{
    for (size_t i = 0; i < config.plcs.size(); i++)
    {
        if (decide_fold(config.plcs[i].name) == decide_fold(name))
        {
            return (int)i;
        }
    }
    return -1;
}

static int find_group(const Config& config, int plc, const std::string& name)
{
    for (size_t i = 0; i < config.groups.size(); i++)
    {
        if (config.groups[i].plc == plc && decide_fold(config.groups[i].name) == decide_fold(name))
        {
            return (int)i;
        }
    }
    return -1;
}

static bool read_number(const std::string& text, double& number)
{
    char* end = nullptr;
    number = strtod(text.c_str(), &end);
    return end != text.c_str() && *end == 0 && isfinite(number);
}

static bool read_whole(const std::string& text, int least, int& number)
{
    double value = 0.0;
    if (!read_number(text, value) || value != floor(value) || value < least || value > INT_MAX)
    {
        return false;
    }
    number = (int)value;
    return true;
}

// "true", "above 80", "outside 2 8". Moves at past it.
static bool read_condition(const std::vector<std::string>& args, size_t& at, Alarm& alarm)
{
    const std::string& word = args[at++];
    if (word == "true" || word == "false")
    {
        alarm.kind = word == "true" ? AlarmKind::ON_TRUE : AlarmKind::ON_FALSE;
        return true;
    }
    if (at >= args.size())
    {
        return false;
    }
    if (word == "above")
    {
        alarm.kind = AlarmKind::ABOVE;
        return read_number(args[at++], alarm.high);
    }
    if (word == "below")
    {
        alarm.kind = AlarmKind::BELOW;
        return read_number(args[at++], alarm.low);
    }
    if (word == "outside" && at + 1 < args.size())
    {
        alarm.kind = AlarmKind::OUTSIDE;
        bool ok = read_number(args[at], alarm.low) && read_number(args[at + 1], alarm.high);
        at += 2;
        return ok && alarm.low <= alarm.high;
    }
    return false;
}

static bool good_name(const std::string& name)
{
    if (name.empty() || name.size() >= MAX_NAME)
    {
        log_error("a name must have between 1 and %d characters", MAX_NAME - 1);
        return false;
    }
    for (char c : name)
    {
        if ((unsigned char)c < ' ' || c == 0x7F)
        {
            log_error("a name can't have control characters in it");
            return false;
        }
    }
    return true;
}

static bool good_address(const std::string& address)
{
    char ip[MAX_ADDRESS];
    unsigned char route[MAX_ADDRESS];
    in_addr parsed;
    if (address.size() >= MAX_ADDRESS ||
        abcip_parse_address(address.c_str(), ip, sizeof(ip), route, sizeof(route)) < 0)
    {
        log_error("%s",
                  address.size() >= MAX_ADDRESS ? "the address is too long" : plc_last_error());
        return false;
    }
    if (inet_pton(AF_INET, ip, &parsed) != 1)
    {
        log_error(
            "'%s' is no address: it must be like 192.168.1.10, or 192.168.1.10/1/3 for slot 3",
            address.c_str());
        return false;
    }
    return true;
}

// One name a line, and what follows a tab is not part of it. UTF-8, or UTF-16 with its mark, which
// is what PowerShell's > writes.
static bool read_names(const std::string& path, std::vector<std::string>& names)
{
    FILE* file = _wfopen(utf8_to_wide(path.c_str()).c_str(), L"rb");
    if (file == nullptr)
    {
        log_error("can't open '%s'", path.c_str());
        return false;
    }
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    bool ok = size >= 0 && size <= MAX_NAMES_FILE;
    std::string text(ok ? (size_t)size : 0, '\0');
    ok = ok && fread(text.data(), 1, text.size(), file) == text.size();
    fclose(file);
    if (!ok)
    {
        log_error("can't read '%s'", path.c_str());
        return false;
    }

    bool little = text.compare(0, 2, "\xFF\xFE") == 0;
    bool big = text.compare(0, 2, "\xFE\xFF") == 0;
    if (little || big)
    {
        std::wstring wide;
        for (size_t i = 2; i + 1 < text.size(); i += 2)
        {
            unsigned char first = (unsigned char)text[i];
            unsigned char second = (unsigned char)text[i + 1];
            wide += (wchar_t)(little ? first | second << 8 : first << 8 | second);
        }
        text = utf8_from_wide(wide.c_str());
    }
    else if (text.compare(0, 3, "\xEF\xBB\xBF") == 0)
    {
        text.erase(0, 3);
    }

    size_t at = 0;
    while (at < text.size())
    {
        size_t end = std::min(text.find_first_of("\r\n", at), text.size());
        std::string name = text.substr(at, std::min(text.find('\t', at), end) - at);
        name.erase(0, name.find_first_not_of(' '));
        name.erase(name.find_last_not_of(' ') + 1);
        if (!name.empty())
        {
            names.push_back(name);
        }
        at = end + 1;
    }
    return true;
}

// Clicking in a console window selects text, and everything that prints then stands still until a
// key is pressed. A logger must not.
static void stop_freezing()
{
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(input, &mode))
    {
        SetConsoleMode(input, (mode & ~ENABLE_QUICK_EDIT_MODE) | ENABLE_EXTENDED_FLAGS);
    }
}

static std::string keep_text(int days)
{
    return days == 0   ? "values are kept for ever"
           : days == 1 ? "values are kept for 1 day"
                       : "values are kept for " + std::to_string(days) + " days";
}

// Local time, to the millisecond.
static std::string time_text(int64_t time_ms)
{
    constexpr int64_t TICKS_PER_MS = 10000;
    constexpr int64_t UNIX_START_MS = 11644473600000; // after 1601
    uint64_t ticks = (uint64_t)((time_ms + UNIX_START_MS) * TICKS_PER_MS);
    FILETIME file_time = { (DWORD)ticks, (DWORD)(ticks >> 32) };
    SYSTEMTIME utc;
    SYSTEMTIME local;
    FileTimeToSystemTime(&file_time, &utc);
    SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local);
    char text[40];
    snprintf(text, sizeof(text), "%04d-%02d-%02d %02d:%02d:%02d.%03d", local.wYear, local.wMonth,
             local.wDay, local.wHour, local.wMinute, local.wSecond, local.wMilliseconds);
    return text;
}

// Windows calls this on a thread of its own. When the console closes, the program is ended as soon
// as this returns, so it waits for the logger to finish writing.
static BOOL WINAPI on_console_event(DWORD event)
{
    InterlockedExchange(&stopping, 1);
    if (event == CTRL_CLOSE_EVENT || event == CTRL_LOGOFF_EVENT || event == CTRL_SHUTDOWN_EVENT)
    {
        for (int waited = 0; !stopped && waited < CLOSE_WAIT_MS; waited += 50)
        {
            Sleep(50);
        }
    }
    return TRUE;
}
