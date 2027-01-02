// datalogger.exe: polls PLCs, writes what changed to a SQLite file, and raises alarms. Design in
// docs/datalogger-design.md. Run it without arguments for the commands.

#include "abcip.hpp"
#include "decide.hpp"
#include "list_file.hpp"
#include "log.hpp"
#include "logger.hpp"
#include "serve.hpp"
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
#include <time.h>

#include <algorithm>
#include <string>
#include <vector>

constexpr int STATUS_EVERY_MS = 60000;
constexpr int SHORTEST_PERIOD_MS = 10;
constexpr int DEFAULT_ROWS = 50;
constexpr int MAX_KEEP_DAYS = 36500;
constexpr int64_t DAY_MS = 86400000;
constexpr int CLOSE_WAIT_MS = 4500;    // Windows ends the program 5 s after its console closes
constexpr int MAX_ERRORS_SHOWN = 50;   // lines of a list
constexpr int MAX_PROBLEMS_SHOWN = 10; // of a PLC in status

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
    "       name:      Tag, Pump1.Speed, or a bit of an integer: Faults[12].3\n"
    "       options:   --severity <name>   --title <text>   --description <text>\n"
    "                  --deadband <amount>   --delay <ms>\n"
    "  datalogger add-alarms <file> <plc> <csv file>         a list: "
    "name,condition,severity,title,description;\n"
    "                                                        loaded again it changes those there\n"
    "  datalogger keep <file> <days>|forever [--yes]         how long values are kept\n"
    "  datalogger keep <file> alarms <days>|forever [--yes]  how long alarms that are over are\n"
    "  datalogger keep <file> <plc> <name> <days>|forever|default [--yes]\n"
    "                                                        for a tag, or part of one\n"
    "  datalogger serve <file> <port>|off [--address <ip>]   screens connect there while it runs;\n"
    "                                                        no password. This computer only,\n"
    "                                                        unless one of its addresses is given\n"
    "  datalogger save-live <file> <seconds>                 how often the file gets how everything\n"
    "                                                        is now; 0 with every write\n"
    "  datalogger set-history <file> <plc> <name> on|off|auto\n"
    "                                                        auto: none for a value with an "
    "on/off\n"
    "                                                        alarm on it, since that says when\n"
    "  datalogger remove <file> plc <plc> --with-history\n"
    "  datalogger remove <file> group <plc> <group>          what was logged stays\n"
    "  datalogger remove <file> tag <plc> <tag>\n"
    "  datalogger remove <file> alarm <number>               what it recorded stays\n"
    "  datalogger severities <file>                          the severities alarms can have\n"
    "  datalogger set-severity <file> <name> <#RRGGBB> [--name <new name>]\n"
    "                                                        adds one, or changes it\n"
    "  datalogger remove <file> severity <name>              not while an alarm has it\n"
    "  datalogger list <file> [--all]                        what is set up\n"
    "  datalogger browse <file> <plc>                        the PLC's tags, and what each is\n"
    "\n"
    "  datalogger run <file> [--for <seconds>]               until Ctrl+C\n"
    "\n"
    "  datalogger status <file> [--all]                      PLCs and tags that can't be read\n"
    "  datalogger values <file> [<plc>]                      the last value of everything\n"
    "  datalogger history <file> <plc> <name> [--last <n>]\n"
    "  datalogger count <file> <plc> <name> <from> <to>      how far a counter went up between "
    "two\n"
    "                                                        times, as \"2027-01-31 06:00\"\n"
    "  datalogger alarms <file> [--history] [--last <n>]     those that are on, or past ones";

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
static int command_set_history(const std::vector<std::string>& args);
static int command_set_deadband(const std::vector<std::string>& args);
static int command_add_alarm(const std::vector<std::string>& args);
static int command_add_alarms(const std::vector<std::string>& args);
static int command_severities(const std::vector<std::string>& args);
static int command_set_severity(const std::vector<std::string>& args);
static int command_keep(const std::vector<std::string>& args);
static int command_remove(const std::vector<std::string>& args);
static int command_list(const std::vector<std::string>& args);
static int command_browse(const std::vector<std::string>& args);
static void print_status(Logger& logger);
static int command_serve(const std::vector<std::string>& args);
static int command_save_live(const std::vector<std::string>& args);
static int command_run(const std::vector<std::string>& args);
static int command_status(const std::vector<std::string>& args);
static int command_values(const std::vector<std::string>& args);
static void say_saved_seldom(Store& store);
static int command_history(const std::vector<std::string>& args);
static int command_count(const std::vector<std::string>& args);
static int command_alarms(const std::vector<std::string>& args);
static int usage();
static int fail_store();
static bool say_store_error();
static bool open_file(const std::string& path, StoreUse use, Store& store, Config& config);
static int find_plc(const Config& config, const std::string& name);
static int find_group(const Config& config, int plc, const std::string& name);
static bool read_whole(const std::string& text, int least, int& number);
static std::string on_text(const std::vector<AlarmCount>& counts);
static bool good_name(const std::string& name);
static bool good_address(const std::string& address);
static void stop_freezing();
static std::string time_text(int64_t time_ms);
static std::string days_text(int days);
static const char* why_no_history(const Config& config, const Point& point);
static std::string keep_text(const Config& config);
static bool is_shorter(int days, int than);
static bool nothing_is_lost(Store& store, const Config& config, const Config& changed,
                            const std::vector<Point>& points);
