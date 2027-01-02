// data-logger-sim.exe: six PLCs for trying and testing the data logger, and made only for that.
//
//     data-logger-sim [--tags <n>] [--journal <file>] [--for <seconds>] [--words <n> --storm <s>]
//
//     127.0.8.1  line      very many plain DINTs, Tag_00000 on. Each goes up by one every ten
//                           seconds, a tenth of them each second. With --change all every
//                           one goes up each second
//     127.0.8.2  pumps     nested UDTs with arrays: Pump1, Pump2, Pumps[3]
//     127.0.8.3  texts     strings
//     127.0.8.4  analog    a noisy Drift, values that go in and out of their limits, and
//                          Faults[8]: fault words whose bits come and go
//     127.0.8.5  away      stops answering for 8 seconds out of 40, and comes back
//     127.0.8.6  download  gets a new program every 40 seconds, which deals the tag numbers out
//                           anew and changes a UDT, and is in program mode for 4 seconds
//
// With --words the first three have Words[n] as well, for very many alarms packed into DINTs.
// After so many seconds as --storm says, 4,032 of those bits come on at once, and go off 20
// seconds later.
//
// But for line and Drift, a value holds for two seconds or more, so a logger that reads every
// second misses nothing. The journal has a line for every change: time, PLC, name, value.

#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "utf8.hpp"
#include "vplc.hpp"

#include <windows.h>
#include <timeapi.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

constexpr int DEFAULT_TAGS = 10000;
constexpr int STEP_MS = 2000;   // between changes
constexpr int CYCLE_STEPS = 20; // 40 seconds
constexpr int DRIFT_MS = 200;
constexpr int AWAY_FROM_STEP = 6;
constexpr int AWAY_TO_STEP = 10;
constexpr int DOWNLOAD_STEP = 12;
constexpr int DOWNLOAD_MS = 1000;
constexpr int PROGRAM_FROM_STEP = 15;
constexpr int PROGRAM_TO_STEP = 17;
constexpr int FAULT_WORDS = 8;
constexpr int STORM_PLCS = 3;
constexpr int STORM_WORDS = 42; // in each
constexpr int STORM_S = 20;
constexpr double TEMPERATURES[] = { 60, 70, 79, 80, 81, 85, 90, 78, 76, 74 }; // alarm above 80

enum
{
    LINE,
    PUMPS,
    TEXTS,
    ANALOG,
    AWAY,
    DOWNLOAD,
    PLC_COUNT,
};
constexpr const char* NAMES[PLC_COUNT] = {
    "line", "pumps", "texts", "analog", "away", "download"
};

static volatile LONG stopping = 0;
static FILE* journal = nullptr;

struct Sim
{
    Vplc* plcs[PLC_COUNT] = {};
    int line_tags = DEFAULT_TAGS;
    int change_percent = 10; // of the tags on the first PLC, each second
    std::vector<int> line_values;
    int seconds = 0;
    int steps = 0;
    int drifts = 0;
    int recipe = 0; // the UDT that changes
    int spare = -1; // the tag that comes and goes
    bool has_extra = false;
    bool downloading = false;
    int64_t download_end_ms = 0;
    double weight = 0.0;
    int step_count = 0;
    uint32_t faults[FAULT_WORDS] = {};
    int words = 0; // in Words, for very many alarms
    int storm_s = 0;
    int words_tag[STORM_PLCS] = {};
    int flags = 0; // bits set so far in Pumps[0].Flags
};

static BOOL WINAPI on_console_event(DWORD event);
static bool make_plcs(Sim& sim);
static void make_recipe(Sim& sim);
static void move_line(Sim& sim, int second);
static void move_drift(Sim& sim);
static void move_storm(Sim& sim, int second);
static void take_step(Sim& sim, int64_t now_ms);
static void step_pumps(Sim& sim, int k);
static void step_texts(Sim& sim, int k);
static void step_analog(Sim& sim, int k);
static void step_away(Sim& sim, int k);
static void step_download(Sim& sim, int k, int64_t now_ms);
static void end_download(Sim& sim);
static void set_recipes(Sim& sim);
static void set_integer(Sim& sim, int plc, const char* path, int64_t value);
static void set_real(Sim& sim, int plc, const char* path, double value);
static void set_text(Sim& sim, int plc, const char* path, const char* value);
static void note(int plc, const char* path, const char* value);

