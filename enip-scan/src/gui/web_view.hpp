#pragma once

#include "probe.hpp"
#include "web_scan.hpp"

#include <array>
#include <string>
#include <vector>

// The Read Web Pages window: choose 1734-AENT(R) adapters, give the login, read their connections
// in use. Nothing here runs with a refresh.

constexpr int WEB_LOGIN_SIZE = 128;

struct WebRow
{
    bool selected = false;
    WebResult result;
};

struct WebView
{
    bool open = false;
    bool place = false; // size and centre the window the next time it is drawn
    std::array<char, WEB_LOGIN_SIZE> user = {};
    std::array<char, WEB_LOGIN_SIZE> password = {}; // only in memory; wiped when the app closes
    std::vector<WebRow> rows; // every adapter seen so far, with its last result
    WebScan scan;
    std::string status;
};

// Opens the window with every 1734-AENT(R) in reports listed.
void web_view_open(WebView& view, const std::vector<DeviceReport>& reports);

// Call on the notify message: takes finished results into the rows and into reports.
void web_view_on_message(WebView& view, std::vector<DeviceReport>& reports);

// Puts the connections read so far into reports (after a refresh replaced them).
void web_view_apply(const WebView& view, std::vector<DeviceReport>& reports);

// Draws the window if it is open. Pages and CSV go in a new folder under snapshots_folder.
void web_view_draw(WebView& view, float dpi_scale, const std::string& snapshots_folder,
                   HWND notify, UINT message);

// --test-web: opens the window ready to read tools/fake_web.py's adapters on port.
void web_view_test(WebView& view, const std::vector<DeviceReport>& reports, int port);

// Stops a running read and wipes the password (closing the program).
void web_view_shutdown(WebView& view);
