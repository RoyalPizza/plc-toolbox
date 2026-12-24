#include "log.hpp"

#include "utf8.hpp"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

constexpr size_t MESSAGE_BUFFER_SIZE = 4096;
constexpr long long LOG_FILE_LIMIT = 10 * 1024 * 1024; // then the file moves to previous_path

// The process has one log: genuinely single-instance. The lock keeps lines from different
// threads whole and in order.
static SRWLOCK log_lock = SRWLOCK_INIT;
static std::string log_file_path;
static std::string log_previous_path;

static void log_write(FILE* stream, const char* prefix, const char* format, va_list arguments);
static void append_to_file(const char* prefix, const char* message);
static void rotate_if_full();

bool log_open_file(const std::string& path, const std::string& previous_path)
{
    std::vector<wchar_t> wide_path;
    if (!utf8_to_wide(path, wide_path))
    {
        return false;
    }

    FILE* file = _wfopen(wide_path.data(), L"ab");
    if (file == nullptr)
    {
        return false;
    }
    fclose(file);

    AcquireSRWLockExclusive(&log_lock);
    log_file_path = path;
    log_previous_path = previous_path;
    ReleaseSRWLockExclusive(&log_lock);
    return true;
}

void log_close_file()
{
    AcquireSRWLockExclusive(&log_lock);
    log_file_path.clear();
    ReleaseSRWLockExclusive(&log_lock);
}

void log_info(const char* format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    log_write(stderr, "info: ", format, arguments);
    va_end(arguments);
}

void log_warning(const char* format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    log_write(stderr, "warning: ", format, arguments);
    va_end(arguments);
}

void log_error(const char* format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    log_write(stderr, "error: ", format, arguments);
    va_end(arguments);
}

void log_output(const char* format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    AcquireSRWLockExclusive(&log_lock);
    vfprintf(stdout, format, arguments);
    fputc('\n', stdout);
    fflush(stdout);
    ReleaseSRWLockExclusive(&log_lock);
    va_end(arguments);
}

static void log_write(FILE* stream, const char* prefix, const char* format, va_list arguments)
{
    // Most messages fit the stack buffer; longer ones are formatted again at their full size.
    va_list second_pass;
    va_copy(second_pass, arguments);
    char buffer[MESSAGE_BUFFER_SIZE];
    int needed = vsnprintf(buffer, sizeof(buffer), format, arguments);
    std::string message = needed >= 0 ? buffer : "(bad log format)";
    if (needed >= (int)sizeof(buffer))
    {
        std::vector<char> large((size_t)needed + 1);
        vsnprintf(large.data(), large.size(), format, second_pass);
        message = large.data();
    }
    va_end(second_pass);

    AcquireSRWLockExclusive(&log_lock);
    fputs(prefix, stream);
    fputs(message.c_str(), stream);
    fputc('\n', stream);
    if (!log_file_path.empty())
    {
        append_to_file(prefix, message.c_str());
    }
    ReleaseSRWLockExclusive(&log_lock);
}

// Called with the lock held. The file is opened for each message, so no FILE* outlives a call
// and a crash loses nothing already logged.
static void append_to_file(const char* prefix, const char* message)
{
    rotate_if_full();

    std::vector<wchar_t> wide_path;
    if (!utf8_to_wide(log_file_path, wide_path))
    {
        return;
    }
    FILE* file = _wfopen(wide_path.data(), L"ab");
    if (file == nullptr)
    {
        return;
    }

    SYSTEMTIME now;
    GetLocalTime(&now);
    fprintf(file, "%04d-%02d-%02d %02d:%02d:%02d.%03d %s%s\n", now.wYear, now.wMonth, now.wDay,
            now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, prefix, message);
    fclose(file);
}

// The app runs for months: a full file moves aside (replacing the one before) instead of
// growing forever.
static void rotate_if_full()
{
    std::vector<wchar_t> wide_path;
    std::vector<wchar_t> wide_previous;
    if (!utf8_to_wide(log_file_path, wide_path) || !utf8_to_wide(log_previous_path, wide_previous))
    {
        return;
    }

    WIN32_FILE_ATTRIBUTE_DATA attributes;
    if (!GetFileAttributesExW(wide_path.data(), GetFileExInfoStandard, &attributes))
    {
        return;
    }
    long long size = ((long long)attributes.nFileSizeHigh << 32) | attributes.nFileSizeLow;
    if (size < LOG_FILE_LIMIT || log_previous_path.empty())
    {
        return;
    }
    MoveFileExW(wide_path.data(), wide_previous.data(), MOVEFILE_REPLACE_EXISTING);
}
