#include "web_page.hpp"

#include "utf8.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string_view>

constexpr size_t MAX_BODY = 1024 * 1024;
constexpr DWORD READ_SIZE = 16 * 1024;
constexpr int HTTP_UNAUTHORIZED = 401;
constexpr int MAX_PORT = 65535;
constexpr size_t MAX_DIGITS = 9;
constexpr size_t MAX_ENTITY = 10;
constexpr size_t LOGIN_LINE_CONTEXT = 2; // lines kept before and after one about the login
constexpr size_t MAX_LOGIN_LINE = 400;

// A link with any of these in its address or text is never opened.
constexpr const char* UNSAFE_WORDS[] = {
    "config",  "password", "passwd", "logout", "logoff",  "reset",   "restart",
    "reboot",  "factory",  "clear",  "delete", "remove",  "save",    "apply",
    "submit",  "update",   "upgrade", "firmware", "flash", "services", "identity",
    "messag",  "write",  "enable", "disable", "setattr",
};

constexpr const char* SKIPPED_EXTENSIONS[] = { ".gif", ".jpg", ".jpeg", ".png", ".ico",
                                               ".css", ".svg", ".pdf",  ".eds", ".zip" };

// A quoted text ending in one of these is taken as a page (menus built by script).
constexpr const char* PAGE_EXTENSIONS[] = { ".htm", ".html", ".asp", ".shtml",
                                            ".js",  ".xml",  ".cgi" };

constexpr const char* LOGIN_WORDS[] = {
    "password", "pwd",   "username", "loginbutton", "submitbtn", "login(", "xmlhttp", "ajax",
    ".open(",   ".send(", "fetch(",   "\"post\"",    "'post'",    "md5",    "sha1",    "sha256",
    "encrypt",  "btoa",   "base64",  "cookie",      "token",     "session",
};

struct Entity
{
    const char* name;
    const char* text;
};

constexpr Entity ENTITIES[] = {
    { "nbsp", " " }, { "amp", "&" }, { "lt", "<" }, { "gt", ">" }, { "quot", "\"" },
};

static bool send_get(WebSession& web, const std::string& path, bool log_in, WebReply& reply);
static bool set_login(WebSession& web, HINTERNET request);
static bool read_reply(WebSession& web, HINTERNET request, WebReply& reply);
static std::string query_header(HINTERNET request, DWORD header);
static void set_error(WebSession& web, const char* what);
static std::string lower(std::string_view text);
static bool ends_with(const std::string& text, const char* ending);
static std::string decode_entities(std::string_view text);
static std::string tidy(std::string_view text);
static bool attribute_value(std::string_view tag, const char* name, std::string& value);
static size_t skip_element(const std::string& lowered, size_t tag_start, const char* name);
static void add_link(const std::string& link, const std::string& text, const std::string& host,
                     const std::string& page_path, std::vector<WebLink>& links);
static void find_quoted_pages(const std::string& html, const std::string& host,
                              const std::string& page_path, std::vector<WebLink>& links);
static bool parse_number(std::string_view text, ReadValue& value);
static ReadValue find_value(const std::vector<std::string>& texts, const char* label);
static std::string find_text(const std::vector<std::string>& texts, const char* label);

