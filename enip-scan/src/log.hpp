#pragma once

#include <string>

// All program diagnostics go through here: config problems, SNMP errors, start and stop. Switch
// events (port down, reboot, ...) are not diagnostics; they go to the event log
// (event_log.hpp). Safe to call from any thread. Every function appends a newline.

// Writes every message to the file at path (UTF-8) too, each line with the local date and time.
// When the file reaches 10 MB it is moved to previous_path and a new one is started. For the GUI,
// which has no console. Returns false if the file can't be created.
bool log_open_file(const std::string& path, const std::string& previous_path);

// Stops writing to the file.
void log_close_file();

// Informational message, prefixed "info: ".
void log_info(const char* format, ...);

// Warning, prefixed "warning: ".
void log_warning(const char* format, ...);

// Error, prefixed "error: ".
void log_error(const char* format, ...);

// A result line for scripts and test runs: stdout, no prefix, not in the file.
void log_output(const char* format, ...);
