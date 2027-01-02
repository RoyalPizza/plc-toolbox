#pragma once

#include "profinet.hpp"

#include <string>
#include <vector>

// The device table, what is known of the selected one, the dialogs that give it a name or an
// address, and the list of what should be there.

enum class DevicePage
{
    DEVICES,
    EXPECTED,
    PORTS,
    CABLES,
    SERIALS,
};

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

    DevicePage page = DevicePage::DEVICES;
    bool select_page = false; // by the program, not by a click
    std::vector<PnExpected> expected;
    std::string expected_file; // its name without the folder, or ""
    std::string expected_error;
    bool want_list = false; // the button was pressed: ask for a file

    // The dialogs: one at a time.
    PnChangeKind dialog = PnChangeKind::NAME;
    bool open_dialog = false;
    bool dialog_is_open = false;
    char new_name[260] = {};
    char new_ip[20] = {};
    char new_mask[20] = {};
    char new_gateway[20] = {};
    bool for_good = false; // or until its power goes off
    bool sure = false;
    bool was_set = false; // this dialog has sent something, and shows what became of it
    std::string dialog_error;
    bool blinking = false; // over and over, until turned off
    unsigned long long next_blink = 0;

    // For screenshots: what to do once the first search is over.
    std::string select_later;
    std::string rename_later;
    std::string ip_later; // "address,mask,gateway"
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
void device_view_rename(DeviceView& view);    // opens the dialog for the selected one
void device_view_assign_ip(DeviceView& view); // the same
void device_view_blink(DeviceView& view);     // turns blinking on or off

// Reads the list of what should be there. What is wrong with it is shown on its page.
void device_view_load_expected(DeviceView& view, const std::string& path);

// What the page shows as text, tab-separated, or as CSV.
std::string device_view_text(const DeviceView& view, char separator);
