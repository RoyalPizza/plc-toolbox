#pragma once

// The station's flow, without a screen: one operator, one number from the PLC, one Clear button.
// Built on the library's live tags. The PLC's side of it is in README.md.

#include "live.hpp"

#include <string>

struct StationConfig
{
    int protocol = PROTO_ABCIP;
    std::string address = "127.0.0.25"; // station-plc.exe
    std::string tag = "Station";        // the UDT
    int heartbeat_ms = 3000;
    int poll_ms = 100;
};

enum class StationScreen
{
    NOT_CONNECTED,
    BAD_TAG, // connected, but a member of the UDT can't be read
    NOTHING, // disabled, no number
    WAITING, // enabled, no number
    NUMBER,
};

// A clear, from the press until the PLC is done with it.
enum class ClearStep
{
    NONE,
    CHECKING, // reading the number once more, in case the PLC has moved on
    WRITING,
    WAITING, // until the PLC resets Clear
};

// Everything the window shows.
struct StationView
{
    StationScreen screen = StationScreen::NOT_CONNECTED;
    int number = 0;
    bool enabled = false;         // what the operator chose, or what the PLC made of it
    bool enabled_settled = false; // the PLC reads back the same
    bool can_clear = false;
    bool clearing = false; // the PLC is not done with the last press
    bool beating = false;  // the PLC took the last heartbeat
    std::string problem;   // empty when there is none
};

// Large: keep it static.
struct Station
{
    StationConfig config;
    Live live;
    int enabled_tag = -1;
    int heartbeat_tag = -1;
    int number_tag = -1;
    int clear_tag = -1;

    std::string connection_problem;
    std::string problem;

    bool enabled = false;
    int64_t enabled_send_ms = 0;  // since a reconnect: 0 until the PLC has taken a heartbeat
    bool enabled_sent = false;    // since a reconnect
    int enabled_writes = 0;       // not finished
    int enabled_written_poll = 0; // polls after this one show what the write did

    bool beat = false;
    bool beating = false;
    bool beat_pending = false;
    int64_t next_beat_ms = 0;

    ClearStep clear_step = ClearStep::NONE;
    int clear_poll = 0;          // polls after this one are newer than the step
    int pressed_number = 0;      // what the operator saw
    int64_t clear_on_ms = 0;     // since when Clear reads true, 0 when it does not
    int64_t number_since_ms = 0; // when what is on the screen last changed
};

// Reads station.ini, or writes one with the defaults if there is none. Returns false, with the
// reason in the log, if it can't be read or makes no sense.
bool station_config_load(const std::string& path, StationConfig& config);

// Starts disabled, and connects from the first tick.
void station_init(Station& station, const StationConfig& config);

// One pass. Never waits.
void station_tick(Station& station);

// The operator's two buttons. Clear does nothing unless the view says can_clear.
void station_press_enable(Station& station, bool enabled);
void station_press_clear(Station& station);

StationView station_view(const Station& station);
bool station_view_same(const StationView& a, const StationView& b);

// Tells the PLC the operator is gone, waiting at most half a second for it, and disconnects.
void station_close(Station& station);
