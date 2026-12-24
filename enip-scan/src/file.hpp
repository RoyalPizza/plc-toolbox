#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

// Opens a file by UTF-8 path with a _wfopen mode (L"rb", L"ab", ...), so non-ASCII paths work.
// Returns nullptr if it can't. The caller closes it in the same function.
FILE* file_open(const std::string& path, const wchar_t* mode);

// Reads a whole file into memory. path is UTF-8. Returns false if the file can't be opened or
// read (nothing is logged: a missing file is often expected).
bool file_read_all(const std::string& path, std::string& out);

// Writes text to path, replacing the file if it exists, through a temporary file next to it, so
// a failed write never leaves half a file. Logs and returns false on failure.
bool file_write_all(const std::string& path, const std::string& text);

// True if a file (not a folder) exists at path (UTF-8).
bool file_exists(const std::string& path);

// The file's last-write time (FILETIME as one number) and size. Returns false if it doesn't
// exist.
bool file_stamp(const std::string& path, uint64_t& write_time, uint64_t& size);

// Creates a folder (and its parents) if it doesn't exist. Returns false if it can't.
bool file_make_folder(const std::string& path);

// The folder the running executable is in, with a trailing backslash, or "" if unknown.
std::string file_executable_folder();

// The full path of the running executable, or "" if unknown.
std::string file_executable_path();

// The Windows folder (e.g. C:\Windows\), with a trailing backslash, or "" if unknown.
std::string file_windows_folder();

// %LOCALAPPDATA%\enip-scan\ (trailing backslash), created if missing; the executable's folder if
// that can't be used.
std::string file_app_data_folder();

// The folder part of path, with a trailing backslash; "" if path has no folder.
std::string file_folder_of(const std::string& path);

// True if path starts with a drive letter, a UNC prefix or a backslash.
bool file_is_absolute(const std::string& path);
