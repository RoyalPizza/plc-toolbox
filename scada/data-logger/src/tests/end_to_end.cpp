// data-logger-e2e.exe: runs datalogger.exe against data-logger-sim.exe and compares the file with
// what the simulated PLCs did. Run it from scada\data-logger.
//
//     data-logger-e2e                       the test, about two minutes. Exit code 1 if it failed
//     data-logger-e2e soak <minutes>        the same comparison after hours: half of it in one
//                                           run, then runs that are killed and stopped at random
//     data-logger-e2e measure <tags> <s> [live]    what the logger costs with so many tags each
//                                           second; with live, without a history for any;
//                                           with live-all, every one changing each second;
//                                           with a number, so many percent of them
//     data-logger-e2e alarms                and with 70,000 alarms packed into DINTs, two minutes

#include "log.hpp"
#include "plc.hpp"
#include "utf8.hpp"

#include "sqlite3.h"

#include <windows.h>
#include <psapi.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <string>
#include <vector>

#pragma comment(lib, "psapi.lib")

constexpr const char* DATABASE = "obj\\e2e.datalog";
constexpr const char* JOURNAL = "obj\\e2e.journal";
constexpr const char* ALARM_LIST = "obj\\e2e-alarms.csv";
constexpr int LINE_TAGS = 2000;
constexpr int FAULT_WORDS = 8;
constexpr int FIRST_BIT_ALARM = 5;  // four others come first
constexpr int SLACK_MS = 2500;      // from a change in the PLC to its row
constexpr int LINE_STEP_MS = 10000; // how often the simulator changes a plain tag
constexpr int AWAY_SLACK_MS = 9000; // from coming back to being read: a retry, then a lookup

struct Change
{
    int64_t t = 0;
    std::string value; // "bad" in the database when there is none
    int status = 1;
};
typedef std::map<std::string, std::vector<Change>> Changes; // by "plc name"

struct Span
{
    int64_t from = 0;
    int64_t to = 0;
};

static int checks = 0;
static int failures = 0;

static int run_test();
static int soak(int minutes);
static void compare_all(const std::vector<Span>& off, int64_t end_ms, bool long_run);
static int measure(int tags, int seconds, bool history, int percent);
static int measure_alarms();
static bool write_alarm_list(const char* path, const char* tag, int words);
static void add_bits(Changes& journal);
static void check_bit_alarms(const Changes& journal, const std::vector<Span>& off);
static void check(bool ok, const char* format, ...);
static bool setup(int line_tags, int period_ms, bool all_plcs);
static int logger(const std::string& arguments);
static PROCESS_INFORMATION start(const std::string& command);
static int finish(PROCESS_INFORMATION& process, int timeout_ms);
static void read_journal(Changes& journal, std::vector<Change> events[3]);
static void read_database(Changes& logged);
static int64_t ask(const char* sql);
static void check_commands();
static void compare(const std::string& name, const std::vector<Change>& truth,
                    const std::vector<Change>& rows, int64_t end_ms);
static void check_gaps(const Changes& logged, const std::vector<Span>& off,
                       const std::vector<Change> events[3]);
static void check_line(const Changes& logged);
static void check_drift(const Changes& logged, bool long_run);
static void check_alarms(const Changes& journal, const std::vector<Span>& off);

int main(int argc, char** argv)
{
    bool all_change = argc == 5 && strcmp(argv[4], "live-all") == 0;
    bool no_history = argc == 5 && (all_change || strcmp(argv[4], "live") == 0);
    int percent = argc == 5 ? atoi(argv[4]) : 0;
    if ((argc == 4 || no_history || percent > 0) && strcmp(argv[1], "measure") == 0)
    {
        return measure(atoi(argv[2]), atoi(argv[3]), !no_history,
                       all_change    ? 100
                       : percent > 0 ? percent
                                     : 10);
    }
    if (argc == 3 && strcmp(argv[1], "soak") == 0)
    {
        return soak(atoi(argv[2]));
    }
    if (argc == 2 && strcmp(argv[1], "alarms") == 0)
    {
        return measure_alarms();
    }
    return run_test();
}