bool web_open(WebSession& web, const std::string& host, int timeout_ms)
{
    web = WebSession();
    web.host = host;
    std::string name = host;
    int port = INTERNET_DEFAULT_HTTP_PORT;
    size_t colon = host.find(':');
    if (colon != std::string::npos)
    {
        name = host.substr(0, colon);
        port = atoi(host.c_str() + colon + 1);
    }
    std::vector<wchar_t> wide_name;
    if (name.empty() || port <= 0 || port > MAX_PORT || !utf8_to_wide(name, wide_name))
    {
        web.error = "not an address: " + host;
        return false;
    }

    // No proxy: the devices are on the plant network, and the login must not go anywhere else.
    web.session = WinHttpOpen(L"enip-scan", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    if (web.session == nullptr)
    {
        set_error(web, "can't start HTTP");
        return false;
    }
    if (!WinHttpSetTimeouts(web.session, timeout_ms, timeout_ms, timeout_ms, timeout_ms))
    {
        set_error(web, "can't set the timeout");
        web_close(web);
        return false;
    }
    web.connection = WinHttpConnect(web.session, wide_name.data(), (INTERNET_PORT)port, 0);
    if (web.connection == nullptr)
    {
        set_error(web, "can't prepare the connection");
        web_close(web);
        return false;
    }
    return true;
}

void web_close(WebSession& web)
{
    if (web.connection != nullptr)
    {
        WinHttpCloseHandle(web.connection);
        web.connection = nullptr;
    }
    if (web.session != nullptr)
    {
        WinHttpCloseHandle(web.session);
        web.session = nullptr;
    }
    if (!web.password.empty())
    {
        SecureZeroMemory(web.password.data(), web.password.size());
        web.password.clear();
    }
}

bool web_get(WebSession& web, const std::string& path, WebReply& reply)
{
    reply = WebReply();
    web.error.clear();
    if (web.login_refused)
    {
        web.error = "login refused before; not trying again";
        return false;
    }
    bool log_in = !web.user.empty();
    if (!send_get(web, path, log_in, reply))
    {
        return false;
    }
    if (log_in && reply.status == HTTP_UNAUTHORIZED)
    {
        web.login_refused = true;
        web.error = "login refused";
        return false;
    }
    return true;
}

void web_find_links(const std::string& html, const std::string& host,
                    const std::string& page_path, std::vector<WebLink>& links)
{
    links.clear();
    std::string lowered = lower(html);
    size_t at = 0;
    while ((at = html.find('<', at)) != std::string::npos)
    {
        size_t end = html.find('>', at);
        if (end == std::string::npos)
        {
            break;
        }
        std::string_view tag = std::string_view(html).substr(at, end - at);
        std::string link;
        if (attribute_value(tag, "href", link))
        {
            size_t close = lowered.find("</a", end);
            std::string text;
            if (lowered.compare(at, 3, "<a ") == 0 && close != std::string::npos)
            {
                std::vector<std::string> texts;
                web_page_texts(html.substr(end + 1, close - end - 1), texts);
                for (const std::string& part : texts)
                {
                    text += (text.empty() ? "" : " ") + part;
                }
            }
            add_link(link, text, host, page_path, links);
        }
        else if (attribute_value(tag, "src", link))
        {
            add_link(link, "", host, page_path, links);
        }
        at = end + 1;
    }
    find_quoted_pages(html, host, page_path, links);
}

bool web_resolve(const std::string& link, const std::string& host, const std::string& page_path,
                 std::string& path)
{
    std::string target = tidy(decode_entities(link));
    size_t fragment = target.find('#');
    if (fragment != std::string::npos)
    {
        target.resize(fragment);
    }
    std::string own = "http://" + lower(host);
    if (lower(target).compare(0, own.size(), own) == 0 &&
        (target.size() == own.size() || target[own.size()] == '/'))
    {
        target = target.size() == own.size() ? "/" : target.substr(own.size());
    }
    size_t query = target.find('?');
    size_t scheme = target.find(':');
    if (target.empty() || target.compare(0, 2, "//") == 0 ||
        (scheme != std::string::npos && scheme < query))
    {
        return false;
    }

    std::string file = target.substr(0, query);
    std::string rest = query == std::string::npos ? "" : target.substr(query);
    std::string page = page_path.substr(0, page_path.find('?'));
    if (file.empty())
    {
        file = page;
    }
    else if (file[0] != '/')
    {
        file = page.substr(0, page.rfind('/') + 1) + file;
    }

    // Take out "." and ".." folders.
    std::vector<std::string> parts;
    size_t at = 1;
    while (at <= file.size())
    {
        size_t slash = std::min(file.find('/', at), file.size());
        std::string part = file.substr(at, slash - at);
        if (part == "..")
        {
            if (!parts.empty())
            {
                parts.pop_back();
            }
        }
        else if (part != ".")
        {
            parts.push_back(part);
        }
        at = slash + 1;
    }
    path.clear();
    for (const std::string& part : parts)
    {
        path += "/" + part;
    }
    if (path.empty())
    {
        path = "/";
    }
    for (const char* extension : SKIPPED_EXTENSIONS)
    {
        if (ends_with(lower(path), extension))
        {
            return false;
        }
    }

    std::string whole = path + rest;
    path.clear();
    for (char letter : whole)
    {
        if ((unsigned char)letter < ' ')
        {
            return false;
        }
        path += letter == ' ' ? std::string("%20") : std::string(1, letter);
    }
    return true;
}

bool web_link_is_safe(const WebLink& link)
{
    std::string path = lower(link.path);
    std::string text = lower(link.text);
    // An escaped letter could hide a word; only an escaped space is expected.
    for (size_t at = path.find('%'); at != std::string::npos; at = path.find('%', at + 1))
    {
        if (path.compare(at, 3, "%20") != 0 && path.compare(at, 3, "%2f") != 0)
        {
            return false;
        }
    }
    for (const char* word : UNSAFE_WORDS)
    {
        if (path.find(word) != std::string::npos || text.find(word) != std::string::npos)
        {
            return false;
        }
    }
    return true;
}

int web_password_fields(const std::string& html)
{
    std::string lowered = lower(html);
    int count = 0;
    size_t at = 0;
    while ((at = lowered.find("<input", at)) != std::string::npos)
    {
        size_t end = std::min(lowered.find('>', at), lowered.size());
        std::string type;
        if (attribute_value(std::string_view(lowered).substr(at, end - at), "type", type) &&
            type == "password")
        {
            count++;
        }
        at = end;
    }
    return count;
}

std::string web_login_lines(const std::string& text)
{
    std::vector<std::string> lines;
    std::vector<bool> keep;
    size_t at = 0;
    while (at < text.size())
    {
        size_t end = std::min(text.find('\n', at), text.size());
        lines.push_back(tidy(std::string_view(text).substr(at, end - at)));
        at = end + 1;
    }
    keep.assign(lines.size(), false);
    for (size_t i = 0; i < lines.size(); i++)
    {
        std::string lowered = lower(lines[i]);
        for (const char* word : LOGIN_WORDS)
        {
            if (lowered.find(word) == std::string::npos)
            {
                continue;
            }
            size_t first = i > LOGIN_LINE_CONTEXT ? i - LOGIN_LINE_CONTEXT : 0;
            for (size_t j = first; j <= i + LOGIN_LINE_CONTEXT && j < lines.size(); j++)
            {
                keep[j] = true;
            }
            break;
        }
    }
    std::string out;
    for (size_t i = 0; i < lines.size(); i++)
    {
        if (keep[i] && !lines[i].empty())
        {
            out += std::to_string(i + 1) + ": " + lines[i].substr(0, MAX_LOGIN_LINE) +
                   (lines[i].size() > MAX_LOGIN_LINE ? " ..." : "") + "\n";
        }
    }
    return out;
}

void web_page_texts(const std::string& html, std::vector<std::string>& texts)
{
    texts.clear();
    std::string lowered = lower(html);
    size_t at = 0;
    while (at < html.size())
    {
        size_t tag = std::min(html.find('<', at), html.size());
        std::string text = tidy(decode_entities(std::string_view(html).substr(at, tag - at)));
        if (!text.empty())
        {
            texts.push_back(text);
        }
        if (tag == html.size())
        {
            break;
        }
        if (lowered.compare(tag, 4, "<!--") == 0)
        {
            size_t end = html.find("-->", tag);
            at = end == std::string::npos ? html.size() : end + 3;
            continue;
        }
        at = skip_element(lowered, tag, "script");
        if (at == tag)
        {
            at = skip_element(lowered, tag, "style");
        }
        if (at == tag)
        {
            size_t end = html.find('>', tag);
            at = end == std::string::npos ? html.size() : end + 1;
        }
    }
}

bool web_parse_connections(const std::string& html, WebConnections& out)
{
    std::vector<std::string> texts;
    web_page_texts(html, texts);
    out = WebConnections();
    out.message_current = find_value(texts, "current cip msg connections");
    out.message_limit = find_value(texts, "cip msg connection limit");
    out.message_max = find_value(texts, "max msg connections observed");
    out.io_current = find_value(texts, "current cip i/o connections");
    out.io_limit = find_value(texts, "cip i/o connection limit");
    out.io_max = find_value(texts, "max i/o connections observed");
    out.uptime = find_text(texts, "module uptime");
    out.cpu = find_text(texts, "cpu utilization");
    return out.message_current.valid || out.message_limit.valid || out.message_max.valid ||
           out.io_current.valid || out.io_limit.valid || out.io_max.valid;
}

static bool send_get(WebSession& web, const std::string& path, bool log_in, WebReply& reply)
{
    reply = WebReply();
    std::vector<wchar_t> wide_path;
    if (!utf8_to_wide(path, wide_path))
    {
        web.error = "the address isn't valid text";
        return false;
    }
    HINTERNET request = WinHttpOpenRequest(web.connection, L"GET", wide_path.data(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (request == nullptr)
    {
        set_error(web, "can't prepare the request");
        return false;
    }

    // Never offer the Windows account's own login, and never follow a redirect unseen.
    DWORD logon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    bool ok = WinHttpSetOption(request, WINHTTP_OPTION_AUTOLOGON_POLICY, &logon, sizeof(logon)) &&
              WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirects,
                               sizeof(redirects));
    if (!ok)
    {
        set_error(web, "can't set up the request");
    }
    ok = ok && read_reply(web, request, reply);
    if (ok && log_in && reply.status == HTTP_UNAUTHORIZED)
    {
        // The same request again, now with the login the device just asked for.
        ok = set_login(web, request) && read_reply(web, request, reply);
    }
    WinHttpCloseHandle(request);
    return ok;
}

static bool set_login(WebSession& web, HINTERNET request)
{
    DWORD supported = 0;
    DWORD first = 0;
    DWORD target = 0;
    if (!WinHttpQueryAuthSchemes(request, &supported, &first, &target) ||
        target != WINHTTP_AUTH_TARGET_SERVER)
    {
        web.error = "the device asks for a login of an unknown kind";
        return false;
    }
    DWORD scheme = 0;
    if ((supported & WINHTTP_AUTH_SCHEME_DIGEST) != 0)
    {
        scheme = WINHTTP_AUTH_SCHEME_DIGEST;
    }
    else if ((supported & WINHTTP_AUTH_SCHEME_BASIC) != 0)
    {
        scheme = WINHTTP_AUTH_SCHEME_BASIC;
    }
    else
    {
        web.error = "the device asks for a login that is neither Basic nor Digest";
        return false;
    }

    std::vector<wchar_t> user;
    std::vector<wchar_t> password;
    if (!utf8_to_wide(web.user, user) || !utf8_to_wide(web.password, password))
    {
        web.error = "the login isn't valid text";
        return false;
    }
    bool ok = WinHttpSetCredentials(request, WINHTTP_AUTH_TARGET_SERVER, scheme, user.data(),
                                    password.data(), nullptr);
    if (!ok)
    {
        set_error(web, "can't use the login");
    }
    SecureZeroMemory(password.data(), password.size() * sizeof(wchar_t));
    return ok;
}

static bool read_reply(WebSession& web, HINTERNET request, WebReply& reply)
{
    reply = WebReply();
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0,
                            0, 0) ||
        !WinHttpReceiveResponse(request, nullptr))
    {
        set_error(web, "no answer");
        return false;
    }
    reply.status = atoi(query_header(request, WINHTTP_QUERY_STATUS_CODE).c_str());
    reply.content_type = query_header(request, WINHTTP_QUERY_CONTENT_TYPE);
    reply.location = query_header(request, WINHTTP_QUERY_LOCATION);
    reply.authenticate = query_header(request, WINHTTP_QUERY_WWW_AUTHENTICATE);

    std::vector<char> part(READ_SIZE);
    while (true)
    {
        DWORD received = 0;
        if (!WinHttpReadData(request, part.data(), READ_SIZE, &received))
        {
            set_error(web, "the answer broke off");
            return false;
        }
        if (received == 0)
        {
            return true;
        }
        if (reply.body.size() + received > MAX_BODY)
        {
            web.error = "the page is over 1 MB";
            return false;
        }
        reply.body.append(part.data(), received);
    }
}