static bool read_time(const std::string& text, int64_t& time_ms);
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
        { "create", command_create },
        { "add-plc", command_add_plc },
        { "add-group", command_add_group },
        { "add-tag", command_add_tag },
        { "add-tags", command_add_tags },
        { "set-deadband", command_set_deadband },
        { "set-history", command_set_history },
        { "add-alarm", command_add_alarm },
        { "add-alarms", command_add_alarms },
        { "severities", command_severities },
        { "set-severity", command_set_severity },
        { "keep", command_keep },
        { "remove", command_remove },
        { "list", command_list },
        { "browse", command_browse },
        { "serve", command_serve },
        { "save-live", command_save_live },
        { "run", command_run },
        { "status", command_status },
        { "values", command_values },
        { "history", command_history },
        { "count", command_count },
        { "alarms", command_alarms },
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
    if (with_deadband && (!list_number(args[6], deadband) || deadband < 0.0))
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
    std::string text;
    if (!list_read(args[4], text))
    {
        return 1;
    }
    std::vector<std::string> names = list_names(text);
    if (names.empty())
    {
        log_error("'%s' holds no names", args[4].c_str());
        return 1;
    }
    return add_names(args, names, 0.0);
}

static int command_set_history(const std::vector<std::string>& args)
{
    int history = args.size() != 5    ? -2
                  : args[4] == "on"   ? 1
                  : args[4] == "off"  ? 0
                  : args[4] == "auto" ? -1
                                      : -2;
    if (history < -1)
    {
        return usage();
    }
    Store store;
    Config config;
    if (!good_name(args[3]) || !open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }
    int plc = find_plc(config, args[2]);
    bool ok = plc >= 0;
    if (ok)
    {
        ok = store_set_history(store, config.plcs[plc].id, args[3], history) || say_store_error();
    }
    else
    {
        log_error("there is no plc '%s'", args[2].c_str());
    }
    if (ok)
    {
        log_info(history == 1   ? "'%s' has a history from now on"
                 : history == 0 ? "'%s' has no history from now on; what there is stays"
                                : "'%s' has a history, unless an on/off alarm is on it",
                 args[3].c_str());
    }
    store_close(store);
    return ok ? 0 : 1;
}