int wmain(int argc, wchar_t** argv)
{
    static Sim sim;
    int64_t end_ms = INT64_MAX;
    int64_t start_ms = plc_monotonic_ms();
    for (int i = 1; i + 1 < argc; i += 2)
    {
        if (wcscmp(argv[i], L"--tags") == 0)
        {
            sim.line_tags = _wtoi(argv[i + 1]);
        }
        else if (wcscmp(argv[i], L"--change") == 0)
        {
            sim.change_percent = wcscmp(argv[i + 1], L"all") == 0 ? 100 : _wtoi(argv[i + 1]);
        }
        else if (wcscmp(argv[i], L"--words") == 0)
        {
            sim.words = _wtoi(argv[i + 1]);
        }
        else if (wcscmp(argv[i], L"--storm") == 0)
        {
            sim.storm_s = _wtoi(argv[i + 1]);
        }
        else if (wcscmp(argv[i], L"--for") == 0)
        {
            end_ms = start_ms + _wtoi(argv[i + 1]) * 1000LL;
        }
        else if (wcscmp(argv[i], L"--journal") == 0)
        {
            journal = _wfopen(argv[i + 1], L"wb");
        }
    }
    SetConsoleCtrlHandler(on_console_event, TRUE);
    if (!make_plcs(sim))
    {
        log_error("%s", plc_last_error());
        return 1;
    }
    log_output("six PLCs on 127.0.8.1 to 127.0.8.6, %d tags on the first. Ctrl+C to stop.",
               sim.line_tags);

    timeBeginPeriod(1);
    int64_t requests = 0;
    int64_t busy_ms = 0;
    while (!stopping && plc_monotonic_ms() < end_ms)
    {
        int64_t so_far = 0;
        for (Vplc* plc : sim.plcs)
        {
            vplc_tick(plc);
            so_far += vplc_request_count(plc);
        }

        int64_t now_ms = plc_monotonic_ms();
        if (now_ms - start_ms >= (sim.seconds + 1) * 1000LL)
        {
            move_line(sim, ++sim.seconds);
            move_storm(sim, sim.seconds);
        }
        if (now_ms - start_ms >= (sim.drifts + 1) * (int64_t)DRIFT_MS)
        {
            sim.drifts++;
            move_drift(sim);
        }
        if (sim.downloading && now_ms >= sim.download_end_ms)
        {
            end_download(sim);
        }
        if (now_ms - start_ms >= (sim.steps + 1) * (int64_t)STEP_MS)
        {
            sim.steps++;
            take_step(sim, now_ms);
        }

        if (so_far != requests)
        {
            requests = so_far;
            busy_ms = now_ms;
        }
        if (now_ms - busy_ms > 2) // a PLC in the middle of answering does not rest
        {
            net_sleep(1);
        }
    }
    timeEndPeriod(1);
    for (Vplc* plc : sim.plcs)
    {
        vplc_destroy(plc);
    }
    if (journal != nullptr)
    {
        fclose(journal);
    }
    return 0;
}

static BOOL WINAPI on_console_event(DWORD)
{
    InterlockedExchange(&stopping, 1);
    return TRUE;
}