// The header's text, or "" if the reply doesn't have it.
static std::string query_header(HINTERNET request, DWORD header)
{
    DWORD size = 0;
    WinHttpQueryHeaders(request, header, WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER,
                        &size, WINHTTP_NO_HEADER_INDEX);
    if (size == 0)
    {
        return "";
    }
    std::vector<wchar_t> wide(size / sizeof(wchar_t) + 1);
    std::string text;
    if (!WinHttpQueryHeaders(request, header, WINHTTP_HEADER_NAME_BY_INDEX, wide.data(), &size,
                             WINHTTP_NO_HEADER_INDEX) ||
        !utf8_from_wide(wide.data(), text))
    {
        return "";
    }
    return text;
}

static void set_error(WebSession& web, const char* what)
{
    DWORD code = GetLastError();
    web.error = what;
    if (code == ERROR_WINHTTP_TIMEOUT)
    {
        web.error = "timed out";
    }
    else if (code == ERROR_WINHTTP_CANNOT_CONNECT)
    {
        web.error = "can't connect (web server off, or wrong address)";
    }
    else
    {
        web.error += " (Windows error " + std::to_string(code) + ")";
    }
}

static std::string lower(std::string_view text)
{
    std::string out(text);
    for (char& letter : out)
    {
        if (letter >= 'A' && letter <= 'Z')
        {
            letter = (char)(letter - 'A' + 'a');
        }
    }
    return out;
}