static int run_test()
{
    PROCESS_INFORMATION sim = start("bin\\data-logger-sim.exe --tags " +
                                    std::to_string(LINE_TAGS) + " --for 200 --journal " + JOURNAL);
    if (WaitForSingleObject(sim.hProcess, 1000) != WAIT_TIMEOUT)
    {
        log_error("the simulator did not start");
        return 1;
    }
    check(setup(LINE_TAGS, 500, true), "set up six PLCs");
    check_commands();
    std::string run = std::string("bin\\datalogger.exe run ") + DATABASE;
    std::vector<Span> off;

    // Killed without warning, in the middle of whatever it does.
    PROCESS_INFORMATION process = start(run);
    Sleep(1500);
    check(logger(std::string("run ") + DATABASE + " --for 1") != 0, "a second logger is refused");
    Sleep(43500);
    TerminateProcess(process.hProcess, 9);
    off.push_back({ plc_wall_ms(), 0 });
    finish(process, 1000);
    check(ask("PRAGMA integrity_check = 'ok'") == 1, "the file is whole after a kill");
    Sleep(4000);

    // Stopped as with Ctrl+C.
    off.back().to = plc_wall_ms();
    process = start(run);
    Sleep(35000);
    GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, process.dwProcessId);
    check(finish(process, 5000) == 0, "Ctrl+Break stops it cleanly");
    off.push_back({ ask("SELECT alive FROM runs ORDER BY id DESC LIMIT 1"), 0 });
    Sleep(7000);

    off.back().to = plc_wall_ms();
    process = start(run + " --for 20");
    check(finish(process, 30000) == 0, "it stops by itself after --for");
    int64_t end_ms = ask("SELECT alive FROM runs ORDER BY id DESC LIMIT 1");
    off.push_back({ end_ms, end_ms + 5000 }); // from here on nobody looks
    TerminateProcess(sim.hProcess, 0);
    finish(sim, 1000);

    // A time that is not one must not become another.
    std::string db = DATABASE;
    std::string count = "count " + db + " line Tag_00001 2020-01-01 ";
    check(logger(count + "\"2037-01-31 06:00\"") == 0 &&
              logger(count + "2037-01-31T06:00:30") == 0 && logger(count + "2037-01-31") == 0,
          "three ways to say until when");
    for (const char* wrong : { "2037-02-31", "2037-13-01", "2037-01-31T", "2037-01-31T06",
                               "2037-01-31T24:00", "\"2037-01-31 06:00 pm\"", "soon" })
    {
        check(logger(count + wrong) != 0, "no time: %s", wrong);
    }

    // Shortening it must not take anything by surprise.
    int64_t before = ask("SELECT COUNT(*) FROM tag_values");
    sqlite3* file = nullptr;
    sqlite3_open(DATABASE, &file);
    sqlite3_exec(file,
                 "INSERT INTO tag_values_history VALUES (1, 1000, 1, 1, 1), (1, 2000, 1, 1, 2), "
                 "(1, 3000, 1, 1, 3)",
                 nullptr, nullptr, nullptr);
    sqlite3_close(file);
    check(logger("keep " + db + " 5") != 0 &&
              ask("SELECT value FROM meta WHERE key = 'keep_days'") == 7,
          "a shorter time is refused when values would go");
    check(logger("keep " + db + " 5 --yes") == 0 &&
              ask("SELECT value FROM meta WHERE key = 'keep_days'") == 5,
          "unless told --yes");
    check(ask("SELECT COUNT(*) FROM tag_values") == before + 3,
          "the command itself deletes nothing");
    sqlite3_open(DATABASE, &file);
    sqlite3_exec(file, "DELETE FROM tag_values_history WHERE t < 5000", nullptr, nullptr, nullptr);
    sqlite3_close(file);

    compare_all(off, end_ms, false);
    log_output("%d checks, %d failed", checks, failures);
    return failures > 0 ? 1 : 0;
}

static void note_size(const PROCESS_INFORMATION& process)
{
    PROCESS_MEMORY_COUNTERS memory = {};
    DWORD handles = 0;
    GetProcessMemoryInfo(process.hProcess, &memory, sizeof(memory));
    GetProcessHandleCount(process.hProcess, &handles);
    log_output("memory %.1f MB (peak %.1f), %d handles", (double)memory.WorkingSetSize / 1e6,
               (double)memory.PeakWorkingSetSize / 1e6, (int)handles);
}

static int soak(int minutes)
{
    int64_t stop_ms = plc_wall_ms() + minutes * 60000LL;
    PROCESS_INFORMATION sim =
        start("bin\\data-logger-sim.exe --tags " + std::to_string(LINE_TAGS) + " --for " +
              std::to_string(minutes * 60 + 300) + " --journal " + JOURNAL);
    if (WaitForSingleObject(sim.hProcess, 1000) != WAIT_TIMEOUT)
    {
        log_error("the simulator did not start");
        return 1;
    }
    check(setup(LINE_TAGS, 500, true), "set up six PLCs");
    std::string run = std::string("bin\\datalogger.exe run ") + DATABASE;
    std::vector<Span> off;
    srand(1);
    int64_t half_ms = stop_ms - minutes * 30000LL;
    int kills = 0;
    bool last = false; // that one is stopped, not killed
    while (!last)
    {
        bool first = off.empty();
        if (!first)
        {
            off.back().to = plc_wall_ms();
        }
        PROCESS_INFORMATION process = start(run);
        int64_t until = first ? half_ms : plc_wall_ms() + 20000 + rand() % 120000;
        int64_t next_note = plc_wall_ms() + 60000;
        while (plc_wall_ms() < until)
        {
            Sleep(250);
            if (first && plc_wall_ms() >= next_note)
            {
                note_size(process);
                next_note += 600000;
            }
        }
        if (first)
        {
            note_size(process);
        }
        last = plc_wall_ms() >= stop_ms;
        if (!last && rand() % 2 == 0)
        {
            TerminateProcess(process.hProcess, 9);
            off.push_back({ plc_wall_ms(), 0 });
            finish(process, 1000);
            check(ask("PRAGMA integrity_check = 'ok'") == 1, "the file is whole after a kill");
            kills++;
        }
        else
        {
            GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, process.dwProcessId);
            check(finish(process, 5000) == 0, "it stops cleanly");
            off.push_back({ ask("SELECT alive FROM runs ORDER BY id DESC LIMIT 1"), 0 });
        }
        Sleep(3000 + rand() % 9000);
    }
    int64_t end_ms = off.back().from;
    off.back().to = end_ms + 5000;
    TerminateProcess(sim.hProcess, 0);
    finish(sim, 1000);
    log_output("%d runs, %d of them killed; %lld rows, %lld of them moved", (int)off.size(), kills,
               (long long)ask("SELECT COUNT(*) FROM tag_values"),
               (long long)ask("SELECT COUNT(*) FROM tag_values_history"));
    compare_all(off, end_ms, true);
    log_output("%d checks, %d failed", checks, failures);
    return failures > 0 ? 1 : 0;
}

