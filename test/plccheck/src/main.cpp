// plccheck: tries the library against an Allen-Bradley processor and says what works. It reads.
// Writing takes --write and a tag whose name begins with LT_W_; the guard in packet.cpp stops the
// program before anything else leaves the computer. README.md has the steps.

#include "checks.hpp"
#include "log.hpp"
#include "packet.hpp"
#include "report.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>

constexpr int EXIT_USAGE = 2;
constexpr int CLOSE_MS = 4500; // Windows gives a closing console 5 s

static HANDLE finished = nullptr;

static int usage();
static bool read_options(int argc, char** argv, Options& options);
static bool read_number(const char* text, int least, int most, int& number);
static BOOL WINAPI on_console_event(DWORD event);
static void run(Check& check);

int main(int argc, char** argv)
{
    Check check;
    Options& options = check.options;
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (!read_options(argc, argv, options))
    {
        return usage();
    }

    char exe[MAX_PATH];
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string folder = exe;
    folder = options.folder.empty() ? folder.substr(0, folder.find_last_of('\\')) : options.folder;
    SYSTEMTIME now;
    GetLocalTime(&now);
    char stem[64];
    snprintf(stem, sizeof(stem), "\\plccheck-%04d%02d%02d-%02d%02d%02d", now.wYear, now.wMonth,
             now.wDay, now.wHour, now.wMinute, now.wSecond);
    options.stem = folder + stem;
    std::string report_path = options.stem + "-report.txt";
    std::string bytes_path = options.stem + "-bytes.txt";
    std::string title = "plccheck " + options.address + ", " + (stem + 10);
    if (!report_start(report_path.c_str(), title.c_str()) || !packet_start(bytes_path.c_str()))
    {
        log_error("can't write to %s", folder.c_str());
        return EXIT_USAGE;
    }

    finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(on_console_event, TRUE);
    run(check);
    if (check.poller.bulk != nullptr)
    {
        bulk_destroy(check.poller.bulk);
    }
    reader_close(check.reader);
    packet_stop();
    report_summary();
    log_output("\nReport:     %s\nEvery byte: %s\n%s", report_path.c_str(), bytes_path.c_str(),
               PRIVATE_NOTE);
    SetEvent(finished);
    return report_count(Result::FAIL) > 0 ? 1 : 0;
}

static void run(Check& check)
{
    const Options& options = check.options;
    if (!check_identify(check) || options.identify)
    {
        return;
    }
    packet_allow(PacketLevel::LISTS);
    if (!check_plc(check))
    {
        return;
    }
    if (options.list)
    {
        check_write_lists(check);
        return;
    }
    packet_allow(PacketLevel::VALUES);
    if (check_pick(check))
    {
        check_values(check);
        bool guided = options.guide_mode || options.guide_download || options.guide_cable;
        if (guided && bulk_status(check.poller.bulk).state == BulkState::READING)
        {
            guided_run(check);
        }
    }
    for (const std::string& tag : options.writes)
    {
        if (check_reconnect(check, 20000))
        {
            write_run(check, tag);
        }
    }
}

static int usage()
{
    log_output(
        "plccheck <address> --identify        what the PLC is, and nothing else\n"
        "plccheck <address> --list            what tags it has; reads no value\n"
        "plccheck <address> --tags <file>     reads only the tags in the file, one name to a "
        "line\n"
        "plccheck <address>                   reads only the test tags, LT_... (README.md)\n"
        "\n"
        "The address is the IP, or IP/1/slot. It only reads.\n"
        "\n"
        "  --seconds <n>     how long to go on reading, 30 by itself\n"
        "  --every <ms>      how often each tag is read, 1000 by itself, 100 at the least\n"
        "  --out <folder>    where the report goes, beside the program by itself\n"
        "\n"
        "Never on a PLC that runs something:\n"
        "  --guided [key,download,cable] --not-running-anything\n"
        "                    asks for the key to be turned, a download and the cable pulled\n"
        "  --wait <s>        for each of them, 180 by itself\n"
        "  --write <tag> --not-running-anything\n"
        "                    writes the tag and puts it back; its name must begin with LT_W_");
    return EXIT_USAGE;
}

static bool read_options(int argc, char** argv, Options& options)
{
    bool guided = false;
    bool not_running = false;
    for (int i = 1; i < argc; i++)
    {
        std::string name = argv[i];
        const char* value = i + 1 < argc && argv[i + 1][0] != '-' ? argv[i + 1] : nullptr;
        bool ok = true;
        if (name == "--identify")
        {
            options.identify = true;
        }
        else if (name == "--list")
        {
            options.list = true;
        }
        else if (name == "--not-running-anything")
        {
            not_running = true;
        }
        else if (name == "--guided")
        {
            std::string steps = value != nullptr ? value : "key,download,cable";
            options.guide_mode = steps.find("key") != std::string::npos;
            options.guide_download = steps.find("download") != std::string::npos;
            options.guide_cable = steps.find("cable") != std::string::npos;
            guided = options.guide_mode || options.guide_download || options.guide_cable;
            ok = guided;
            i += value != nullptr ? 1 : 0;
        }
        else if (name[0] != '-' && options.address.empty())
        {
            options.address = name;
        }
        else if (value == nullptr)
        {
            log_error("%s: not known, or something is missing after it", name.c_str());
            return false;
        }
        else
        {
            i++;
            if (name == "--tags")
            {
                options.tags_file = value;
            }
            else if (name == "--out")
            {
                options.folder = value;
            }
            else if (name == "--seconds")
            {
                ok = read_number(value, 1, 86400, options.seconds);
            }
            else if (name == "--every")
            {
                ok = read_number(value, 100, 60000, options.every_ms);
            }
            else if (name == "--wait")
            {
                ok = read_number(value, 1, 3600, options.wait_s);
            }
            else if (name == "--write")
            {
                if (!packet_may_be_written(value))
                {
                    log_error("'%s' is never written: only tags whose names begin with LT_W_ are",
                              value);
                    return false;
                }
                options.writes.push_back(value);
            }
            else
            {
                ok = false;
            }
        }
        if (!ok)
        {
            log_error("%s: that makes no sense", name.c_str());
            return false;
        }
    }
    if ((guided || !options.writes.empty()) && !not_running)
    {
        log_error("the guided steps and writing are not for a PLC that runs something. Add "
                  "--not-running-anything if this one runs nothing");
        return false;
    }
    bool looks_only = options.identify || options.list;
    if (looks_only && (guided || !options.writes.empty() || !options.tags_file.empty()))
    {
        log_error("--identify and --list go alone");
        return false;
    }
    return !options.address.empty();
}

static bool read_number(const char* text, int least, int most, int& number)
{
    char* end = nullptr;
    long value = strtol(text, &end, 10);
    number = (int)value;
    return end != text && *end == 0 && value >= least && value <= most;
}

// Everything that waits sees stopping, and a tag that was written is put back first.
static BOOL WINAPI on_console_event(DWORD event)
{
    InterlockedExchange(&stopping, 1);
    if (event == CTRL_CLOSE_EVENT)
    {
        WaitForSingleObject(finished, CLOSE_MS);
    }
    return TRUE;
}
