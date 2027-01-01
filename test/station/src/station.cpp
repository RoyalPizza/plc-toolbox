#include "station.hpp"

#include "log.hpp"
#include "net.hpp"
#include "utf8.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

constexpr int CLEAR_TIMEOUT_MS = 5000;
constexpr int SETTLE_MS = 1000;      // a new number can't be cleared before it has been seen
constexpr int ENABLED_AFTER_MS = 500; // after the first heartbeat, for the PLC to notice it
constexpr int GOODBYE_MS = 500;
constexpr int MIN_HEARTBEAT_MS = 500;
constexpr int MAX_LINE = 1024;

static const Station blank_station = {}; // too large for the stack

static void take_event(Station& station, const LiveEvent& event);
static void tick_enabled(Station& station);
static void tick_heartbeat(Station& station, int64_t now_ms);
static void tick_clearing(Station& station, int64_t now_ms);
static void send_enabled(Station& station, int64_t now_ms);
static void write_enabled(Station& station);
static bool clear_reads_true(const Station& station);
static bool enabled_settled(const Station& station);
static int first_bad_tag(const Station& station);
static std::string trimmed(const std::string& text);
static bool set_setting(StationConfig& config, const std::string& key, const std::string& value);
static bool write_default_config(const std::string& path, const StationConfig& config);

bool station_config_load(const std::string& path, StationConfig& config)
{
    FILE* file = _wfopen(utf8_to_wide(path.c_str()).c_str(), L"rb");
    if (file == nullptr)
    {
        return write_default_config(path, config);
    }

    bool ok = true;
    char line[MAX_LINE];
    while (fgets(line, sizeof(line), file) != nullptr)
    {
        std::string text = trimmed(line);
        if (text.empty() || text[0] == ';' || text[0] == '#' || text[0] == '[')
        {
            continue;
        }
        size_t equals = text.find('=');
        std::string key = trimmed(text.substr(0, equals));
        std::string value = equals == std::string::npos ? "" : trimmed(text.substr(equals + 1));
        if (!set_setting(config, key, value))
        {
            log_error("%s: can't use this line: %s", path.c_str(), text.c_str());
            ok = false;
        }
    }
    fclose(file);
    return ok;
}

void station_init(Station& station, const StationConfig& config)
{
    station = blank_station;
    station.config = config;
    live_init(&station.live, config.tag.c_str(), config.protocol, config.address.c_str(),
              config.poll_ms);
    station.enabled_tag = live_add_tag(&station.live, (config.tag + ".Enabled").c_str(), TAG_BOOL);
    station.number_tag = live_add_tag(&station.live, (config.tag + ".Number").c_str(), TAG_DINT);
    station.clear_tag = live_add_tag(&station.live, (config.tag + ".Clear").c_str(), TAG_BOOL);
    // Read as well as written, so that a missing one is noticed.
    station.heartbeat_tag =
        live_add_tag(&station.live, (config.tag + ".Heartbeat").c_str(), TAG_BOOL);
}

void station_tick(Station& station)
{
    live_tick(&station.live);
    for (int i = 0; i < station.live.event_count; i++)
    {
        take_event(station, station.live.events[i]);
    }
    if (station.live.plc.connected && station.live.polls > 0)
    {
        int64_t now_ms = plc_monotonic_ms();
        tick_heartbeat(station, now_ms);
        send_enabled(station, now_ms);
        tick_enabled(station);
        tick_clearing(station, now_ms);
    }
}

void station_press_enable(Station& station, bool enabled)
{
    station.enabled = enabled;
    station.problem.clear();
    log_info("operator: %s", enabled ? "enabled" : "disabled");
    if (station.enabled_sent)
    {
        write_enabled(station);
    }
}

void station_press_clear(Station& station)
{
    StationView view = station_view(station);
    if (!view.can_clear)
    {
        return;
    }
    station.problem.clear();
    log_info("operator: clear %d", view.number);
    station.clear_step = ClearStep::CHECKING;
    station.clear_poll = station.live.polls;
    station.pressed_number = view.number;
}