// Everything in the file against the simulator's journal.
static void compare_all(const std::vector<Span>& off, int64_t end_ms, bool long_run)
{
    Changes journal;
    Changes logged;
    std::vector<Change> events[3]; // away/back, download, mode
    read_journal(journal, events);
    add_bits(journal);
    read_database(logged);
    int rows = 0;
    for (const auto& [name, truth] : journal)
    {
        bool is_word = name.compare(0, 14, "analog Faults[") == 0 && name.back() == ']';
        if (name.compare(0, 4, "bit ") == 0 || is_word)
        {
            check(logged.count(name) == 0, "%s has on/off alarms and a history", name.c_str());
            continue;
        }
        check(logged.count(name) == 1, "%s was logged", name.c_str());
        compare(name, truth, logged[name], end_ms);
        rows += (int)logged[name].size();
    }
    check(logged["texts Never"].size() >= 1 && logged["texts Never"][0].value.empty(),
          "an empty string is a value");
    check_gaps(logged, off, events);
    check_line(logged);
    check_drift(logged, long_run);
    check_alarms(journal, off);
    check_bit_alarms(journal, off);
    check(ask("SELECT MIN(status) FROM tags") == 6 &&
              ask("SELECT MIN(status) FROM tag_values_live") == 6,
          "after stopping, everything says that the logger is off");
    check(ask("SELECT COUNT(*) FROM tag_values v JOIN points p ON p.id = v.point_id "
              "WHERE p.name IN ('Spare', 'A.Extra') AND v.status = 3") >= 2,
          "a tag and a member that a download took away were not found");
    check(
        ask("SELECT COUNT(*) FROM tags WHERE (name = 'Pumps' AND type = 'Pump[3]') OR (name = "
            "'Operator' AND type = 'STRING') OR (name = 'Faults' AND type = 'DINT[8]') OR (name = "
            "'Faults[2].31' AND type = 'BOOL') OR (name = 'A' AND type = 'Recipe')") == 5,
        "every tag has its type");
    check(ask("SELECT COUNT(*) FROM plc_states s JOIN plcs p ON p.id = s.plc_id "
              "WHERE p.name = 'download' AND mode = 2") >= 2,
          "program mode is kept");
    check(ask("SELECT COUNT(*) FROM plc_states s JOIN plcs p ON p.id = s.plc_id "
              "WHERE p.name = 'away' AND up = 0 AND error <> ''") >= 2,
          "why a PLC was away is kept");

    log_output("%d values with a journal, %d rows compared with it", (int)journal.size(), rows);
}

static void check(bool ok, const char* format, ...)
{
    checks++;
    if (ok)
    {
        return;
    }
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    failures++;
    log_error("FAILED: %s", text);
}

static bool setup(int line_tags, int period_ms, bool all_plcs)
{
    for (const char* ending : { "", "-wal", "-shm", ".log" })
    {
        DeleteFileA((std::string(DATABASE) + ending).c_str());
    }
    // In UTF-16, as PowerShell's > writes it.
    FILE* file = fopen("obj\\e2e-tags.txt", "wb");
    fwrite("\xFF\xFE", 1, 2, file);
    for (int i = 0; i < line_tags; i++)
    {
        wchar_t name[32];
        int length = swprintf(name, 32, L"Tag_%05d\r\n", i);
        fwrite(name, sizeof(wchar_t), (size_t)length, file);
    }
    fclose(file);

    std::string db = DATABASE;
    std::string period = std::to_string(period_ms);
    int failed = logger("create " + db);
    failed += logger("add-plc " + db + " line 127.0.8.1");
    failed += logger("add-group " + db + " line all " + period);
    failed += logger("add-tags " + db + " line all obj\\e2e-tags.txt");
    if (!all_plcs)
    {
        return failed == 0;
    }

    const char* names[] = { "pumps", "texts", "analog", "away", "download" };
    for (int i = 0; i < 5; i++)
    {
        std::string plc = names[i];
        failed += logger("add-plc " + db + " " + plc + " 127.0.8." + std::to_string(2 + i));
        failed += logger("add-group " + db + " " + plc + " all " + period);
    }
    const char* tags[] = { "pumps all Pump1",
                           "pumps all Pump2",
                           "pumps all Pumps",
                           "texts all Operator",
                           "texts all Recipe",
                           "texts all Long",
                           "texts all Never",
                           "analog all Temperature",
                           "analog all Pressure",
                           "analog all Jammed",
                           "analog all Drift --deadband 0.5",
                           "analog all Faults",
                           "analog all Faults[2].31",
                           "away all Counter",
                           "away all Steady",
                           "download all A",
                           "download all B",
                           "download all C",
                           "download all Spare" };
    for (const char* tag : tags)
    {
        failed += logger("add-tag " + db + " " + tag);
    }
    const char* alarms[] = {
        "analog Temperature above 80 --deadband 5 --severity high --title hot",
        "analog Pressure outside 60 100", "analog Jammed true", "download A.Step above 10000"
    }; // one on a UDT's member, always on
    for (const char* alarm : alarms)
    {
        failed += logger("add-alarm " + db + " " + alarm);
    }
    failed += logger("set-history " + db + " analog Jammed on"); // its alarm would turn it off
    failed += write_alarm_list(ALARM_LIST, "Faults", FAULT_WORDS) ? 0 : 1;
    failed += logger("add-alarms " + db + " analog " + ALARM_LIST);
    return failed == 0;
}