static bool make_plcs(Sim& sim)
{
    bool ok = true;
    for (Vplc*& plc : sim.plcs)
    {
        plc = vplc_create();
    }

    sim.line_values.assign((size_t)sim.line_tags, 0);
    for (int i = 0; i < sim.line_tags; i++)
    {
        char name[32];
        snprintf(name, sizeof(name), "Tag_%05d", i);
        ok = ok && vplc_add_tag(sim.plcs[LINE], name, TAG_DINT, 1) == i;
    }

    Vplc* pumps = sim.plcs[PUMPS];
    int motor = vplc_add_type(pumps, "Motor");
    vplc_add_member(pumps, motor, "Running", TAG_BOOL, 1);
    vplc_add_member(pumps, motor, "Faulted", TAG_BOOL, 1);
    vplc_add_member(pumps, motor, "Speed", TAG_REAL, 1);
    vplc_add_member(pumps, motor, "Hours", TAG_DINT, 1);
    int pump = vplc_add_type(pumps, "Pump");
    vplc_add_member(pumps, pump, "Open", TAG_BOOL, 1);
    vplc_add_member(pumps, pump, "Motor", motor, 1);
    vplc_add_member(pumps, pump, "Levels", TAG_INT, 4);
    vplc_add_member(pumps, pump, "Name", VPLC_STRING, 1);
    vplc_add_member(pumps, pump, "Total", VPLC_LINT, 1);
    vplc_add_member(pumps, pump, "Flags", VPLC_DWORD, 1);
    ok = ok && vplc_add_tag(pumps, "Pump1", pump, 1) >= 0 &&
         vplc_add_tag(pumps, "Pump2", pump, 1) >= 0 && vplc_add_tag(pumps, "Pumps", pump, 3) >= 0;

    Vplc* texts = sim.plcs[TEXTS];
    ok = ok && vplc_add_tag(texts, "Operator", VPLC_STRING, 1) >= 0 &&
         vplc_add_tag(texts, "Recipe", VPLC_STRING, 1) >= 0 &&
         vplc_add_tag(texts, "Long", VPLC_STRING, 1) >= 0 &&
         vplc_add_tag(texts, "Never", VPLC_STRING, 1) >= 0;

    Vplc* analog = sim.plcs[ANALOG];
    ok = ok && vplc_add_tag(analog, "Drift", TAG_REAL, 1) >= 0 &&
         vplc_add_tag(analog, "Temperature", TAG_REAL, 1) >= 0 &&
         vplc_add_tag(analog, "Pressure", TAG_INT, 1) >= 0 &&
         vplc_add_tag(analog, "Jammed", TAG_BOOL, 1) >= 0 &&
         vplc_add_tag(analog, "Faults", TAG_DINT, FAULT_WORDS) >= 0;
    for (int i = 0; i < STORM_PLCS && sim.words > 0; i++)
    {
        sim.words_tag[i] = vplc_add_tag(sim.plcs[i], "Words", TAG_DINT, sim.words);
        ok = ok && sim.words_tag[i] >= 0;
    }

    ok = ok && vplc_add_tag(sim.plcs[AWAY], "Counter", TAG_DINT, 1) >= 0 &&
         vplc_add_tag(sim.plcs[AWAY], "Steady", TAG_DINT, 1) >= 0;

    Vplc* download = sim.plcs[DOWNLOAD];
    sim.recipe = vplc_add_type(download, "Recipe");
    make_recipe(sim);
    sim.spare = vplc_add_tag(download, "Spare", TAG_DINT, 1);
    ok = ok && vplc_add_tag(download, "A", sim.recipe, 1) >= 0 &&
         vplc_add_tag(download, "B", sim.recipe, 1) >= 0 &&
         vplc_add_tag(download, "C", TAG_DINT, 1) >= 0;

    // What is not set at the start is zero, or an empty string.
    for (const char* path :
         { "Pump2.Levels[0]", "Pump2.Levels[1]", "Pump2.Levels[2]", "Pump2.Levels[3]",
           "Pump2.Total", "Pumps[0].Flags", "Pumps[1].Motor.Hours" })
    {
        note(PUMPS, path, "0");
    }
    for (int i = 0; i < FAULT_WORDS; i++)
    {
        char path[32];
        snprintf(path, sizeof(path), "Faults[%d]", i);
        note(ANALOG, path, "0");
    }
    note(PUMPS, "Pumps[2].Name", "");
    take_step(sim, 0); // values from the start
    for (int i = 0; i < PLC_COUNT; i++)
    {
        char ip[20];
        snprintf(ip, sizeof(ip), "127.0.8.%d", 1 + i);
        ok = ok && vplc_listen(sim.plcs[i], ip) == 0;
    }
    return ok;
}

static void make_recipe(Sim& sim)
{
    Vplc* plc = sim.plcs[DOWNLOAD];
    if (sim.has_extra)
    {
        vplc_add_member(plc, sim.recipe, "Extra", TAG_DINT, 1);
        vplc_add_member(plc, sim.recipe, "Step", TAG_DINT, 1);
        vplc_add_member(plc, sim.recipe, "Weight", TAG_REAL, 1);
    }
    else
    {
        vplc_add_member(plc, sim.recipe, "Weight", TAG_REAL, 1);
        vplc_add_member(plc, sim.recipe, "Step", TAG_DINT, 1);
    }
}

