#pragma once

// All printed output goes through here: diagnostics to stderr and the log file, a command's
// results to stdout. Every function but log_output_part appends a newline.

// Also writes every message to the file at path (UTF-8), each line with the local date and
// time. At 5 MB it is renamed to path.old, in place of the one before, and a new one begun.
// Returns false if it can't be written.
bool log_open_file(const char* path);

// Prefixed "info: ".
void log_info(const char* format, ...);

// Prefixed "error: ".
void log_error(const char* format, ...);

// A line of a command's result: stdout, no prefix, never in the file.
void log_output(const char* format, ...);

// The same without the newline, for a line built from pieces.
void log_output_part(const char* format, ...);