// What a command refuses, and that looking does not get in the way of changing.
static void check_commands()
{
    std::string db = DATABASE;
    check(logger("create " + db) != 0, "an existing file is not made again");
    check(logger("add-plc " + db + " x 192.168.1") != 0, "half an address is refused");
    check(logger("add-plc " + db + " x press.local") != 0, "so is a name for an address");
    check(logger("add-plc " + db + " LINE 127.0.8.1") != 0, "and a name that is taken");
    check(logger("add-tag " + db + " line all \"a\x01z\"") != 0, "and a control character");
    check(logger("add-tag " + db + " LINE ALL tag_00001") == 0, "a tag it has already is skipped");
    check(ask("SELECT COUNT(*) FROM tags WHERE name = 'tag_00001'") == 1, "whatever its letters");
    // What browse prints goes into add-tags as it is, UDTs too.
    std::string tagged =
        "cmd /c bin\\datalogger.exe browse " + db + " pumps > obj\\e2e-browse.txt";
    PROCESS_INFORMATION browse = start(tagged);
    check(finish(browse, 10000) == 0 &&
              logger("add-tags " + db + " pumps all obj\\e2e-browse.txt") == 0,
          "browse, and add what it found");
    check(ask("SELECT COUNT(*) FROM tags t JOIN groups g ON g.id = t.group_id "
              "JOIN plcs p ON p.id = g.plc_id WHERE p.name = 'pumps'") == 3,
          "which were there already, by the same names");
    check(logger("keep " + db + " 0") != 0 && logger("keep " + db + " soon") != 0 &&
              logger("keep " + db + " 30") == 0 && logger("keep " + db + " forever") == 0 &&
              logger("keep " + db + " 7") == 0,
          "how long to keep, with nothing to lose yet");
    check(ask("SELECT value FROM meta WHERE key = 'keep_days'") == 7, "is in the file");
    check(logger("add-alarms " + db + " analog " + ALARM_LIST) == 0 &&
              ask("SELECT COUNT(*) FROM alarms") == FIRST_BIT_ALARM - 1 + FAULT_WORDS * 32,
          "a list of alarms loaded twice is there once");
    check(logger("add-alarm " + db + " analog Faults[1].3 above 5") != 0 &&
              logger("add-alarms " + db + " analog obj\\e2e-tags.txt") != 0 &&
              logger("add-alarms " + db + " analog obj\\nothing.csv") != 0,
          "a bit above 5, a list of something else, and one that is not there");
    check(ask("SELECT MAX(status) FROM tags") == 0, "nothing was ever read");
    check(logger("values " + db + " nobody") != 0, "values of a PLC that is not there");

    std::vector<PROCESS_INFORMATION> looking;
    for (int i = 0; i < 12; i++)
    {
        looking.push_back(start("bin\\datalogger.exe status " + db));
        check(logger("set-deadband " + db + " analog Drift 0.5") == 0, "a change next to a look");
    }
    for (PROCESS_INFORMATION& process : looking)
    {
        check(finish(process, 5000) == 0, "a look next to a change");
    }
}

// Runs a command of datalogger.exe to its end.
static int logger(const std::string& arguments)
{
    PROCESS_INFORMATION process = start("bin\\datalogger.exe " + arguments);
    return finish(process, 20000);
}

// In a group of its own, so that Ctrl+Break reaches it alone.
static PROCESS_INFORMATION start(const std::string& command)
{
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    std::wstring line = utf8_to_wide(command.c_str());
    if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NEW_PROCESS_GROUP,
                        nullptr, nullptr, &startup, &process))
    {
        log_error("can't start %s", command.c_str());
    }
    return process;
}