static int command_set_deadband(const std::vector<std::string>& args)
{
    double amount = 0.0;
    if (args.size() != 5)
    {
        return usage();
    }
    if (!list_number(args[4], amount) || amount < 0.0)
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
            std::unordered_map<std::string, int> others;
            for (size_t i = 0; i < config.deadbands.size(); i++)
            {
                const ConfigDeadband& deadband = config.deadbands[i];
                if (deadband.plc == plc && decide_fold(deadband.name) != decide_fold(args[3]))
                {
                    others[decide_fold(deadband.name)] = (int)i;
                }
            }
            int above = decide_longest_part(others, decide_fold(args[3]));
            if (above < 0)
            {
                log_info("every change in '%s' is logged now", args[3].c_str());
            }
            else
            {
                log_info("'%s' has none of its own now. That of '%s', %g, goes for it",
                         args[3].c_str(), config.deadbands[above].name.c_str(),
                         config.deadbands[above].amount);
            }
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
    std::string severity;
    size_t at = 4;
    if (args.size() < 5 || !list_condition(args, at, alarm))
    {
        return usage();
    }
    for (; at + 1 < args.size(); at += 2)
    {
        const std::string& option = args[at];
        const std::string& value = args[at + 1];
        bool ok = true;
        if (option == "--title")
        {
            alarm.title = value;
        }
        else if (option == "--description")
        {
            alarm.description = value;
        }
        else if (option == "--deadband")
        {
            ok = list_number(value, alarm.deadband) && alarm.deadband >= 0.0;
        }
        else if (option == "--delay")
        {
            ok = read_whole(value, 0, alarm.delay_ms);
        }
        else if (option == "--severity")
        {
            severity = value;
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
    if (!good_name(args[3]))
    {
        return 1;
    }
    decide_split_bit(args[3], alarm.name, alarm.bit);
    std::string fault = decide_alarm_fault(alarm);
    if (!fault.empty())
    {
        log_error("%s", fault.c_str());
        return 1;
    }

    Store store;
    Config config;
    if (!open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }
    int plc = find_plc(config, args[2]);
    int64_t id = 0;
    alarm.severity_id = store_default_severity(config);
    bool ok = plc >= 0;
    if (!ok)
    {
        log_error("there is no plc '%s'", args[2].c_str());
    }
    else if (!severity.empty() && !list_severity(severity, config.severities, alarm.severity_id))
    {
        ok = false;
        log_error("there is no severity '%s': see severities", severity.c_str());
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

static int command_add_alarms(const std::vector<std::string>& args)
{
    if (args.size() != 4)
    {
        return usage();
    }
    std::string text;
    if (!list_read(args[3], text))
    {
        return 1;
    }
    Store store;
    Config config;
    if (!open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }
    std::vector<std::string> errors;
    std::vector<Alarm> alarms = list_alarms(text, config.severities, errors);
    for (size_t i = 0; i < errors.size() && i < MAX_ERRORS_SHOWN; i++)
    {
        log_error("%s", errors[i].c_str());
    }
    if (!errors.empty())
    {
        log_error("nothing is loaded: %d lines of '%s' are wrong%s", (int)errors.size(),
                  args[3].c_str(),
                  errors.size() > MAX_ERRORS_SHOWN ? ", the first 50 of them above" : "");
        store_close(store);
        return 1;
    }
    int plc = find_plc(config, args[2]);
    int added = 0;
    int changed = 0;
    bool ok = plc >= 0;
    if (!ok)
    {
        log_error("there is no plc '%s'", args[2].c_str());
    }
    else if (!store_add_alarms(store, config, plc, alarms, plc_wall_ms(), added, changed))
    {
        ok = false;
        fail_store();
    }
    else
    {
        log_info("%d alarms: %d added, %d changed, %d as they were", (int)alarms.size(), added,
                 changed, (int)alarms.size() - added - changed);
    }
    store_close(store);
    return ok ? 0 : 1;
}

static int command_severities(const std::vector<std::string>& args)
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
    for (const AlarmSeverity& severity : config.severities)
    {
        int alarms = 0;
        for (const Alarm& alarm : config.alarms)
        {
            alarms += alarm.severity_id == severity.id ? 1 : 0;
        }
        log_output("%s %s, %d alarms", severity.color.c_str(), severity.name.c_str(), alarms);
    }
    store_close(store);
    return 0;
}

static int command_set_severity(const std::vector<std::string>& args)
{
    bool rename = args.size() == 6 && args[4] == "--name";
    if (args.size() != 4 && !rename)
    {
        return usage();
    }
    if (!decide_is_color(args[3]))
    {
        log_error("'%s' is no color: it must be like #FF8000", args[3].c_str());
        return 1;
    }
    AlarmSeverity severity;
    severity.name = rename ? args[5] : args[2];
    severity.color = args[3];
    Store store;
    Config config;
    if (!good_name(severity.name) || !open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }
    int64_t other = 0;
    bool there = list_severity(args[2], config.severities, severity.id);
    bool ok = true;
    if (rename && !there)
    {
        ok = false;
        log_error("there is no severity '%s'", args[2].c_str());
    }
    else if (rename && list_severity(args[5], config.severities, other) && other != severity.id)
    {
        ok = false;
        log_error("there is a severity '%s' already", args[5].c_str());
    }
    else
    {
        ok = store_put_severity(store, severity) || say_store_error();
        log_info("%s", !ok ? "nothing is changed" : there ? "severity changed" : "severity added");
    }
    store_close(store);
    return ok ? 0 : 1;
}

// For the file, for its alarms, or for one name. Only sets how long: a running logger does the
// deleting.
static int command_keep(const std::vector<std::string>& args)
{
    bool yes = args.back() == "--yes";
    size_t count = args.size() - (yes ? 1 : 0);
    bool for_alarms = count == 4 && args[2] == "alarms";
    bool for_name = count == 5;
    int days = 0;
    if (count != 3 && !for_alarms && !for_name)
    {
        return usage();
    }
    const std::string& how_long = args[count - 1];
    if (for_name && how_long == "default")
    {
        days = -1;
    }
    else if (how_long != "forever" && (!read_whole(how_long, 1, days) || days > MAX_KEEP_DAYS))
    {
        log_error("keep for how long? A number of days from 1 to %d, or forever%s", MAX_KEEP_DAYS,
                  for_name ? ", or default" : "");
        return 1;
    }
    Store store;
    Config config;
    std::vector<Point> points;
    if (!open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }
    int plc = for_name ? find_plc(config, args[2]) : 0;
    bool ok = plc >= 0;
    if (!ok)
    {
        log_error("there is no plc '%s'", args[2].c_str());
    }
    ok = ok && (store_load_points(store, config, points) || say_store_error());
    if (ok)
    {
        Config changed = config;
        ConfigHistory history;
        history.plc = plc;
        history.name = args[3 < args.size() ? 3 : 2];
        history.days = days;
        if (for_name)
        {
            for (ConfigHistory& old : changed.histories)
            {
                bool same = old.plc == plc && decide_fold(old.name) == decide_fold(history.name);
                old.days = same ? -1 : old.days;
            }
            changed.histories.push_back(history);
        }
        else
        {
            (for_alarms ? changed.keep_alarm_days : changed.keep_days) = days;
        }
        ok = yes || nothing_is_lost(store, config, changed, points);
    }
    if (ok)
    {
        ok = (for_name     ? store_set_days(store, config.plcs[plc].id, args[3], days)
              : for_alarms ? store_set_keep_alarms(store, days)
                           : store_set_keep(store, days)) ||
             say_store_error();
    }
    if (ok)
    {
        log_info("%s: %s",
                 for_name     ? args[3].c_str()
                 : for_alarms ? "alarms that are over"
                              : "values",
                 days < 0 ? "as the file has it" : days_text(days).c_str());
    }
    store_close(store);
    return ok ? 0 : 1;
}

// Whether the logger would delete more by the changed settings than by the old ones. Says so.
static bool nothing_is_lost(Store& store, const Config& config, const Config& changed,
                            const std::vector<Point>& points)
{
    int64_t now_ms = plc_wall_ms();
    std::vector<int> before = store_days_of(config, points);
    std::vector<int> after = store_days_of(changed, points);
    std::vector<StoreLimit> limits;
    for (size_t i = 0; i < points.size(); i++)
    {
        if (is_shorter(after[i], before[i]))
        {
            limits.push_back({ points[i].id, now_ms - after[i] * DAY_MS });
        }
    }
    bool alarms = is_shorter(changed.keep_alarm_days, config.keep_alarm_days);
    bool states = is_shorter(changed.keep_days, config.keep_days);
    StoreOld old;
    if (!store_count_old(store, limits, alarms ? now_ms - changed.keep_alarm_days * DAY_MS : 0,
                         states ? now_ms - changed.keep_days * DAY_MS : 0, old))
    {
        return say_store_error();
    }
    if (old.values + old.alarms + old.states == 0)
    {
        return true;
    }
    log_error(
        "nothing is changed yet. This deletes %lld values, %lld alarms and %lld PLC states that "
        "are older, for good, when the logger runs next. Add --yes to do it",
        (long long)old.values, (long long)old.alarms, (long long)old.states);
    return false;
}

static bool is_shorter(int days, int than)
{
    return days > 0 && (than == 0 || days < than);
}

static int command_remove(const std::vector<std::string>& args)
{
    if (args.size() < 4)
    {
        return usage();
    }
    const std::string& what = args[2];
    bool right = (what == "plc" && (args.size() == 4 || args.size() == 5)) ||
                 ((what == "alarm" || what == "severity") && args.size() == 4) ||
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
    int plc = what == "alarm" || what == "severity" ? -1 : find_plc(config, args[3]);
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
        ok = store_remove_group(store, config.groups[group].id, now_ms) || say_store_error();
    }
    else if (what == "tag" && plc >= 0)
    {
        for (const ConfigTag& tag : config.tags)
        {
            if (config.groups[tag.group].plc == plc &&
                decide_fold(tag.name) == decide_fold(args[4]))
            {
                found = true;
                ok = store_remove_tag(store, tag.id, now_ms) || say_store_error();
            }
        }
    }
    else if (what == "severity")
    {
        int64_t id = 0;
        found = list_severity(args[3], config.severities, id);
        int alarms = 0;
        for (const Alarm& alarm : config.alarms)
        {
            alarms += alarm.severity_id == id ? 1 : 0;
        }
        if (found && alarms > 0)
        {
            log_error("%d alarms have the severity '%s': give them another first", alarms,
                      args[3].c_str());
        }
        else if (found && config.severities.size() == 1)
        {
            log_error("it is the last one, and alarms need one");
        }
        else if (found)
        {
            ok = store_remove_severity(store, id) || say_store_error();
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
        log_info("%s removed", what.c_str());
    }
    store_close(store);
    return ok ? 0 : 1;
}

static int command_list(const std::vector<std::string>& args)
{
    Store store;
    Config config;
    bool all = args.size() == 3 && args[2] == "--all";
    std::vector<Point> points;
    if (args.size() != 2 && !all)
    {
        return usage();
    }
    if (!open_file(args[1], StoreUse::READ, store, config))
    {
        return 1;
    }
    if (!store_load_points(store, config, points))
    {
        store_close(store);
        return fail_store();
    }
    log_output("%s", keep_text(config).c_str());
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
                    log_output("    %s%s%s", tag.name.c_str(), tag.type.empty() ? "" : "  ",
                               tag.type.c_str());
                }
            }
        }
        for (const ConfigHistory& history : config.histories)
        {
            if (history.plc == (int)p)
            {
                std::string days = history.days < 0 ? "" : ", " + days_text(history.days);
                log_output("  history of %s: %s%s", history.name.c_str(),
                           history.history < 0   ? "as it is by itself"
                           : history.history > 0 ? "on"
                                                 : "off",
                           days.c_str());
            }
        }
        int without = 0;
        for (const Point& point : points)
        {
            bool shown = point.plc == (int)p && point.tag_id != 0 && !point.history;
            without += shown ? 1 : 0;
            if (shown && (all || without <= MAX_PROBLEMS_SHOWN))
            {
                log_output("  no history: %s, %s", point.name.c_str(),
                           why_no_history(config, point));
            }
        }
        if (!all && without > MAX_PROBLEMS_SHOWN)
        {
            log_output("  and %d more without: list --all", without - MAX_PROBLEMS_SHOWN);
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
                std::string severity;
                for (const AlarmSeverity& one : config.severities)
                {
                    severity = one.id == alarm.severity_id ? one.name : severity;
                }
                log_output("  alarm %lld: %s %s, %s, deadband %g, delay %d ms. %s%s%s",
                           (long long)alarm.id, decide_alarm_name(alarm).c_str(),
                           decide_condition_text(alarm).c_str(), severity.c_str(), alarm.deadband,
                           alarm.delay_ms, alarm.title.c_str(),
                           alarm.description.empty() ? "" : ": ", alarm.description.c_str());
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
    log_info("%d of %d PLCs, %d values watched. In the last minute %lld read, %lld changed, %lld "
             "logged, longest pass %d ms, longest write %d ms",
             logger_plcs_up(logger), (int)logger.plcs.size(), logger_points_watched(logger),
             (long long)logger.counts.reads, (long long)logger.counts.changes,
             (long long)logger.counts.logged, logger.counts.longest_pass_ms,
             logger.counts.longest_write_ms);
    logger.counts = LoggerCounts();
}

// serve <file> <port>|off [--address <ip>]
static int command_serve(const std::vector<std::string>& args)
{
    bool has_address = args.size() == 5 && args[3] == "--address" && good_address(args[4]) &&
                       args[4].find('/') == std::string::npos;
    if (args.size() != 3 && !has_address)
    {
        return usage();
    }
    int port = 0;
    if (args[2] != "off" && (!read_whole(args[2], 1, port) || port > 65535))
    {
        log_error("which port? A number from 1 to 65535, such as %d, or off", FEED_PORT);
        return 1;
    }
    Store store;
    Config config;
    if (!open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }
    std::string address = has_address ? args[4] : "127.0.0.1";
    bool ok = store_set_serve(store, port, address) || say_store_error();
    store_close(store);
    if (ok && port == 0)
    {
        log_info("no screens");
    }
    else if (ok)
    {
        log_info("screens connect to %s, port %d, while it runs. There is no password: whoever "
                 "reaches that port sees every value",
                 address.c_str(), port);
    }
    return ok ? 0 : 1;
}

// save-live <file> <seconds>: 0 with every write
static int command_save_live(const std::vector<std::string>& args)
{
    int seconds = 0;
    if (args.size() != 3 || !read_whole(args[2], 0, seconds) || seconds > 86400)
    {
        return usage();
    }
    Store store;
    Config config;
    if (!open_file(args[1], StoreUse::CONFIGURE, store, config))
    {
        return 1;
    }
    bool ok = store_set_live_seconds(store, seconds) || say_store_error();
    store_close(store);
    if (ok)
    {
        log_info("how everything is now is saved %s, and when the logger stops",
                 seconds == 0 ? "with every write"
                              : ("every " + std::to_string(seconds) + " s").c_str());
    }
    return ok ? 0 : 1;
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

    static Serve serve;
    std::string error;
    if (!serve_start(serve, logger, error)) // logging goes before screens
    {
        log_error("no screens can connect, trying again until they can: %s", error.c_str());
    }
    else if (serve.feed != nullptr)
    {
        log_info("screens can connect to %s, port %d", serve.settings.address.c_str(),
                 serve.settings.port);
    }

    stop_freezing();
    timeBeginPeriod(1);
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED); // the computer stays awake
    int64_t end_ms = limited ? start_ms + seconds * 1000LL : INT64_MAX;
    int64_t status_ms = start_ms + STATUS_EVERY_MS;
    while (!stopping && plc_monotonic_ms() < end_ms)
    {
        serve_before(serve, logger);
        logger_tick(logger);
        serve_after(serve, logger);
        if (plc_monotonic_ms() >= status_ms)
        {
            print_status(logger);
            status_ms = plc_monotonic_ms() + STATUS_EVERY_MS; // once, also after a long sleep
        }
        serve_wait(serve, logger);
    }
    timeEndPeriod(1);

    print_status(logger);
    serve_stop(serve, logger);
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
    bool all = args.size() == 3 && args[2] == "--all";
    if (args.size() != 2 && !all)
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
    std::vector<AlarmCount> on;
    store_count_on(store, on);
    log_output("%s", on_text(on).c_str());
    log_output("%s", keep_text(config).c_str());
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
        std::vector<std::string> problems;
        int tags[STATUS_COUNT] = {};
        for (const ConfigTag& tag : config.tags)
        {
            if (config.groups[tag.group].plc != (int)p)
            {
                continue;
            }
            tags[(int)tag.status]++;
            if (!tag.error.empty())
            {
                problems.push_back(tag.name + " " + decide_status_name(tag.status) + ": " +
                                   tag.error);
            }
        }
        for (const Alarm& alarm : config.alarms)
        {
            if (alarm.plc == (int)p && !alarm.problem.empty())
            {
                problems.push_back("alarm " + std::to_string(alarm.id) + " on " +
                                   decide_alarm_name(alarm) + " DOES NOTHING: " + alarm.problem);
            }
        }
        for (const ConfigHistory& history : config.histories)
        {
            if (history.plc == (int)p && !history.problem.empty())
            {
                problems.push_back("history set for " + history.name +
                                   " DOES NOTHING: " + history.problem);
            }
        }
        for (const ConfigDeadband& deadband : config.deadbands)
        {
            if (deadband.plc == (int)p && !deadband.problem.empty())
            {
                problems.push_back("deadband on " + deadband.name +
                                   " DOES NOTHING: " + deadband.problem);
            }
        }
        std::string counts;
        for (int i = 0; i < STATUS_COUNT; i++)
        {
            counts += tags[i] == 0 ? ""
                                   : (counts.empty() ? "" : ", ") + std::to_string(tags[i]) + " " +
                                         decide_status_name((LogStatus)i);
        }
        log_output("  tags: %s", counts.empty() ? "none" : counts.c_str());
        size_t shown =
            all ? problems.size() : std::min(problems.size(), (size_t)MAX_PROBLEMS_SHOWN);
        for (size_t i = 0; i < shown; i++)
        {
            log_output("  %s", problems[i].c_str());
        }
        if (shown < problems.size())
        {
            log_output("  and %d more like these: status --all", (int)(problems.size() - shown));
        }
    }
    store_close(store);
    return 0;
}

