#include "log.hpp"

#include "utf8.hpp"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <string>

constexpr int MAX_MESSAGE = 1024;
constexpr long MAX_LOG_BYTES = 5 * 1024 * 1024;

static std::wstring log_path; // empty until log_open_file

static void write_message(const char* prefix, const char* format, va_list args);
static void begin_anew_if_full(long size);

bool log_open_file(const char* path)
{
    std::wstring wide_path = utf8_to_wide(path);
    FILE* file = _wfopen(wide_path.c_str(), L"ab");
    if (file == nullptr)
    {
        return false;
    }
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fclose(file);
    log_path = wide_path;
    begin_anew_if_full(size);
    return true;
}

// The full file becomes the old one, in place of the one there was.
static void begin_anew_if_full(long size)
{
    if (size > MAX_LOG_BYTES)
    {
        MoveFileExW(log_path.c_str(), (log_path + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
    }
}

void log_info(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    write_message("info: ", format, args);
    va_end(args);
}

void log_error(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    write_message("error: ", format, args);
    va_end(args);
}

void log_output(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    putchar('\n');
}

void log_output_part(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
}

static void write_message(const char* prefix, const char* format, va_list args)
{
    char message[MAX_MESSAGE];
    vsnprintf(message, sizeof(message), format, args);
    fprintf(stderr, "%s%s\n", prefix, message);

    if (log_path.empty())
    {
        return;
    }
    FILE* file = _wfopen(log_path.c_str(), L"ab");
    if (file == nullptr)
    {
        return; // the log can't report its own failure
    }
    SYSTEMTIME now;
    GetLocalTime(&now);
    fprintf(file, "%04d-%02d-%02d %02d:%02d:%02d.%03d %s%s\n", now.wYear, now.wMonth, now.wDay,
            now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, prefix, message);
    long size = ftell(file);
    fclose(file);
    begin_anew_if_full(size);
}
