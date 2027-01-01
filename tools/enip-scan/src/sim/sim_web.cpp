#include "sim/sim_web.hpp"

#include "log.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>

#define REALM "1734-AENTR"
#define NONCE "abc123"
constexpr const char* BASIC_ADMIN_SECRET = "Basic YWRtaW46c2VjcmV0";
constexpr const char* DIGEST_IDENTITY = "admin:" REALM ":secret";
constexpr size_t MD5_BYTES = 16;

struct Page
{
    const char* path;
    const char* body;
};

static const Page PAGES[] = {
    { "/", "<html><frameset><frame src=\"menu.htm\"><frame src=\"home.htm\"></frameset></html>" },
    { "/menu.htm",
      "<a href=\"diag/overview.asp\">Diagnostic Overview</a> <a href=\"p9.htm\">Configuration</a>"
      "<a href=\"/reset.htm\">x</a> <a href=\"http://www.ab.com/\">ab.com</a>"
      "<img src=\"logo.gif\">" },
    { "/home.htm", "<p>Home</p>" },
    { "/diag/overview.asp",
      "<table><tr><td>CIP Connection Statistics</td></tr>\n"
      "<tr><td>Current CIP MSG Connections</td><td>1</td></tr>\n"
      "<tr><td>CIP MSG Connection Limit</td><td>6</td></tr>\n"
      "<tr><td>Max MSG Connections Observed</td><td>3</td></tr>\n"
      "<tr><td>Current CIP I/O Connections</td><td>12</td></tr>\n"
      "<tr><td>CIP I/O Connection Limit</td><td>20</td></tr>\n"
      "<tr><td>Max I/O Connections Observed</td><td>14</td></tr></table>"
      "<tr><td>CPU Utilization</td><td id=\"cpu\"><div>2.1%</div></td></tr>\n"
      "<tr><td>Module Uptime</td><td><div id=\"uptime\">03h:41m:38s</div></td></tr>" },
};

static const Page LOGIN_PAGES[] = {
    { "/login.html",
      "<html><head><script src=\"login.js\"></script></head><body>\n"
      "<input name=\"username\" id=\"username\" type=\"text\">\n"
      "<input name=\"password\" id=\"newpwd1\" type=\"password\"><div id=\"loginButton2\"></div>"
      "</body></html>" },
    { "/login.js", "function a() {}\n"
                   "function login() {\n"
                   "  var request = new XMLHttpRequest();\n"
                   "  request.open(\"POST\", \"/made-up-login\", true);\n"
                   "  request.send(\"username=\" + username.value);\n"
                   "}\n" },
};

static std::string make_reply(const char* status, const char* header, const std::string& body);
static std::string header_value(const std::string& request, const char* name);
static std::string digest_field(const std::string& header, const char* name);
static bool digest_is_right(const std::string& header);
static std::string md5_hex(const std::string& text);

