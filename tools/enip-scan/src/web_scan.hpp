#pragma once

#include "web_page.hpp"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

// Read Web Pages: the connections in use of chosen adapters, from their diagnostics web pages.
// A workaround beside the EtherNet/IP refresh, only run when asked, sharing nothing with it.
// Adapters are read one after the other on one thread.

enum class WebOutcome
{
    NOT_READ,
    OK,
    NO_ANSWER,
    LOGIN_NEEDED,
    LOGIN_REFUSED,
    PASSWORD_CHANGE, // the adapter insists on a new password; only reported
    LOGIN_FORM,      // logs in through a form, which isn't supported yet
    NOT_FOUND,       // pages read, none showed the connections
    STOPPED,
};

struct WebResult
{
    std::string name;
    std::string ip;
    WebOutcome outcome = WebOutcome::NOT_READ;
    std::string error; // more about the outcome, if there is more
    WebConnections connections;
    int pages = 0;
};

struct WebScan
{
    std::vector<WebResult> results; // results[i] may be read once done > i
    std::string user;
    std::string password; // wiped when the read ends
    std::string folder;   // the saved pages and web_connections.csv
    int port = 0;         // 0: the usual one, 80
    volatile LONG done = 0;
    volatile LONG stop = 0;
    HANDLE thread = nullptr;
    HWND notify = nullptr; // gets notify_message after each adapter and at the end
    UINT notify_message = 0;
    bool running = false;
};

// Reads one adapter (result.ip, or ip:port) and saves every page it opened as text under folder.
// Starts at known_path if it isn't empty, and sets it to the page that had the connections.
// Stops early when *stop turns nonzero. The outcome is in result.
void web_scan_read(WebResult& result, const std::string& user, const std::string& password,
                   const std::string& folder, std::string& known_path, volatile LONG* stop);

// Starts reading scan.results, already filled with names and IPs. user, password, folder and
// port are set by the caller. Returns false if the thread or the folder can't be made.
bool web_scan_start(WebScan& scan, HWND notify, UINT message);

// Call when notified: once every adapter is done, ends the thread and returns true (once).
bool web_scan_check_finished(WebScan& scan);

// Asks a running read to stop after the page it is on.
void web_scan_stop(WebScan& scan);

// Stops a running read and waits for it (closing the program).
void web_scan_shutdown(WebScan& scan);

// "Password change needed", ... for the results table.
const char* web_outcome_text(WebOutcome outcome);

// The results as CSV text, one row per adapter: IP, name, connections, CPU, uptime, result.
std::string web_scan_csv(const std::vector<WebResult>& results);
