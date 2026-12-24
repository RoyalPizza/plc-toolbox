#include "web_scan.hpp"

#include "file.hpp"
#include "log.hpp"

#include <cstdio>

constexpr int WEB_TIMEOUT_MS = 5000;
constexpr size_t MAX_PAGES = 40;
constexpr size_t MAX_FILE_NAME = 60;
constexpr int MAX_LOGIN_SCRIPTS = 15;
constexpr int HTTP_OK = 200;
constexpr int HTTP_REDIRECT_FIRST = 300;
constexpr int HTTP_REDIRECT_LAST = 399;
constexpr int HTTP_UNAUTHORIZED = 401;
constexpr const char* CSV_NAME = "web_connections.csv";
constexpr const char* OVERVIEW_PATH = "/ModuleDiags.html"; // on a real 1734-AENTR
constexpr const char* LOGIN_FILE_NAME = "LOGIN.txt";

static DWORD WINAPI web_scan_thread(LPVOID parameter);
static void read_pages(WebSession& web, WebResult& result, const std::string& folder,
                       std::string& known_path, volatile LONG* stop);
static void add_pages(const WebSession& web, const std::string& path, const WebReply& reply,
                      std::vector<WebLink>& pages);
static void save_page(const std::string& folder, int number, const std::string& path,
                      const WebReply& reply);
static void save_login(WebSession& web, WebResult& result, const std::string& folder,
                       const std::string& path, const WebReply& reply);
static std::string plain_name(const std::string& text);
static std::string csv_text(const std::string& text);
static std::string csv_number(const ReadValue& value);

void web_scan_read(WebResult& result, const std::string& user, const std::string& password,
                   const std::string& folder, std::string& known_path, volatile LONG* stop)
{
    result.outcome = WebOutcome::NO_ANSWER;
    result.error.clear();
    result.connections = WebConnections();
    result.pages = 0;
    WebSession web;
    if (!web_open(web, result.ip, WEB_TIMEOUT_MS))
    {
        result.error = web.error;
        return;
    }
    web.user = user;
    web.password = password;
    std::string pages_folder = folder + plain_name(result.ip) + "\\";
    if (!file_make_folder(pages_folder))
    {
        log_error("web: can't create %s", pages_folder.c_str());
    }
    read_pages(web, result, pages_folder, known_path, stop);
    web_close(web);
    log_info("web: %s: %s%s%s, %d pages", result.ip.c_str(), web_outcome_text(result.outcome),
             result.error.empty() ? "" : ": ", result.error.c_str(), result.pages);
}

bool web_scan_start(WebScan& scan, HWND notify, UINT message)
{
    scan.done = 0;
    scan.stop = 0;
    scan.notify = notify;
    scan.notify_message = message;
    if (!file_make_folder(scan.folder))
    {
        log_error("web: can't create %s", scan.folder.c_str());
        return false;
    }
    scan.thread = CreateThread(nullptr, 0, web_scan_thread, &scan, 0, nullptr);
    if (scan.thread == nullptr)
    {
        log_error("web: can't start the thread (%lu)", GetLastError());
        return false;
    }
    scan.running = true;
    return true;
}

bool web_scan_check_finished(WebScan& scan)
{
    if (!scan.running ||
        InterlockedCompareExchange(&scan.done, 0, 0) < (LONG)scan.results.size())
    {
        return false;
    }
    WaitForSingleObject(scan.thread, INFINITE);
    CloseHandle(scan.thread);
    scan.thread = nullptr;
    scan.running = false;
    if (!scan.password.empty())
    {
        SecureZeroMemory(scan.password.data(), scan.password.size());
        scan.password.clear();
    }
    return true;
}

void web_scan_stop(WebScan& scan)
{
    InterlockedExchange(&scan.stop, 1);
}

void web_scan_shutdown(WebScan& scan)
{
    if (!scan.running)
    {
        return;
    }
    web_scan_stop(scan);
    WaitForSingleObject(scan.thread, INFINITE);
    web_scan_check_finished(scan);
}

const char* web_outcome_text(WebOutcome outcome)
{
    switch (outcome)
    {
        case WebOutcome::NOT_READ:
            return "Not read";
        case WebOutcome::OK:
            return "OK";
        case WebOutcome::NO_ANSWER:
            return "No answer";
        case WebOutcome::LOGIN_NEEDED:
            return "Login needed";
        case WebOutcome::LOGIN_REFUSED:
            return "Login refused";
        case WebOutcome::PASSWORD_CHANGE:
            return "Password change needed";
        case WebOutcome::LOGIN_FORM:
            return "Login form: send LOGIN.txt";
        case WebOutcome::NOT_FOUND:
            return "Connections not found in its pages";
        case WebOutcome::STOPPED:
            return "Stopped";
    }
    return "";
}

