#pragma once

#include "probe.hpp"

#include <windows.h>
#include <winhttp.h>

#include <string>
#include <vector>

// Reads an adapter's diagnostics web pages over plain HTTP, for the connections in use, which the
// 1734-AENTR doesn't give over CIP. Only GET is ever sent and no form is ever submitted. A login
// is tried once: the 1734-AENT Series C locks its web server for a minute after failed ones.

// One device's web server. The password is only held here, never logged or saved.
struct WebSession
{
    HINTERNET session = nullptr;
    HINTERNET connection = nullptr;
    std::string host;
    std::string user;
    std::string password;
    bool login_refused = false; // the login was wrong; nothing more is sent
    std::string error;          // why the last call failed
};

struct WebReply
{
    int status = 0;
    std::string content_type;
    std::string location;     // where a redirect points
    std::string authenticate; // the login the device asks for (WWW-Authenticate)
    std::string body;
};

// A link found in a page: its address and the text shown for it ("" if there is none).
struct WebLink
{
    std::string path;
    std::string text;
};

// What the Diagnostic Overview page shows (1734-UM011, Adapter Web Pages): connection counts,
// and the uptime and CPU use as the page writes them ("03h:41m:38s"), "" if missing.
struct WebConnections
{
    ReadValue message_current;
    ReadValue message_limit;
    ReadValue message_max;
    ReadValue io_current;
    ReadValue io_limit;
    ReadValue io_max;
    std::string uptime;
    std::string cpu;
};

// Prepares a session to host ("10.1.1.20" or "10.1.1.20:8080"). Sends nothing yet. Returns false
// (reason in web.error) if Windows can't start it or the port is wrong.
bool web_open(WebSession& web, const std::string& host, int timeout_ms);

// Closes the session and wipes the password. Safe on a session that never opened.
void web_close(WebSession& web);

// Reads one page. Logs in, once, if the device asks and web.user is set. Returns false (reason in
// web.error) if there is no answer or the login is refused; any other HTTP status is a success,
// in reply.status. Redirects are not followed.
bool web_get(WebSession& web, const std::string& path, WebReply& reply);

// Finds the pages on the same host that a page at page_path links to, through links, frames,
// scripts and quoted file names. Images, style sheets and other hosts are left out.
void web_find_links(const std::string& html, const std::string& host,
                    const std::string& page_path, std::vector<WebLink>& links);

// Turns a link into a path on host. Returns false if it leads elsewhere or isn't a page.
bool web_resolve(const std::string& link, const std::string& host, const std::string& page_path,
                 std::string& path);

// True if a link is only for looking: neither its address nor its text mentions configuration,
// passwords, resets or anything else that could change the device.
bool web_link_is_safe(const WebLink& link);

// The number of password fields in a page: 1 is a login form, 2 or more a password change.
int web_password_fields(const std::string& html);

// The lines of a page or script that have to do with logging in, with their neighbours, each
// starting with its line number. For finding out how an unknown login form works.
std::string web_login_lines(const std::string& text);

// The texts a page shows, in order, one per table cell or other element.
void web_page_texts(const std::string& html, std::vector<std::string>& texts);

// Reads the overview's values from a page. Returns false if it has no connection count.
bool web_parse_connections(const std::string& html, WebConnections& out);