static void move_line(Sim& sim, int second)
{
    int apart = 100 / std::clamp(sim.change_percent, 1, 100);
    for (int i = second % apart; i < sim.line_tags; i += apart)
    {
        Value value = {};
        value.type = TAG_DINT;
        value.good = 1;
        value.i = ++sim.line_values[(size_t)i];
        vplc_set(sim.plcs[LINE], i, 0, value);
    }
}

static void move_storm(Sim& sim, int second)
{
    bool begins = sim.storm_s > 0 && second == sim.storm_s;
    bool ends = sim.storm_s > 0 && second == sim.storm_s + STORM_S;
    for (int plc = 0; (begins || ends) && plc < STORM_PLCS; plc++)
    {
        Value value = {};
        value.type = TAG_DINT;
        value.good = 1;
        value.i = begins ? -1 : 0;
        for (int i = 0; i < STORM_WORDS && i < sim.words; i++)
        {
            vplc_set(sim.plcs[plc], sim.words_tag[plc], i, value);
        }
    }
}

// Up by 0.1 a second, with noise of 0.04 either way.
static void move_drift(Sim& sim)
{
    double noise = 0.02 * (sim.drifts * 7 % 5 - 2);
    vplc_set_real(sim.plcs[ANALOG], "Drift", sim.drifts * DRIFT_MS / 10000.0 + noise);
}

static void take_step(Sim& sim, int64_t now_ms)
{
    int k = sim.steps;
    step_pumps(sim, k);
    step_texts(sim, k);
    step_analog(sim, k);
    step_away(sim, k);
    step_download(sim, k, now_ms);
}

static void step_pumps(Sim& sim, int k)
{
    char path[64];
    switch (k % 6)
    {
        case 0:
            set_real(sim, PUMPS, "Pump1.Motor.Speed", 1000.5 + k);
            set_integer(sim, PUMPS, "Pump1.Motor.Running", k / 6 % 2);
            break;
        case 1:
            snprintf(path, sizeof(path), "Pump2.Levels[%d]", k / 6 % 4);
            set_integer(sim, PUMPS, path, -k);
            break;
        case 2:
            set_integer(sim, PUMPS, "Pumps[1].Motor.Hours", 100000 + k);
            break;
        case 3:
            snprintf(path, sizeof(path), "pump, step %d", k);
            set_text(sim, PUMPS, "Pumps[2].Name", path);
            break;
        case 4:
            set_integer(sim, PUMPS, "Pump2.Total", 9000000000LL + k);
            break;
        case 5:
            if (sim.flags == 32)
            {
                break; // all of them are set
            }
            snprintf(path, sizeof(path), "Pumps[0].Flags[%d]", sim.flags);
            vplc_set_integer(sim.plcs[PUMPS], path, 1);
            sim.flags++;
            snprintf(path, sizeof(path), "%lld", (1LL << sim.flags) - 1);
            note(PUMPS, "Pumps[0].Flags", path); // it is logged as the one number it is
            break;
    }
}

static void step_texts(Sim& sim, int k)
{
    char text[96];
    snprintf(text, sizeof(text), "operator %d", k);
    set_text(sim, TEXTS, "Operator", text);
    if (k % 3 == 0)
    {
        snprintf(text, sizeof(text), "it's \"%d\" = 50%%; DROP", k);
        set_text(sim, TEXTS, "Recipe", k % 6 == 0 ? text : "");
    }
    if (k % 4 == 0)
    {
        snprintf(text, sizeof(text), "%082d", k); // as long as a STRING gets
        set_text(sim, TEXTS, "Long", text);
    }
}

static void step_analog(Sim& sim, int k)
{
    set_real(sim, ANALOG, "Temperature", TEMPERATURES[k % 10]);
    set_integer(sim, ANALOG, "Pressure", 50 + 10 * (k % 7)); // 50 to 110; fine from 60 to 100
    set_integer(sim, ANALOG, "Jammed", k % 5 == 2);

    // One word a step: its first bit, its sign bit, and one that moves along.
    char path[32];
    int word = k % FAULT_WORDS;
    sim.faults[word] ^= 0x80000001u ^ (2u << (k % 29));
    snprintf(path, sizeof(path), "Faults[%d]", word);
    set_integer(sim, ANALOG, path, (int32_t)sim.faults[word]);
}