// With a port for screens the file is no longer where to look for how everything is this second.
static void say_saved_seldom(Store& store)
{
    ServeSettings serve;
    store_load_serve(store, serve);
    int seconds = serve.live_seconds < 0 && serve.port > 0 ? SAVE_WITH_SCREENS : serve.live_seconds;
    if (seconds > 1)
    {
        log_info("how everything is now is saved every %d s, so this may be that old", seconds);
    }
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
    say_saved_seldom(store);
    for (const Point& point : points)
    {
        const std::string& plc = config.plcs[point.plc].name;
        if (point.tag_id != 0 && (only < 0 || point.plc == only))
        {
            bool good = point.live_status == LogStatus::GOOD;
            int64_t since_ms = good ? point.changed_ms : point.status_changed_ms;
            std::string was =
                good || !point.live.good ? "" : ", last " + decide_value_text(point.live);
            log_output("%s  %s  %s = %s%s", since_ms ? time_text(since_ms).c_str() : "-",
                       plc.c_str(), point.name.c_str(),
                       decide_value_text(point.live, point.live_status).c_str(), was.c_str());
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
        if (!point.history)
        {
            log_info("'%s' keeps no history%s: see list", point.name.c_str(),
                     rows.empty() ? "" : " any more, this is from before");
        }
        for (const HistoryRow& row : rows)
        {
            log_output("%s  %s", time_text(row.time_ms).c_str(),
                       decide_value_text(row.value, row.status).c_str());
        }
    }
    if (ok && !found)
    {
        log_error("there is no value '%s' on plc '%s'", args[3].c_str(), args[2].c_str());
    }
    store_close(store);
    return ok && found ? 0 : 1;
}

static int command_count(const std::vector<std::string>& args)
{
    int64_t from_ms = 0;
    int64_t to_ms = 0;
    if (args.size() != 6)
    {
        return usage();
    }
    if (!read_time(args[4], from_ms) || !read_time(args[5], to_ms) || to_ms < from_ms)
    {
        log_error("from when to when? As \"2027-01-31 06:00\"");
        return 1;
    }
    Store store;
    Config config;
    std::vector<Point> points;
    if (!open_file(args[1], StoreUse::READ, store, config))
    {
        return 1;
    }
    bool ok = store_load_points(store, config, points) || say_store_error();
    bool found = false;
    for (const Point& point : points)
    {
        CountUp up;
        if (ok && point.plc == find_plc(config, args[2]) &&
            decide_fold(point.name) == decide_fold(args[3]))
        {
            found = true;
            ok = store_count_up(store, point.id, from_ms, to_ms, up) || say_store_error();
            if (ok && up.values == 0)
            {
                ok = false;
                log_error("nothing is known of '%s' up to then: %s", point.name.c_str(),
                          point.history ? "its history begins later"
                                        : "it keeps no history, see list");
            }
            else if (ok)
            {
                log_output("%s", up.whole ? std::to_string(up.integer).c_str()
                                          : decide_number_text(up.real).c_str());
            }
        }
    }
    if (ok && !found)
    {
        log_error("there is no value '%s' on plc '%s'", args[3].c_str(), args[2].c_str());
    }
    store_close(store);
    return ok && found ? 0 : 1;
}

static int command_alarms(const std::vector<std::string>& args)
{
    Store store;
    Config config;
    std::vector<AlarmRow> rows;
    bool past = false;
    int count = 0;
    for (size_t i = 2; i < args.size(); i++)
    {
        if (args[i] == "--history")
        {
            past = true;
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
    // One more is read than is shown, to know whether there are more.
    std::vector<AlarmCount> on;
    int shown = count > 0 ? count : DEFAULT_ROWS;
    bool ok = store_count_on(store, on) && (past ? store_past_alarms(store, shown + 1, rows)
                                                 : store_active_alarms(store, shown + 1, rows));
    ok = ok || say_store_error();
    log_info("%s", on_text(on).c_str());
    if ((int)rows.size() > shown)
    {
        rows.erase(rows.begin());
        log_info("the newest %d are shown: --last <n> for more", shown);
    }
    for (const AlarmRow& row : rows)
    {
        std::string end = row.alarm.on ? "STILL ON" : "to " + time_text(row.ended_ms);
        log_output("%s %s%s  %-6s  %s  (%s %s = %s)", time_text(row.alarm.began_ms).c_str(),
                   end.c_str(), row.alarm.on || row.end_seen ? "" : " at the latest",
                   row.severity.c_str(), row.alarm.title.c_str(), row.plc.c_str(),
                   decide_alarm_name(row.alarm).c_str(), decide_value_text(row.value).c_str());
    }
    store_close(store);
    return ok ? 0 : 1;
}

static int usage()
{
    log_output("datalogger %s\n", plc_version());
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

static bool read_whole(const std::string& text, int least, int& number)
{
    double value = 0.0;
    if (!list_number(text, value) || value != floor(value) || value < least || value > INT_MAX)
    {
        return false;
    }
    number = (int)value;
    return true;
}

static std::string on_text(const std::vector<AlarmCount>& counts)
{
    int64_t all = 0;
    std::string parts;
    for (const AlarmCount& count : counts)
    {
        all += count.count;
        parts += (parts.empty() ? "" : ", ") + std::to_string(count.count) + " " + count.severity;
    }
    return all == 0
               ? "no alarm is on"
               : std::to_string(all) + (all == 1 ? " alarm is on: " : " alarms are on: ") + parts;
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

static const char* why_no_history(const Config& config, const Point& point)
{
    std::unordered_map<std::string, int> by_hand;
    for (const ConfigHistory& history : config.histories)
    {
        if (history.plc == point.plc && history.history >= 0)
        {
            by_hand[decide_fold(history.name)] = history.history;
        }
    }
    return decide_longest_part(by_hand, decide_fold(point.name)) == 0
               ? "it was turned off by hand"
               : "an on/off alarm is on it, and that says when";
}

static std::string days_text(int days)
{
    return days == 0 ? "kept for ever"
                     : "kept for " + std::to_string(days) + (days == 1 ? " day" : " days");
}

static std::string keep_text(const Config& config)
{
    return "values are " + days_text(config.keep_days) + ", alarms that are over " +
           days_text(config.keep_alarm_days);
}

// "2027-01-31 06:00", or only the day, in local time.
static bool read_time(const std::string& text, int64_t& time_ms)
{
    tm parts = {};
    int day_end = 0;
    int minute_end = 0;
    int second_end = 0;
    sscanf(text.c_str(), "%d-%d-%d%n%*1[ T]%d:%d%n:%d%n", &parts.tm_year, &parts.tm_mon,
           &parts.tm_mday, &day_end, &parts.tm_hour, &parts.tm_min, &minute_end, &parts.tm_sec,
           &second_end);
    int size = (int)text.size();
    bool whole = size > 0 && (size == day_end || size == minute_end || size == second_end);
    parts.tm_year -= 1900;
    parts.tm_mon -= 1;
    parts.tm_isdst = -1;
    // mktime makes the 3rd of March of the 31st of February, and 1 o'clock of 25.
    bool real = parts.tm_mon >= 0 && parts.tm_mon < 12 && parts.tm_hour >= 0 &&
                parts.tm_hour < 24 && parts.tm_min >= 0 && parts.tm_min < 60 &&
                parts.tm_sec >= 0 && parts.tm_sec < 60;
    int day = parts.tm_mday;
    time_t seconds = whole && real ? mktime(&parts) : -1;
    time_ms = (int64_t)seconds * 1000;
    return seconds >= 0 && parts.tm_mday == day;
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