static bool ends_with(const std::string& text, const char* ending)
{
    std::string_view end = ending;
    return text.size() >= end.size() &&
           text.compare(text.size() - end.size(), end.size(), end) == 0;
}

static std::string decode_entities(std::string_view text)
{
    std::string out;
    size_t at = 0;
    while (at < text.size())
    {
        size_t end = text[at] == '&' ? text.find(';', at) : std::string_view::npos;
        if (end == std::string_view::npos || end - at > MAX_ENTITY)
        {
            out += text[at];
            at++;
            continue;
        }
        std::string name(text.substr(at + 1, end - at - 1));
        bool known = false;
        if (name.size() > 1 && name[0] == '#')
        {
            bool hex = name[1] == 'x' || name[1] == 'X';
            uint32_t code = (uint32_t)strtoul(name.c_str() + (hex ? 2 : 1), nullptr, hex ? 16 : 10);
            constexpr uint32_t NO_BREAK_SPACE = 0xA0;
            if (code == NO_BREAK_SPACE)
            {
                out += ' ';
                known = true;
            }
            else if (code >= ' ' && code < 0x7F)
            {
                out += (char)code;
                known = true;
            }
        }
        for (const Entity& entity : ENTITIES)
        {
            if (name == entity.name)
            {
                out += entity.text;
                known = true;
            }
        }
        if (!known)
        {
            out += text.substr(at, end - at + 1);
        }
        at = end + 1;
    }
    return out;
}

