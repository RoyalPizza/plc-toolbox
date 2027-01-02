#pragma once

#include "profinet.hpp"

#include <string>
#include <vector>

// The device table, what is known of the selected one, and the dialog that gives it a name.

struct DeviceView
{
    bool simulator = false; // set before device_view_init: profinet-sim.exe instead of a network
    std::string frame_log;  // where every frame is written, for the menu

    std::vector<RawAdapter> adapters;
    int selected_adapter = 0;
    bool has_npcap = false;
    Profinet* pn = nullptr; // open from the first search on, on one adapter
    RawAdapter open_adapter;
    std::string status;
    bool status_is_bad = false;
    bool was_finding = false;

    char filter[128] = {};
    bool has_selected = false;
    MacAddress selected = {};
    std::vector<size_t> rows; // indexes into the devices, filtered and sorted
    int sort_column = 0;
    bool sort_down = false;

    // The dialog.
    bool open_dialog = false;
    bool dialog_is_open = false;
    char new_name[260] = {};
    bool sure = false;
    bool was_set = false; // this dialog has sent something, and shows what became of it
    std::string dialog_error;
    bool blinking = false; // over and over, until turned off
    unsigned long long next_blink = 0;

    // For screenshots: what to do once the first search is over.
    std::string select_later;
    std::string rename_later;
    bool set_later = false;
};

void device_view_init(DeviceView& view);
void device_view_shutdown(DeviceView& view);

// Sends and takes frames. Returns true while something is under way: call it again soon.
bool device_view_tick(DeviceView& view);

void device_view_search(DeviceView& view);
bool device_view_searching(const DeviceView& view);

// The chosen adapter, for the toolbar.
void device_view_draw_adapter(DeviceView& view, float width);

void device_view_draw(DeviceView& view, float dpi_scale);

bool device_view_has_selected(const DeviceView& view);
void device_view_rename(DeviceView& view); // opens the dialog for the selected one
void device_view_blink(DeviceView& view);  // turns blinking on or off

// Every device as text, tab-separated, or as CSV.
std::string device_view_text(const DeviceView& view, char separator);