std::string web_scan_csv(const std::vector<WebResult>& results)
{
    std::string text = "IP,Name,Current CIP I/O Connections,CIP I/O Connection Limit,"
                       "Connection Utilization,CPU Utilization,Module Uptime,"
                       "Max I/O Connections Observed,Current CIP MSG Connections,"
                       "CIP MSG Connection Limit,Max MSG Connections Observed,Result\r\n";
    for (const WebResult& result : results)
    {
        const WebConnections& found = result.connections;
        std::string use;
        if (found.io_current.valid && found.io_limit.valid && found.io_limit.value > 0)
        {
            constexpr double PERCENT = 100.0;
            char percent[32];
            snprintf(percent, sizeof(percent), "%.0f%%",
                     PERCENT * found.io_current.value / found.io_limit.value);
            use = percent;
        }
        text += result.ip + "," + csv_text(result.name) + "," + csv_number(found.io_current) +
                "," + csv_number(found.io_limit) + "," + use + "," + csv_text(found.cpu) + "," +
                csv_text(found.uptime) + "," + csv_number(found.io_max) + "," +
                csv_number(found.message_current) + "," + csv_number(found.message_limit) + "," +
                csv_number(found.message_max) + "," + csv_text(web_outcome_text(result.outcome)) +
                "\r\n";
    }
    return text;
}

static DWORD WINAPI web_scan_thread(LPVOID parameter)
{
    WebScan* scan = (WebScan*)parameter;
    std::string known_path; // adapters of one kind keep the page in the same place
    for (size_t i = 0; i < scan->results.size(); i++)
    {
        WebResult& result = scan->results[i];
        if (InterlockedCompareExchange(&scan->stop, 0, 0) != 0)
        {
            result.outcome = WebOutcome::STOPPED;
        }
        else
        {
            std::string ip = result.ip;
            if (scan->port != 0)
            {
                result.ip += ":" + std::to_string(scan->port);
            }
            web_scan_read(result, scan->user, scan->password, scan->folder, known_path,
                          &scan->stop);
            result.ip = ip;
        }
        if (i + 1 == scan->results.size())
        {
            file_write_all(scan->folder + CSV_NAME, web_scan_csv(scan->results));
        }
        InterlockedIncrement(&scan->done);
        PostMessageW(scan->notify, scan->notify_message, 0, 0);
    }
    return 0;
}

// Opens the known page, the usual overview page, then the home page and every safe page they lead to, one at a time,
// until one shows the connections.
static void read_pages(WebSession& web, WebResult& result, const std::string& folder,
                       std::string& known_path, volatile LONG* stop)
{
    std::vector<WebLink> pages;
    if (!known_path.empty())
    {
        pages.push_back({ .path = known_path, .text = "" });
    }
    if (known_path != OVERVIEW_PATH)
    {
        pages.push_back({ .path = OVERVIEW_PATH, .text = "" });
    }
    if (known_path != "/")
    {
        pages.push_back({ .path = "/", .text = "" });
    }
    for (size_t i = 0; i < pages.size() && i < MAX_PAGES; i++)
    {
        if (InterlockedCompareExchange(stop, 0, 0) != 0)
        {
            result.outcome = WebOutcome::STOPPED;
            return;
        }
        std::string path = pages[i].path;
        WebReply reply;
        if (!web_get(web, path, reply))
        {
            log_warning("web: %s %s: %s", web.host.c_str(), path.c_str(), web.error.c_str());
            if (web.login_refused)
            {
                result.outcome = WebOutcome::LOGIN_REFUSED;
                return;
            }
            if (result.pages == 0)
            {
                result.error = web.error;
                return;
            }
            continue;
        }
        result.pages++;
        log_info("web: %s %d %s %s (%d bytes)", web.host.c_str(), reply.status, path.c_str(),
                 pages[i].text.c_str(), (int)reply.body.size());
        save_page(folder, result.pages, path, reply);

        if (reply.status == HTTP_UNAUTHORIZED)
        {
            result.outcome = WebOutcome::LOGIN_NEEDED;
            return;
        }
        int password_fields = web_password_fields(reply.body);
        if (password_fields > 0)
        {
            result.outcome =
                password_fields > 1 ? WebOutcome::PASSWORD_CHANGE : WebOutcome::LOGIN_FORM;
            save_login(web, result, folder, path, reply);
            return;
        }
        if (reply.status == HTTP_OK && web_parse_connections(reply.body, result.connections))
        {
            result.outcome = WebOutcome::OK;
            known_path = path;
            return;
        }
        if (reply.location.rfind("https:", 0) == 0)
        {
            result.error = "it moved to https, which isn't supported yet";
        }
        add_pages(web, path, reply, pages);
    }
    result.outcome = WebOutcome::NOT_FOUND;
}

