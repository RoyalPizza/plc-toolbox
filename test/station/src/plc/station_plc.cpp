#include "plc/station_plc.hpp"

#include "log.hpp"

#include <string>

constexpr int HEARTBEAT_LOST_MS = 10000;

bool station_plc_start(StationPlc& plc, const char* ip, const char* tag)
{
    std::string name = tag;
    plc.vplc = vplc_create();
    plc.enabled = name + ".Enabled";
    plc.heartbeat = name + ".Heartbeat";
    plc.number = name + ".Number";
    plc.clear = name + ".Clear";
    plc.empty_ms = plc_monotonic_ms();

    // A real UDT, as README.md has it: two BOOLs share a byte there.
    int type = vplc_add_type(plc.vplc, "StationType");
    bool ok = vplc_add_member(plc.vplc, type, "Enabled", TAG_BOOL, 1) >= 0 &&
              vplc_add_member(plc.vplc, type, "Heartbeat", TAG_BOOL, 1) >= 0 &&
              vplc_add_member(plc.vplc, type, "Number", TAG_DINT, 1) >= 0 &&
              vplc_add_member(plc.vplc, type, "Clear", TAG_BOOL, 1) >= 0 &&
              vplc_add_tag(plc.vplc, tag, type, 1) >= 0;
    return ok && vplc_listen(plc.vplc, ip) >= 0;
}

void station_plc_scan(StationPlc& plc)
{
    vplc_tick(plc.vplc);
    int64_t now_ms = plc_monotonic_ms();

    // The app is there for as long as its heartbeat keeps changing.
    bool beat = station_plc_get(plc, plc.heartbeat) != 0;
    if (beat != plc.last_beat)
    {
        plc.last_beat = beat;
        plc.beat_ms = now_ms;
    }
    bool alive = plc.beat_ms != 0 && now_ms - plc.beat_ms < HEARTBEAT_LOST_MS;
    if (alive != plc.app_alive)
    {
        plc.app_alive = alive;
        log_output(alive ? "heartbeat: the station is there" : "heartbeat: stopped");
    }
    if (!alive) // on every scan, so Enabled does not stick until the heartbeat is seen
    {
        station_plc_set(plc, plc.enabled, 0);
    }

    if (station_plc_get(plc, plc.clear) != 0)
    {
        plc.clear_ms = plc.clear_ms == 0 ? now_ms : plc.clear_ms;
        if (plc.answers_clear && now_ms - plc.clear_ms >= plc.answer_clear_ms)
        {
            log_output("cleared %d", station_plc_get(plc, plc.number));
            station_plc_set(plc, plc.number, 0);
            station_plc_set(plc, plc.clear, 0);
            plc.cleared++;
            plc.clear_ms = 0;
            plc.empty_ms = now_ms;
        }
        return;
    }
    if (plc.gives_numbers && station_plc_get(plc, plc.number) == 0 &&
        now_ms - plc.empty_ms >= plc.next_number_ms)
    {
        log_output("number %d", plc.next_number);
        station_plc_set(plc, plc.number, plc.next_number++);
    }
}

void station_plc_stop(StationPlc& plc)
{
    vplc_destroy(plc.vplc);
    plc.vplc = nullptr;
}

int station_plc_get(const StationPlc& plc, const std::string& tag)
{
    return (int)vplc_get_integer(plc.vplc, tag.c_str());
}

void station_plc_set(StationPlc& plc, const std::string& tag, int value)
{
    vplc_set_integer(plc.vplc, tag.c_str(), value);
}