std::string sim_web_answer(SimWebKind kind, int port, const std::string& request)
{
    size_t method_end = request.find(' ');
    size_t path_end = request.find(' ', method_end + 1);
    if (method_end == std::string::npos || path_end == std::string::npos)
    {
        log_output("BAD request");
        return make_reply("400 Bad Request", "", "");
    }
    std::string method = request.substr(0, method_end);
    std::string path = request.substr(method_end + 1, path_end - method_end - 1);
    if (method != "GET")
    {
        log_output("BAD %s %s", method.c_str(), path.c_str());
        return make_reply("405 Method Not Allowed", "", "");
    }
    if (path == "/p9.htm" || path == "/reset.htm")
    {
        log_output("BAD %d %s", port, path.c_str());
    }

    std::string login = header_value(request, "Authorization");
    bool refused = (kind == SimWebKind::BASIC_LOGIN && login != BASIC_ADMIN_SECRET) ||
                   (kind == SimWebKind::DIGEST_LOGIN && !digest_is_right(login));
    if (refused)
    {
        log_output("%d %s %s", port, path.c_str(), login.empty() ? "no login" : "wrong login");
        return make_reply("401 Unauthorized",
                          kind == SimWebKind::BASIC_LOGIN
                              ? "WWW-Authenticate: Basic realm=\"" REALM "\"\r\n"
                              : "WWW-Authenticate: Digest realm=\"" REALM "\", nonce=\"" NONCE
                                "\", qop=\"auth\"\r\n",
                          "");
    }
    log_output("%d %s ok", port, path.c_str());

    switch (kind)
    {
        case SimWebKind::PASSWORD_CHANGE:
            return make_reply("200 OK", "",
                              "<form>New <input type=password><input type=password></form>");

        case SimWebKind::LOGIN_FORM:
            for (const Page& page : LOGIN_PAGES)
            {
                if (path == page.path)
                {
                    return make_reply("200 OK", "", page.body);
                }
            }
            return make_reply("302 Found", "Location: /login.html\r\n", "");

        case SimWebKind::HTTPS_REDIRECT:
            return make_reply("302 Found", "Location: https://127.0.0.1/\r\n", "");

        case SimWebKind::NO_LOGIN:
        case SimWebKind::BASIC_LOGIN:
        case SimWebKind::DIGEST_LOGIN:
            break;
    }
    for (const Page& page : PAGES)
    {
        if (path == page.path)
        {
            return make_reply("200 OK", "", page.body);
        }
    }
    return make_reply("404 Not Found", "", "");
}

// header is a whole header line with its line end, or empty.
static std::string make_reply(const char* status, const char* header, const std::string& body)
{
    return std::string("HTTP/1.0 ") + status + "\r\n" + header +
           "Content-Type: text/html\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\n\r\n" + body;
}

static std::string header_value(const std::string& request, const char* name)
{
    size_t name_size = strlen(name);
    size_t at = request.find("\r\n");
    while (at != std::string::npos)
    {
        at += 2;
        size_t end = request.find("\r\n", at);
        if (end != std::string::npos && end - at > name_size && request[at + name_size] == ':' &&
            _strnicmp(request.c_str() + at, name, name_size) == 0)
        {
            size_t value = request.find_first_not_of(' ', at + name_size + 1);
            return request.substr(value, end - value);
        }
        at = end;
    }
    return "";
}

// A name="value" or name=value of a Digest header.
static std::string digest_field(const std::string& header, const char* name)
{
    std::string key = std::string(name) + "=";
    size_t at = header.find(key);
    while (at != std::string::npos && at > 0 && header[at - 1] != ' ' && header[at - 1] != ',')
    {
        at = header.find(key, at + 1); // the end of a longer name, such as cnonce
    }
    if (at == std::string::npos)
    {
        return "";
    }
    at += key.size();
    if (at < header.size() && header[at] == '"')
    {
        size_t end = header.find('"', at + 1);
        return end == std::string::npos ? "" : header.substr(at + 1, end - at - 1);
    }
    return header.substr(at, header.find_first_of(", ", at) - at);
}

static bool digest_is_right(const std::string& header)
{
    if (header.empty())
    {
        return false;
    }
    std::string first = md5_hex(DIGEST_IDENTITY);
    std::string second = md5_hex("GET:" + digest_field(header, "uri"));
    std::string middle = NONCE ":" + digest_field(header, "nc") + ":" +
                         digest_field(header, "cnonce") + ":" + digest_field(header, "qop");
    return digest_field(header, "response") == md5_hex(first + ":" + middle + ":" + second);
}

static std::string md5_hex(const std::string& text)
{
    std::array<uint8_t, MD5_BYTES> hash = {};
    if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, (PUCHAR)text.data(), (ULONG)text.size(),
                   hash.data(), (ULONG)hash.size()) != 0)
    {
        return "";
    }
    std::string out;
    for (uint8_t byte : hash)
    {
        char digits[3];
        snprintf(digits, sizeof(digits), "%02x", byte);
        out += digits;
    }
    return out;
}