StationView station_view(const Station& station)
{
    const Live& live = station.live;
    StationView view;
    view.enabled = station.enabled;
    if (!live.plc.connected || live.polls == 0)
    {
        view.problem = station.connection_problem;
        return view;
    }

    view.beating = station.beating;
    view.problem = station.problem;
    int bad = first_bad_tag(station);
    if (bad >= 0)
    {
        view.screen = StationScreen::BAD_TAG;
        view.problem = std::string("Can't read ") + live.tags[bad].name +
                       ". Is it in the PLC, and is it a " + plc_type_name(live.tags[bad].type) +
                       "?";
        return view;
    }

    int64_t now_ms = plc_monotonic_ms();
    bool on = clear_reads_true(station);
    bool stuck = on && now_ms - station.clear_on_ms >= CLEAR_TIMEOUT_MS;
    view.enabled_settled = enabled_settled(station);
    view.number = live.tags[station.number_tag].last.i;
    view.clearing = !stuck && (on || station.clear_step != ClearStep::NONE);
    view.can_clear = view.number != 0 && view.enabled && view.enabled_settled && !on &&
                     station.clear_step == ClearStep::NONE &&
                     now_ms - station.number_since_ms >= SETTLE_MS;
    if (stuck)
    {
        view.problem = "The PLC has not taken the clear. Nothing more can be cleared until it does.";
    }
    view.screen = view.number != 0  ? StationScreen::NUMBER
                  : station.enabled ? StationScreen::WAITING
                                    : StationScreen::NOTHING;
    return view;
}

bool station_view_same(const StationView& a, const StationView& b)
{
    return a.screen == b.screen && a.number == b.number && a.enabled == b.enabled &&
           a.enabled_settled == b.enabled_settled && a.can_clear == b.can_clear &&
           a.clearing == b.clearing && a.beating == b.beating && a.problem == b.problem;
}

void station_close(Station& station)
{
    if (station.live.plc.connected && live_write_bool(&station.live, station.enabled_tag, false) == 0)
    {
        int64_t end_ms = plc_monotonic_ms() + GOODBYE_MS;
        while (live_writes_pending(&station.live) > 0 && plc_monotonic_ms() < end_ms)
        {
            live_tick(&station.live);
            net_sleep(1);
        }
    }
    live_close(&station.live);
}

static void take_event(Station& station, const LiveEvent& event)
{
    switch (event.type)
    {
        case LIVE_CONNECTED:
            log_info("connected to %s", station.config.address.c_str());
            station.connection_problem.clear();
            station.problem.clear();
            station.next_beat_ms = 0;
            station.enabled_send_ms = 0;
            break;

        case LIVE_CONNECT_FAILED:
        case LIVE_LOST:
            log_error("%s", event.text);
            station.connection_problem = event.text;
            station.beating = false;
            station.enabled_sent = false;
            station.clear_step = ClearStep::NONE; // Clear itself tells when the PLC is back
            break;

        case LIVE_CHANGED:
            if (event.tag_index == station.number_tag && event.value.good)
            {
                log_info("number %d", event.value.i);
                station.number_since_ms = plc_monotonic_ms();
                station.problem.clear();
            }
            else if (event.tag_index == station.clear_tag && event.value.good)
            {
                station.clear_on_ms = event.value.i != 0 ? plc_monotonic_ms() : 0;
            }
            break;

        case LIVE_WRITTEN:
        case LIVE_WRITE_FAILED:
        {
            bool written = event.type == LIVE_WRITTEN;
            if (!written)
            {
                log_error("%s: %s", station.live.tags[event.tag_index].name, event.text);
                station.problem = event.text;
            }
            if (event.tag_index == station.enabled_tag)
            {
                station.enabled_writes--;
                station.enabled_written_poll = station.live.polls;
            }
            else if (event.tag_index == station.heartbeat_tag)
            {
                station.beat_pending = false;
                station.beating = written;
                if (written && station.enabled_send_ms == 0)
                {
                    station.enabled_send_ms = plc_monotonic_ms() + ENABLED_AFTER_MS;
                }
            }
            else if (event.tag_index == station.clear_tag)
            {
                station.clear_step = written ? ClearStep::WAITING : ClearStep::NONE;
                station.clear_poll = station.live.polls;
            }
            break;
        }
    }
}

// A PLC that has heard no heartbeat may turn Enabled off on every scan. So after connecting the
// heartbeat goes first, and Enabled follows when the PLC has had time to see it.
static void send_enabled(Station& station, int64_t now_ms)
{
    if (!station.enabled_sent && station.enabled_send_ms != 0 && now_ms >= station.enabled_send_ms)
    {
        station.enabled_sent = true;
        write_enabled(station);
    }
}

// Once the PLC has had the operator's choice, the PLC's own value is the truth: its program may
// turn the station off.
static void tick_enabled(Station& station)
{
    const Value& value = station.live.tags[station.enabled_tag].last;
    if (enabled_settled(station) && value.good && (value.i != 0) != station.enabled)
    {
        station.enabled = value.i != 0;
        log_info("the PLC %s the station", station.enabled ? "enabled" : "disabled");
    }
}

static bool enabled_settled(const Station& station)
{
    return station.enabled_sent && station.enabled_writes == 0 &&
           station.live.polls > station.enabled_written_poll;
}