// Queues the pages this one leads to that aren't queued yet and are safe to open.
static void add_pages(const WebSession& web, const std::string& path, const WebReply& reply,
                      std::vector<WebLink>& pages)
{
    std::vector<WebLink> links;
    if (reply.status >= HTTP_REDIRECT_FIRST && reply.status <= HTTP_REDIRECT_LAST)
    {
        log_info("web: %s %s redirects to %s", web.host.c_str(), path.c_str(),
                 reply.location.c_str());
        WebLink link;
        if (web_resolve(reply.location, web.host, path, link.path))
        {
            links.push_back(link);
        }
    }
    else
    {
        web_find_links(reply.body, web.host, path, links);
    }
    for (const WebLink& link : links)
    {
        bool known = false;
        for (const WebLink& page : pages)
        {
            known = known || page.path == link.path;
        }
        if (known)
        {
            continue;
        }
        if (!web_link_is_safe(link))
        {
            log_info("web: not opened: %s %s", link.path.c_str(), link.text.c_str());
            continue;
        }
        pages.push_back(link);
    }
}

// The page's source with what the device said about it, as .txt so it opens as text. A failure
// is logged by file_write_all; the read goes on without it.
static void save_page(const std::string& folder, int number, const std::string& path,
                      const WebReply& reply)
{
    char start[16];
    snprintf(start, sizeof(start), "%02d", number);
    file_write_all(folder + start + plain_name(path) + ".txt",
                   "GET " + path + "\nstatus " + std::to_string(reply.status) + "\ntype " +
                       reply.content_type + "\nlocation " + reply.location + "\nlogin " +
                       reply.authenticate + "\n\n" + reply.body);
}

// Saves the scripts a login page uses, and the lines of the page and scripts about logging in
// as one short file: what is needed to build that login. Sends no login.
static void save_login(WebSession& web, WebResult& result, const std::string& folder,
                       const std::string& path, const WebReply& reply)
{
    std::string text = "== " + path + "\n" + web_login_lines(reply.body);
    std::vector<WebLink> links;
    web_find_links(reply.body, web.host, path, links);
    int scripts = 0;
    for (const WebLink& link : links)
    {
        std::string file = link.path.substr(0, link.path.find('?'));
        if (file.size() < 3 || file.compare(file.size() - 3, 3, ".js") != 0 ||
            scripts == MAX_LOGIN_SCRIPTS)
        {
            continue;
        }
        scripts++;
        WebReply script;
        if (!web_get(web, link.path, script))
        {
            log_warning("web: %s %s: %s", web.host.c_str(), link.path.c_str(),
                        web.error.c_str());
            continue;
        }
        result.pages++;
        save_page(folder, result.pages, link.path, script);
        text += "\n== " + link.path + "\n" + web_login_lines(script.body);
    }
    file_write_all(folder + LOGIN_FILE_NAME, text);
}

// Text as part of a file name: letters, digits and dots stay, the rest becomes _.
static std::string plain_name(const std::string& text)
{
    std::string name;
    for (char letter : text.substr(0, MAX_FILE_NAME))
    {
        bool plain = (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z') ||
                     (letter >= '0' && letter <= '9') || letter == '.';
        name += plain ? letter : '_';
    }
    return name;
}

static std::string csv_text(const std::string& text)
{
    if (text.find_first_of(",\"\r\n") == std::string::npos)
    {
        return text;
    }
    std::string out = "\"";
    for (char letter : text)
    {
        out += letter == '"' ? std::string("\"\"") : std::string(1, letter);
    }
    return out + "\"";
}

static std::string csv_number(const ReadValue& value)
{
    return value.valid ? std::to_string(value.value) : "";
}