static int finish(PROCESS_INFORMATION& process, int timeout_ms)
{
    DWORD code = 1;
    if (WaitForSingleObject(process.hProcess, (DWORD)timeout_ms) != WAIT_OBJECT_0)
    {
        TerminateProcess(process.hProcess, 1);
        log_error("it did not end in %d ms", timeout_ms);
    }
    else
    {
        GetExitCodeProcess(process.hProcess, &code);
        if (code != 0)
        {
            log_error("it ended with code 0x%08lX", code);
        }
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return (int)code;
}

// Only real changes: the simulator notes a value it sets to what it was as well.
static void read_journal(Changes& journal, std::vector<Change> events[3])
{
    FILE* file = fopen(JOURNAL, "rb");
    char line[512];
    while (file != nullptr && fgets(line, sizeof(line), file) != nullptr)
    {
        line[strcspn(line, "\n")] = 0;
        char* plc = strchr(line, '\t');
        char* name = plc ? strchr(plc + 1, '\t') : nullptr;
        char* value = name ? strchr(name + 1, '\t') : nullptr;
        if (value == nullptr)
        {
            continue;
        }
        *plc++ = *name++ = *value++ = 0;
        Change change = { _atoi64(line), value };
        if (strcmp(name, "*") == 0)
        {
            int kind = strcmp(plc, "away") == 0 ? 0 : strstr(value, "download") ? 1 : 2;
            events[kind].push_back(change);
            continue;
        }
        std::vector<Change>& changes = journal[std::string(plc) + " " + name];
        if (changes.empty() || changes.back().value != change.value)
        {
            changes.push_back(change);
        }
    }
    if (file != nullptr)
    {
        fclose(file);
    }
}

static void read_database(Changes& logged)
{
    sqlite3* db = nullptr;
    sqlite3_stmt* statement = nullptr;
    sqlite3_open(DATABASE, &db);
    sqlite3_prepare_v2(db,
                       "SELECT c.name || ' ' || p.name, t, status, value FROM tag_values v "
                       "JOIN points p ON p.id = v.point_id JOIN plcs c ON c.id = p.plc_id "
                       "ORDER BY p.id, t",
                       -1, &statement, nullptr);
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        Change change;
        change.t = sqlite3_column_int64(statement, 1);
        change.status = sqlite3_column_int(statement, 2);
        if (change.status != 1)
        {
            change.value = "bad";
        }
        else if (sqlite3_column_type(statement, 3) == SQLITE_FLOAT)
        {
            char text[32];
            snprintf(text, sizeof(text), "%.9g", sqlite3_column_double(statement, 3));
            change.value = text;
        }
        else
        {
            change.value = (const char*)sqlite3_column_text(statement, 3);
        }
        logged[(const char*)sqlite3_column_text(statement, 0)].push_back(change);
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
}

// The alarms that are on and those that are over, as one table called alarm_events.
static const char* ALARM_EVENTS =
    "(SELECT alarm_id, began, NULL AS ended, NULL AS end_seen, plc, tag, bit, title, description, "
    "severity, color, value, value_type FROM alarms_active UNION ALL SELECT alarm_id, began, "
    "ended, "
    "end_seen, plc, tag, bit, title, description, severity, color, value, value_type "
    "FROM alarm_history)";

static std::string with_events(std::string sql)
{
    for (size_t at = sql.find("alarm_events"); at != std::string::npos;
         at = sql.find("alarm_events", at + strlen(ALARM_EVENTS)))
    {
        sql.replace(at, strlen("alarm_events"), ALARM_EVENTS);
    }
    return sql;
}

static int64_t ask(const char* sql)
{
    sqlite3* db = nullptr;
    sqlite3_stmt* statement = nullptr;
    int64_t answer = -1;
    sqlite3_open(DATABASE, &db);
    sqlite3_busy_timeout(db, 2000);
    bool pragma = strncmp(sql, "PRAGMA integrity_check", 22) == 0;
    sqlite3_prepare_v2(db, pragma ? "PRAGMA integrity_check" : with_events(sql).c_str(), -1,
                       &statement, nullptr);
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        answer = pragma ? strcmp((const char*)sqlite3_column_text(statement, 0), "ok") == 0
                        : sqlite3_column_int64(statement, 0);
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return answer;
}

// The index of the last change no later than t, or -1.
static int in_force(const std::vector<Change>& truth, int64_t t)
{
    int found = -1;
    for (size_t i = 0; i < truth.size() && truth[i].t <= t; i++)
    {
        found = (int)i;
    }
    return found;
}

// Between two bad rows the log must be an unbroken run of what the PLC did, each in time.
static void compare(const std::string& name, const std::vector<Change>& truth,
                    const std::vector<Change>& rows, int64_t end_ms)
{
    int at = -1; // index in truth of the last row, -1 after a bad one
    for (size_t i = 0; i < rows.size(); i++)
    {
        const Change& row = rows[i];
        int64_t t = i > 0 ? rows[i - 1].t : 0;
        check(row.t > t, "%s: rows are in order", name.c_str());
        if (row.value == "bad")
        {
            check(i == 0 || rows[i - 1].status != row.status, "%s: %d twice at %lld", name.c_str(),
                  row.status, (long long)row.t);
            if (at >= 0 && at + 1 < (int)truth.size())
            {
                check(truth[at + 1].t + SLACK_MS > row.t,
                      "%s: '%s' at %lld was missed before a gap", name.c_str(),
                      truth[at + 1].value.c_str(), (long long)truth[at + 1].t);
            }
            at = -1;
            continue;
        }

        if (at < 0)
        {
            at = in_force(truth, row.t);
            if (at > 0 && truth[at].value != row.value && truth[at].t + SLACK_MS > row.t)
            {
                at--; // it changed just after it was read
            }
            check(at >= 0 && truth[at].value == row.value, "%s: '%s' at %lld is not what it was",
                  name.c_str(), row.value.c_str(), (long long)row.t);
            continue;
        }
        at++;
        bool right = at < (int)truth.size() && truth[at].value == row.value;
        check(right, "%s: '%s' at %lld is wrong, missing or doubled", name.c_str(),
              row.value.c_str(), (long long)row.t);
        if (!right)
        {
            return;
        }
        check(row.t >= truth[at].t - 20 && row.t <= truth[at].t + SLACK_MS,
              "%s: '%s' was logged %lld ms after it happened", name.c_str(), row.value.c_str(),
              (long long)(row.t - truth[at].t));
    }
    if (at >= 0 && at + 1 < (int)truth.size())
    {
        check(truth[at + 1].t + SLACK_MS > end_ms, "%s: the last changes are missing",
              name.c_str());
    }
}

// Every gap has a reason, and every reason its gap.
static void check_gaps(const Changes& logged, const std::vector<Span>& off,
                       const std::vector<Change> events[3])
{
    for (const auto& [name, rows] : logged)
    {
        bool away = name.compare(0, 5, "away ") == 0;
        bool comes_and_goes = strstr(name.c_str(), ".Extra") || strstr(name.c_str(), "Spare");
        int unexplained = 0;
        for (size_t i = 0; i < rows.size(); i++)
        {
            if (rows[i].value != "bad")
            {
                continue;
            }
            int64_t t = rows[i].t;
            bool explained = false;
            for (const Span& span : off)
            {
                // A kill loses at most the last moments that were not written yet.
                explained = explained ||
                            (rows[i].status == 6 && t > span.from - 1500 && t <= span.to) ||
                            (rows[i].status != 6 && (away || comes_and_goes) && t > span.to &&
                             t < span.to + AWAY_SLACK_MS);
            }
            for (size_t e = 0; away && e < events[0].size(); e++)
            {
                explained =
                    explained || (rows[i].status == 2 && events[0][e].value == "away" &&
                                  t >= events[0][e].t && t < events[0][e].t + 2 * SLACK_MS);
            }
            for (size_t e = 0; comes_and_goes && e < events[1].size(); e++)
            {
                explained =
                    explained || (t >= events[1][e].t && t < events[1][e].t + AWAY_SLACK_MS);
            }
            unexplained += explained ? 0 : 1;
        }
        check(unexplained == 0, "%s: %d gaps without a reason", name.c_str(), unexplained);

        for (const Span& span : off)
        {
            int good_in_span = 0;
            bool gap = false;
            for (const Change& row : rows)
            {
                good_in_span += row.value != "bad" && row.t > span.from + 300 && row.t < span.to;
                gap = gap || (row.status == 6 && row.t <= span.to);
            }
            check(good_in_span == 0 && gap, "%s: the time the logger was off is a gap",
                  name.c_str());
        }
    }

    const std::vector<Change>& steady = logged.at("away Steady");
    for (size_t e = 0; e + 1 < events[0].size(); e++)
    {
        if (events[0][e].value != "away")
        {
            continue;
        }
        int64_t from = events[0][e].t;
        int64_t to = events[0][e + 1].t;
        bool watched = to < steady.back().t;
        for (const Span& span : off)
        {
            watched =
                watched && (from > span.to + AWAY_SLACK_MS || to + AWAY_SLACK_MS < span.from);
        }
        bool bad = false;
        bool back = false;
        for (const Change& row : steady)
        {
            bad = bad || (row.value == "bad" && row.t >= from && row.t < to);
            back = back || (row.value == "7" && row.t >= to && row.t < to + AWAY_SLACK_MS);
        }
        check(!watched || (bad && back), "a PLC that went away is a gap, and is read again after");
    }
}

// Each goes up by one every ten seconds: nothing may be skipped, doubled or swapped with another.
// In a gap it goes on, by as much as the gap is long.
static void check_line(const Changes& logged)
{
    int tags = 0;
    int wrong = 0;
    for (const auto& [name, rows] : logged)
    {
        if (name.compare(0, 5, "line ") != 0)
        {
            continue;
        }
        tags++;
        int64_t last = -1;
        int64_t gap_ms = 0; // when it began, or 0
        for (const Change& row : rows)
        {
            if (row.value == "bad")
            {
                gap_ms = gap_ms == 0 ? row.t : gap_ms;
                continue;
            }
            int64_t value = _atoi64(row.value.c_str());
            int64_t most = gap_ms == 0 ? 1 : 1 + (row.t - gap_ms + SLACK_MS) / LINE_STEP_MS;
            bool right = last < 0 || value == last + 1 || (gap_ms != 0 && value - last <= most);
            wrong += right && value >= last ? 0 : 1;
            last = value;
            gap_ms = 0;
        }
    }
    check(tags == LINE_TAGS, "%d of %d plain tags were logged", tags, LINE_TAGS);
    check(wrong == 0, "%d wrong steps among the plain tags", wrong);
}

static void check_drift(const Changes& logged, bool long_run)
{
    const std::vector<Change>& rows = logged.at("analog Drift");
    double last = NAN;
    int good = 0;
    for (const Change& row : rows)
    {
        if (row.value == "bad")
        {
            last = NAN;
            continue;
        }
        double value = atof(row.value.c_str());
        check(isnan(last) || fabs(value - last) >= 0.5 - 1e-6,
              "a step within the deadband was logged");
        check(isnan(last) || fabs(value - last) < 0.8, "the drift was not followed");
        last = value;
        good++;
    }
    check(good >= 15 && (long_run || good <= 30), "the drift was logged %d times", good);
}

// What the alarms should have done, worked out from the journal alone.
static void expect_alarms(const std::vector<Change>& truth, int alarm_id, double low, double high,
                          double back, const std::vector<Span>& off, int at_least)
{
    std::string events =
        "SELECT COUNT(*) FROM alarm_events WHERE alarm_id = " + std::to_string(alarm_id);
    int64_t first = ask("SELECT started FROM runs ORDER BY id LIMIT 1");
    int64_t end = ask("SELECT alive FROM runs ORDER BY id DESC LIMIT 1");
    std::vector<Span> times_on; // whether a logger was there to see it or not
    bool on = false;
    bool end_seen = true; // that it went off last was seen
    for (size_t i = 0; i < truth.size(); i++)
    {
        int64_t from = truth[i].t;
        int64_t to = i + 1 < truth.size() ? truth[i + 1].t : end;
        bool seen = from > first + SLACK_MS && to < end - SLACK_MS;
        for (const Span& span : off)
        {
            seen = seen && (from > span.to + SLACK_MS || to < span.from - SLACK_MS);
        }
        double value = atof(truth[i].value.c_str());
        bool is_on =
            value < low || value > high || (on && (value < low + back || value > high - back));
        std::string in_time =
            std::to_string(from - 20) + " AND " + std::to_string(from + SLACK_MS);
        if (is_on && !on)
        {
            times_on.push_back({ from, to });
            // One that went off and came on again around a time the logger was off is still the
            // same alarm to it, when the value it found was not far enough back.
            std::string still_on = events + " AND began < " + std::to_string(from) +
                                   " AND (ended IS NULL OR ended > " + std::to_string(from) + ")";
            check(!seen || ask((events + " AND began BETWEEN " + in_time).c_str()) == 1 ||
                      (!end_seen && ask(still_on.c_str()) == 1),
                  "alarm %d began when %s came at %lld", alarm_id, truth[i].value.c_str(),
                  (long long)from);
        }
        else if (is_on)
        {
            times_on.back().to = to;
        }
        else if (on)
        {
            // A logger that came after the limit was passed, and before the value was far enough
            // back, had nothing to raise.
            std::string raised = events + " AND began BETWEEN " +
                                 std::to_string(times_on.back().from - 20) + " AND " +
                                 std::to_string(from);
            std::string ended = events + " AND end_seen = 1 AND ended BETWEEN " + in_time;
            check(!seen || ask(raised.c_str()) == 0 || ask(ended.c_str()) == 1,
                  "alarm %d ended when %s came at %lld", alarm_id, truth[i].value.c_str(),
                  (long long)from);
            end_seen = seen;
        }
        on = is_on;
    }

    int explained = 0;
    for (const Span& span : times_on)
    {
        std::string began = events + " AND began BETWEEN " + std::to_string(span.from - 20) +
                            " AND " + std::to_string(span.to + SLACK_MS / 2);
        int count = (int)ask(began.c_str());
        check(count <= 1, "alarm %d was raised %d times for one reason", alarm_id, count);
        explained += count;
    }
    int count = (int)ask(events.c_str());
    check(explained == count && count >= at_least, "alarm %d: %d of %d have a reason", alarm_id,
          explained, count);
}

static void check_alarms(const Changes& journal, const std::vector<Span>& off)
{
    expect_alarms(journal.at("analog Temperature"), 1, -INFINITY, 80, 5, off, 4);
    expect_alarms(journal.at("analog Pressure"), 2, 60, 100, 0, off, 4);
    expect_alarms(journal.at("analog Jammed"), 3, -INFINITY, 0.5, 0, off, 4);
    check(ask("SELECT COUNT(*) FROM alarm_events WHERE alarm_id = 4") == 1 &&
              ask("SELECT ended IS NULL FROM alarm_events WHERE alarm_id = 4") == 1,
          "an alarm that stays on is one alarm through a kill, a stop, and downloads");
    check(ask("SELECT COUNT(*) FROM (SELECT alarm_id FROM alarm_events WHERE ended IS NULL "
              "GROUP BY alarm_id HAVING COUNT(*) > 1)") == 0,
          "no alarm is on twice");
    check(ask("SELECT COUNT(*) FROM alarm_events a JOIN alarm_events b ON a.alarm_id = b.alarm_id "
              "AND a.began < b.began AND (a.ended IS NULL OR a.ended > b.began)") == 0,
          "no alarm begins before its last one ended");
}

// What every bit of the fault words did, as "bit 2.31"; and the one that is logged as a tag.
static void add_bits(Changes& journal)
{
    for (int word = 0; word < FAULT_WORDS; word++)
    {
        const std::vector<Change> integers =
            journal["analog Faults[" + std::to_string(word) + "]"];
        for (int bit = 0; bit < 32; bit++)
        {
            std::string name = "bit " + std::to_string(word) + "." + std::to_string(bit);
            std::vector<Change>& changes = journal[name];
            for (const Change& integer : integers)
            {
                const char* value = _atoi64(integer.value.c_str()) >> bit & 1 ? "1" : "0";
                if (changes.empty() || changes.back().value != value)
                {
                    changes.push_back({ integer.t, value });
                }
            }
        }
    }
    journal["analog Faults[2].31"] = journal["bit 2.31"];
}

static void check_bit_alarms(const Changes& journal, const std::vector<Span>& off)
{
    for (int i = 0; i < FAULT_WORDS * 32; i++)
    {
        std::string name = "bit " + std::to_string(i / 32) + "." + std::to_string(i % 32);
        expect_alarms(journal.at(name), FIRST_BIT_ALARM + i, -INFINITY, 0.5, 0, off, 0);
    }
    std::string bits = "SELECT COUNT(*) FROM alarm_events WHERE alarm_id >= ";
    int64_t events = ask((bits + std::to_string(FIRST_BIT_ALARM)).c_str());
    check(events >= 50, "only %lld alarms on bits", (long long)events);
    log_output("%lld alarms on bits compared", (long long)events);
}

// As Excel saves "Unicode text": UTF-16, tabs, quotes where they are needed.
static bool write_alarm_list(const char* path, const char* tag, int words)
{
    FILE* file = fopen(path, "wb");
    if (file == nullptr)
    {
        return false;
    }
    std::string text = "name\tcondition\tseverity\ttitle\r\n";
    for (int i = 0; i < words * 32; i++)
    {
        std::string name =
            std::string(tag) + "[" + std::to_string(i / 32) + "]." + std::to_string(i % 32);
        text += name + "\tTRUE\t" + (i % 3 == 0 ? "high" : "low") + "\t\"Fault \"\"" + name +
                "\"\"\"\r\n";
    }
    std::wstring wide = utf8_to_wide(text.c_str());
    fwrite("\xFF\xFE", 1, 2, file);
    fwrite(wide.data(), sizeof(wchar_t), wide.size(), file);
    return fclose(file) == 0;
}

// ---------------------------------------------------------------------------
//  What it costs.
// ---------------------------------------------------------------------------

static int64_t file_time(const FILETIME& time)
{
    return (int64_t)(((uint64_t)time.dwHighDateTime << 32) | time.dwLowDateTime);
}

static double cpu_ms(HANDLE process)
{
    FILETIME created;
    FILETIME ended;
    FILETIME kernel;
    FILETIME user;
    GetProcessTimes(process, &created, &ended, &kernel, &user);
    return (double)(file_time(kernel) + file_time(user)) / 10000.0;
}

static int measure(int tags, int seconds, bool history, int percent)
{
    constexpr int SETTLE_MS = 15000;
    PROCESS_INFORMATION sim = start("bin\\data-logger-sim.exe --tags " + std::to_string(tags) +
                                    " --for 300 --change " + std::to_string(percent));
    Sleep(1000);
    if (!setup(tags, 1000, false))
    {
        TerminateProcess(sim.hProcess, 0);
        return 1;
    }
    if (!history)
    {
        sqlite3* db = nullptr;
        sqlite3_open(DATABASE, &db);
        sqlite3_exec(
            db, "INSERT INTO history_names (plc_id, name, history) SELECT 1, name, 0 FROM tags",
            nullptr, nullptr, nullptr);
        sqlite3_close(db);
    }
    int64_t started = plc_wall_ms();
    PROCESS_INFORMATION process = start(std::string("bin\\datalogger.exe run ") + DATABASE);
    Sleep(SETTLE_MS);

    const char* COUNT = "SELECT COUNT(*) FROM tag_values";
    int64_t first = ask("SELECT MAX(status_changed) FROM tag_values_live");
    int64_t rows = ask(COUNT);
    int64_t pages = ask("PRAGMA page_count");
    IO_COUNTERS before = {};
    IO_COUNTERS after = {};
    GetProcessIoCounters(process.hProcess, &before);
    double cpu = cpu_ms(process.hProcess);
    int64_t from = plc_monotonic_ms();
    Sleep((DWORD)seconds * 1000);
    cpu = cpu_ms(process.hProcess) - cpu;
    double took = (double)(plc_monotonic_ms() - from);
    GetProcessIoCounters(process.hProcess, &after);
    rows = ask(COUNT) - rows;
    PROCESS_MEMORY_COUNTERS memory = {};
    GetProcessMemoryInfo(process.hProcess, &memory, sizeof(memory));
    int64_t new_bytes = (ask("PRAGMA page_count") - pages) * ask("PRAGMA page_size");
    double written = (double)(after.WriteTransferCount - before.WriteTransferCount);
    double read = (double)(after.ReadTransferCount - before.ReadTransferCount);

    GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, process.dwProcessId);
    finish(process, 8000);
    TerminateProcess(sim.hProcess, 0);
    finish(sim, 1000);

    constexpr double DAY = 86400000.0;
    log_output(
        "%d tags%s: CPU %.1f%% of a core, memory %.0f MB (peak %.0f), all read once after %d "
        "ms, %.0f rows/s, the file grows %.1f GB a day, %.0f GB a day written to disk, "
        "%.1f read",
        tags, history ? "" : " without history", 100.0 * cpu / took,
        (double)memory.WorkingSetSize / 1e6, (double)memory.PeakWorkingSetSize / 1e6,
        (int)(first - started), 1000.0 * (double)rows / took, (double)new_bytes / took * DAY / 1e9,
        written / took * DAY / 1e9, read / took * DAY / 1e9);
    return 0;
}