// The PLC decides the app is gone when this stops changing. Only the first one looks at what the
// PLC holds, left there by the run before: it has to be a change. Driven by the loop that
// draws the window, so an app that hangs stops it too.
static void tick_heartbeat(Station& station, int64_t now_ms)
{
    if (station.beat_pending || now_ms < station.next_beat_ms)
    {
        return;
    }
    const Value& held = station.live.tags[station.heartbeat_tag].last;
    if (!held.good)
    {
        return;
    }
    station.beat = station.enabled_send_ms == 0 ? held.i == 0 : !station.beat;
    station.next_beat_ms = now_ms + station.config.heartbeat_ms;
    station.beat_pending =
        live_write_bool(&station.live, station.heartbeat_tag, station.beat) == 0;
}

// Clear cannot say which number it means. So the number is read once more right before it is
// written, and the press is dropped if the PLC has moved on.
static void tick_clearing(Station& station, int64_t now_ms)
{
    const Live& live = station.live;
    if (live.polls <= station.clear_poll)
    {
        return;
    }

    switch (station.clear_step)
    {
        case ClearStep::NONE:
        case ClearStep::WRITING: // the event ends it
            break;

        case ClearStep::CHECKING:
            station.clear_step = ClearStep::NONE;
            if (live.tags[station.number_tag].last.i != station.pressed_number ||
                clear_reads_true(station) || !station.enabled)
            {
                station.problem = "The number changed before it was cleared, so nothing was cleared.";
                log_info("%d is gone, nothing cleared", station.pressed_number);
            }
            else if (live_write_bool(&station.live, station.clear_tag, true) < 0)
            {
                station.problem = plc_last_error();
            }
            else
            {
                station.clear_step = ClearStep::WRITING;
            }
            break;

        case ClearStep::WAITING:
            if (!clear_reads_true(station))
            {
                station.clear_step = ClearStep::NONE;
                station.number_since_ms = now_ms; // it may be the same number again
            }
            break;
    }
}

static bool clear_reads_true(const Station& station)
{
    return station.live.tags[station.clear_tag].last.i != 0;
}

static void write_enabled(Station& station)
{
    if (live_write_bool(&station.live, station.enabled_tag, station.enabled) == 0)
    {
        station.enabled_writes++;
        return;
    }
    station.problem = plc_last_error();
}

static int first_bad_tag(const Station& station)
{
    for (int i = 0; i < station.live.tag_count; i++)
    {
        if (!station.live.tags[i].last.good)
        {
            return i;
        }
    }
    return -1;
}

static std::string trimmed(const std::string& text)
{
    const char* blanks = " \t\r\n";
    size_t first = text.find_first_not_of(blanks);
    if (first == std::string::npos)
    {
        return "";
    }
    return text.substr(first, text.find_last_not_of(blanks) - first + 1);
}

static bool set_setting(StationConfig& config, const std::string& key, const std::string& value)
{
    if (value.empty())
    {
        return false;
    }
    if (key == "protocol")
    {
        config.protocol = plc_protocol_from_name(value.c_str());
        return config.protocol >= 0;
    }
    if (key == "address")
    {
        config.address = value;
        return value.size() < MAX_ADDRESS;
    }
    if (key == "tag")
    {
        config.tag = value;
        return value.size() + strlen(".Heartbeat") < MAX_NAME;
    }
    if (key == "heartbeat_ms")
    {
        config.heartbeat_ms = atoi(value.c_str());
        return config.heartbeat_ms >= MIN_HEARTBEAT_MS;
    }
    if (key == "poll_ms")
    {
        config.poll_ms = atoi(value.c_str());
        return config.poll_ms >= MIN_PERIOD_MS;
    }
    return false;
}

static bool write_default_config(const std::string& path, const StationConfig& config)
{
    FILE* file = _wfopen(utf8_to_wide(path.c_str()).c_str(), L"wb");
    if (file == nullptr)
    {
        log_error("can't write %s", path.c_str());
        return false;
    }
    fprintf(file,
            "; The station. Close it, change this, and start it again.\n"
            "\n"
            "; abcip is Allen-Bradley. The address is the PLC's IP, which means slot 0; add /1/3\n"
            "; for slot 3. 127.0.0.25 is station-plc.exe, the simulated PLC.\n"
            "protocol = %s\n"
            "address = %s\n"
            "\n"
            "; The UDT tag. In a program: Program:Main.Station\n"
            "tag = %s\n"
            "\n"
            "; How often the heartbeat changes, and how often the tags are read.\n"
            "heartbeat_ms = %d\n"
            "poll_ms = %d\n",
            plc_protocol_name(config.protocol), config.address.c_str(), config.tag.c_str(),
            config.heartbeat_ms, config.poll_ms);
    return fclose(file) == 0;
}