static void step_away(Sim& sim, int k)
{
    int step = k % CYCLE_STEPS;
    if (step == AWAY_FROM_STEP)
    {
        vplc_set_silent(sim.plcs[AWAY], true);
        vplc_drop_clients(sim.plcs[AWAY]);
        note(AWAY, "*", "away");
    }
    else if (step == AWAY_TO_STEP)
    {
        vplc_set_silent(sim.plcs[AWAY], false);
        vplc_drop_clients(sim.plcs[AWAY]);
        note(AWAY, "*", "back");
    }
    set_integer(sim, AWAY, "Counter", k);
    if (k == 0)
    {
        set_integer(sim, AWAY, "Steady", 7);
    }
}

static void step_download(Sim& sim, int k, int64_t now_ms)
{
    Vplc* plc = sim.plcs[DOWNLOAD];
    int step = k % CYCLE_STEPS;
    if (step == PROGRAM_FROM_STEP)
    {
        vplc_set_mode(plc, VplcMode::PROGRAM);
        note(DOWNLOAD, "*", "program mode");
    }
    if (step == PROGRAM_TO_STEP)
    {
        vplc_set_mode(plc, VplcMode::RUN);
        note(DOWNLOAD, "*", "run mode");
    }
    if (step >= PROGRAM_FROM_STEP && step < PROGRAM_TO_STEP)
    {
        return; // the logic does not run
    }
    if (step == DOWNLOAD_STEP)
    {
        note(DOWNLOAD, "*", "download");
        vplc_download_begin(plc);
        sim.has_extra = !sim.has_extra;
        vplc_clear_type(plc, sim.recipe);
        make_recipe(sim);
        if (sim.spare >= 0)
        {
            vplc_remove_tag(plc, sim.spare);
            sim.spare = -1;
        }
        else
        {
            sim.spare = vplc_add_tag(plc, "Spare", TAG_DINT, 1);
        }
        sim.downloading = true;
        sim.download_end_ms = now_ms + DOWNLOAD_MS;
        return;
    }
    sim.step_count = k;
    sim.weight = k * 0.25;
    set_recipes(sim);
}

// A and B are ten thousand apart, so a value read from the wrong tag shows.
static void set_recipes(Sim& sim)
{
    set_integer(sim, DOWNLOAD, "A.Step", 10000 + sim.step_count);
    set_integer(sim, DOWNLOAD, "B.Step", 20000 + sim.step_count);
    set_real(sim, DOWNLOAD, "A.Weight", 10000 + sim.weight);
    set_real(sim, DOWNLOAD, "B.Weight", 20000 + sim.weight);
    set_integer(sim, DOWNLOAD, "C", 30000 + sim.step_count);
    if (sim.has_extra)
    {
        set_integer(sim, DOWNLOAD, "A.Extra", 40000);
        set_integer(sim, DOWNLOAD, "B.Extra", 50000);
    }
    if (sim.spare >= 0)
    {
        set_integer(sim, DOWNLOAD, "Spare", 60000);
    }
}

static void end_download(Sim& sim)
{
    vplc_download_end(sim.plcs[DOWNLOAD]);
    sim.downloading = false;
    set_recipes(sim); // before anybody can read the zeros
    note(DOWNLOAD, "*", "downloaded");
}

static void set_integer(Sim& sim, int plc, const char* path, int64_t value)
{
    char text[32];
    snprintf(text, sizeof(text), "%lld", (long long)value);
    if (vplc_set_integer(sim.plcs[plc], path, value) < 0)
    {
        log_error("%s has no %s", NAMES[plc], path);
    }
    note(plc, path, text);
}

static void set_real(Sim& sim, int plc, const char* path, double value)
{
    char text[32];
    snprintf(text, sizeof(text), "%.9g", value);
    if (vplc_set_real(sim.plcs[plc], path, value) < 0)
    {
        log_error("%s has no %s", NAMES[plc], path);
    }
    note(plc, path, text);
}

static void set_text(Sim& sim, int plc, const char* path, const char* value)
{
    if (vplc_set_text(sim.plcs[plc], path, value) < 0)
    {
        log_error("%s has no %s", NAMES[plc], path);
    }
    note(plc, path, value);
}

static void note(int plc, const char* path, const char* value)
{
    if (journal != nullptr)
    {
        fprintf(journal, "%lld\t%s\t%s\t%s\n", (long long)plc_wall_ms(), NAMES[plc], path, value);
        fflush(journal);
    }
    if (strcmp(path, "*") == 0)
    {
        log_info("%s: %s", NAMES[plc], value);
    }
}