// Trims, and makes every run of white space one space.
static std::string tidy(std::string_view text)
{
    std::string out;
    bool space = false;
    for (char letter : text)
    {
        if (letter == ' ' || letter == '\t' || letter == '\r' || letter == '\n')
        {
            space = !out.empty();
            continue;
        }
        if (space)
        {
            out += ' ';
            space = false;
        }
        out += letter;
    }
    return out;
}

// The value of name=... in a tag, quoted or not. False if the tag doesn't have it.
static bool attribute_value(std::string_view tag, const char* name, std::string& value)
{
    std::string lowered = lower(tag);
    std::string_view wanted = name;
    size_t at = 0;
    while ((at = lowered.find(wanted, at)) != std::string::npos)
    {
        char before = at == 0 ? '<' : lowered[at - 1];
        size_t next = at + wanted.size();
        at = next;
        if (before != ' ' && before != '\t' && before != '\r' && before != '\n' &&
            before != '"' && before != '\'')
        {
            continue;
        }
        next = lowered.find_first_not_of(" \t\r\n", next);
        if (next == std::string::npos || lowered[next] != '=')
        {
            continue;
        }
        next = lowered.find_first_not_of(" \t\r\n", next + 1);
        if (next == std::string::npos)
        {
            return false;
        }
        if (tag[next] == '"' || tag[next] == '\'')
        {
            size_t end = std::min(tag.find(tag[next], next + 1), tag.size());
            value = tag.substr(next + 1, end - next - 1);
        }
        else
        {
            size_t end = std::min(tag.find_first_of(" \t\r\n", next), tag.size());
            value = tag.substr(next, end - next);
        }
        return true;
    }
    return false;
}

