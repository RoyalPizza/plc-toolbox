// PLC Enet Tool - trace file

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

#include "net.hpp"
#include "trace.hpp"

static FILE    *g_file;
static long     g_bytes;
static bool     g_capped;
static timespec g_start;

bool trace_on(void)
{
    return g_file != NULL;
}

// Writes one finished line, keeping count against the size cap.
static void write_line(const char *line)
{
    if (!g_file || g_capped)
        return;

    int len = (int)strlen(line);
    if (g_bytes + len > TRACE_MAX_BYTES)
    {
        fputs("*** trace file size limit reached; nothing more is written ***\n", g_file);
        fflush(g_file);
        g_capped = true;
        return;
    }
    fputs(line, g_file);
    fflush(g_file);
    g_bytes += len;
}

static void vtrace(const char *category, const char *fmt, va_list args)
{
    if (!g_file || g_capped)
        return;

    timespec now;
    timespec_get(&now, TIME_UTC);
    struct tm local;
    localtime_s(&local, &now.tv_sec);

    double since = (double)(now.tv_sec - g_start.tv_sec) + (now.tv_nsec - g_start.tv_nsec) / 1e9;

    char line[4096];
    int  n = snprintf(line, sizeof(line), "%02d:%02d:%02d.%03ld %+9.3f [%-7s] ", local.tm_hour, local.tm_min,
                      local.tm_sec, now.tv_nsec / 1000000, since, category);
    if (n < 0 || n >= (int)sizeof(line))
        return;
    int m = vsnprintf(line + n, sizeof(line) - n - 1, fmt, args);
    if (m < 0)
        return;
    n += (m < (int)sizeof(line) - n - 1) ? m : (int)sizeof(line) - n - 2;

    // one message per line: keep embedded newlines readable
    for (int i = 0; i < n; i++)
    {
        if (line[i] == '\n' && i < n - 1)
            line[i] = '|';
        if (line[i] == '\r')
            line[i] = ' ';
    }
    line[n++] = '\n';
    line[n] = 0;
    write_line(line);
}

void trace(const char *category, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vtrace(category, fmt, args);
    va_end(args);
}

void trace_hex(const char *category, const char *label, const void *data, int len)
{
    if (!g_file || g_capped)
        return;

    const uint8_t *p = (const uint8_t *)data;
    int            shown = (len < TRACE_MAX_HEX) ? len : TRACE_MAX_HEX;

    trace(category, "%s (%d bytes%s)", label, len, shown < len ? ", truncated" : "");

    for (int i = 0; i < shown; i += 16)
    {
        char hex[16 * 3 + 1] = "";
        char ascii[17] = "";
        int  h = 0;
        for (int j = 0; j < 16; j++)
        {
            if (i + j < shown)
            {
                h += snprintf(hex + h, sizeof(hex) - h, "%02X ", p[i + j]);
                ascii[j] = (p[i + j] >= 32 && p[i + j] < 127) ? (char)p[i + j] : '.';
            }
            else
            {
                h += snprintf(hex + h, sizeof(hex) - h, "   ");
                ascii[j] = ' ';
            }
        }
        char line[160];
        snprintf(line, sizeof(line), "                           %04X  %s %s\n", i, hex, ascii);
        write_line(line);
    }
}

static wchar_t g_path[512];

const wchar_t *trace_path(void)
{
    return g_file ? g_path : L"";
}

bool trace_open_next_to_exe(const char *program)
{
    wchar_t path[512];
    if (!net_exe_path(path, 500))      // room left for ".log"
        return false;

    // swap the extension for .log
    wchar_t *slash = wcsrchr(path, L'\\');
    wchar_t *dot = wcsrchr(path, L'.');
    if (dot && (!slash || dot > slash))
        *dot = 0;
    wcscat_s(path, sizeof(path) / sizeof(path[0]), L".log");

    return trace_open(path, program);
}

bool trace_open(const wchar_t *path, const char *program)
{
    trace_close();

    if (_wfopen_s(&g_file, path, L"wb") != 0 || !g_file)
    {
        g_file = NULL;
        return false;
    }
    wcscpy_s(g_path, sizeof(g_path) / sizeof(g_path[0]), path);
    g_bytes = 0;
    g_capped = false;
    timespec_get(&g_start, TIME_UTC);

    struct tm local;
    localtime_s(&local, &g_start.tv_sec);

    char line[512];
    snprintf(line, sizeof(line),
             "PLC Enet Tool trace: %s\n"
             "Started %04d-%02d-%02d %02d:%02d:%02d. Built %s %s (%s).\n"
             "Columns: local time, seconds since start, category, message. Overwritten at every start.\n\n",
             program, local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec,
             __DATE__, __TIME__,
#ifdef _DEBUG
             "debug"
#else
             "release"
#endif
    );
    write_line(line);
    return true;
}

void trace_close(void)
{
    if (!g_file)
        return;
    trace("trace", "closing");
    fclose(g_file);
    g_file = NULL;
}