// Three PLCs with 731 DINTs each, an alarm on every bit: 70,176. Quiet at first; then 4,032 of
// them come on in the same second, and go off again.
static int measure_alarms()
{
    constexpr int WORDS = 731;
    constexpr int STORM_AT_S = 80;
    constexpr const char* PLCS[] = { "line", "pumps", "texts" };
    PROCESS_INFORMATION sim =
        start("bin\\data-logger-sim.exe --tags 100 --for 300 --words " + std::to_string(WORDS) +
              " --storm " + std::to_string(STORM_AT_S));
    int64_t sim_ms = plc_monotonic_ms();
    Sleep(1000);
    if (!setup(1, 1000, false) || !write_alarm_list(ALARM_LIST, "Words", WORDS))
    {
        TerminateProcess(sim.hProcess, 0);
        return 1;
    }
    std::string db = DATABASE;
    int64_t from = plc_monotonic_ms();
    for (int i = 0; i < 3; i++)
    {
        std::string plc = PLCS[i];
        if (i > 0)
        {
            logger("add-plc " + db + " " + plc + " 127.0.8." + std::to_string(1 + i));
            logger("add-group " + db + " " + plc + " all 1000");
        }
        logger("add-tag " + db + " " + plc + " all Words");
    }
    from = plc_monotonic_ms();
    for (const char* plc : PLCS)
    {
        logger("add-alarms " + db + " " + plc + " " + ALARM_LIST);
    }
    log_output("%lld alarms loaded in %d ms", (long long)ask("SELECT COUNT(*) FROM alarms"),
               (int)(plc_monotonic_ms() - from));

    PROCESS_INFORMATION process = start("bin\\datalogger.exe run " + db);
    Sleep(15000);
    double cpu = cpu_ms(process.hProcess);
    from = plc_monotonic_ms();
    Sleep(30000);
    double quiet = 100.0 * (cpu_ms(process.hProcess) - cpu) / (double)(plc_monotonic_ms() - from);
    Sleep((DWORD)(sim_ms + (STORM_AT_S + 5) * 1000 - plc_monotonic_ms()));
    from = plc_monotonic_ms();
    logger("alarms " + db);
    int look_ms = (int)(plc_monotonic_ms() - from);
    from = plc_monotonic_ms();
    logger("status " + db);
    int status_ms = (int)(plc_monotonic_ms() - from);
    int64_t on = ask("SELECT COUNT(*) FROM alarm_events WHERE ended IS NULL");
    int64_t spread = ask("SELECT MAX(began) - MIN(began) FROM alarm_events");
    PROCESS_MEMORY_COUNTERS memory = {};
    GetProcessMemoryInfo(process.hProcess, &memory, sizeof(memory));
    Sleep(25000);
    int64_t left = ask("SELECT COUNT(*) FROM alarm_events WHERE ended IS NULL");
    GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, process.dwProcessId);
    finish(process, 8000);
    TerminateProcess(sim.hProcess, 0);
    finish(sim, 1000);
    log_output("quiet: CPU %.1f%% of a core. Then %lld alarms on within %lld ms, %lld left after. "
               "Memory %.0f MB (peak %.0f). alarms took %d ms, status %d ms",
               quiet, (long long)on, (long long)spread, (long long)left,
               (double)memory.WorkingSetSize / 1e6, (double)memory.PeakWorkingSetSize / 1e6,
               look_ms, status_ms);
    return on == 4032 && left == 0 ? 0 : 1;
}