// If the tag at tag_start opens the named element, the position after its end; else tag_start.
static size_t skip_element(const std::string& lowered, size_t tag_start, const char* name)
{
    std::string open = std::string("<") + name;
    if (lowered.compare(tag_start, open.size(), open) != 0)
    {
        return tag_start;
    }
    size_t close = lowered.find(std::string("</") + name, tag_start);
    size_t end = close == std::string::npos ? close : lowered.find('>', close);
    return end == std::string::npos ? lowered.size() : end + 1;
}

// Adds a link once per address. The text seen for an address in any place counts, so a page
// named "Configuration" in one of them stays recognizable.
static void add_link(const std::string& link, const std::string& text, const std::string& host,
                     const std::string& page_path, std::vector<WebLink>& links)
{
    std::string path;
    if (!web_resolve(link, host, page_path, path))
    {
        return;
    }
    for (WebLink& known : links)
    {
        if (known.path == path)
        {
            known.text += (known.text.empty() || text.empty() ? "" : " ") + text;
            return;
        }
    }
    links.push_back({ .path = path, .text = text });
}

static void find_quoted_pages(const std::string& html, const std::string& host,
                              const std::string& page_path, std::vector<WebLink>& links)
{
    size_t start = 0;
    while ((start = html.find_first_of("\"'", start)) != std::string::npos)
    {
        size_t end = html.find_first_of("\"'<>\r\n", start + 1);
        if (end == std::string::npos)
        {
            return;
        }
        std::string text = html.substr(start + 1, end - start - 1);
        std::string file = lower(text.substr(0, text.find('?')));
        for (const char* extension : PAGE_EXTENSIONS)
        {
            if (html[end] == html[start] && file.size() > strlen(extension) &&
                ends_with(file, extension))
            {
                add_link(text, "", host, page_path, links);
                break;
            }
        }
        // The closing quote may open the next text, if this one was an apostrophe.
        start = end;
    }
}

// Reads a number at the start of text; what follows must not be part of a longer one (1.5, 1:20).
static bool parse_number(std::string_view text, ReadValue& value)
{
    size_t digits = 0;
    while (digits < text.size() && text[digits] >= '0' && text[digits] <= '9')
    {
        digits++;
    }
    if (digits == 0 || digits > MAX_DIGITS || (digits < text.size() && text[digits] != ' '))
    {
        return false;
    }
    value = { .valid = true, .value = (uint32_t)atoi(std::string(text.substr(0, digits)).c_str()) };
    return true;
}

// The number shown for a label (lower case): after it in the same text, or the next text.
static ReadValue find_value(const std::vector<std::string>& texts, const char* label)
{
    std::string_view wanted = label;
    ReadValue value;
    for (size_t i = 0; i < texts.size(); i++)
    {
        if (lower(texts[i]).compare(0, wanted.size(), wanted) != 0)
        {
            continue;
        }
        std::string_view rest = std::string_view(texts[i]).substr(wanted.size());
        size_t start = rest.find_first_not_of(" :=");
        if (start != std::string_view::npos)
        {
            if (parse_number(rest.substr(start), value))
            {
                return value;
            }
        }
        else if (i + 1 < texts.size() && parse_number(texts[i + 1], value))
        {
            return value;
        }
    }
    return value;
}

// The text right after a label (lower case), if it starts with a digit; else "".
static std::string find_text(const std::vector<std::string>& texts, const char* label)
{
    for (size_t i = 0; i + 1 < texts.size(); i++)
    {
        const std::string& next = texts[i + 1];
        if (lower(texts[i]).rfind(label, 0) == 0 && next[0] >= '0' && next[0] <= '9')
        {
            return next;
        }
    }
    return "";
}
