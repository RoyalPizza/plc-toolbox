// PLC Enet Tool - trace file: a detailed log for troubleshooting the code
//
// Much more detail than the GUI's Log tab: every socket call, packet (hex), parse result, state
// change and error. Each program run overwrites its file (the front ends open it next to the exe).
// Every line is flushed, so the file is complete even after a crash. Stops at TRACE_MAX_BYTES.
// All calls are no-ops until trace_open(). Pure build/parse functions don't trace (selftest stays quiet).

#ifndef TRACE_HPP
#define TRACE_HPP

#include <stdint.h>
#include <wchar.h>

#define TRACE_MAX_BYTES (50L * 1024 * 1024)
#define TRACE_MAX_HEX   768                   // bytes shown per hex dump

// Opens (truncates) the trace file and writes a header. False if it can't be created.
bool trace_open(const wchar_t *path, const char *program);

// Opens <exe path without .exe>.log, e.g. bin\plc_enet_tool_cli.log. Each exe has its own file,
// so running the CLI doesn't wipe the log of a GUI that's still open.
bool trace_open_next_to_exe(const char *program);

// Path of the open trace file ("" if none), for telling the user where it is.
const wchar_t *trace_path(void);
void trace_close(void);
bool trace_on(void);

// "HH:MM:SS.mmm +sss.mmm [category] message"
void trace(const char *category, const char *fmt, ...);

// Hex dump, 16 bytes per line, after a label line
void trace_hex(const char *category, const char *label, const void *data, int len);

#endif
