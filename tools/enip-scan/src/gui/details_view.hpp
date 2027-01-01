#pragma once

#include "details.hpp"
#include "probe.hpp"

#include <windows.h>

// The Details window: one device, opened from a row (right-click Details..., or double-click).
// The top repeats what the tables know; below, the product-specific data, read when the window
// opens and again on its Refresh button.

struct DetailsView
{
    bool open = false;
    DeviceReport report; // the device as the last refresh saw it
    ProbeSettings settings;
    DetailsJob job;
    bool have_details = false;
    bool show_all_points = false;
    bool place = false; // size and centre the window the next time it is drawn
};

// Opens (or switches) the window to this device and starts reading its product data.
void details_view_open(DetailsView& view, const DeviceReport& report,
                       const ProbeSettings& settings, HWND notify, UINT message);

// Call on the notify message: takes the finished read.
void details_view_on_message(DetailsView& view);

// Draws the window if it is open.
void details_view_draw(DetailsView& view, float dpi_scale, HWND notify, UINT message);

// Waits for a read still running (closing the program).
void details_view_shutdown(DetailsView& view);
