// PLC Enet Tool - simple INI text: [section], key=value, ; or # comments
//
// Works on text only (no file I/O), so selftest can check it. Values are plain text: no quoting or
// escapes. Keys before any [section] belong to section "". Unknown keys are kept when rewriting;
// comments are not. Reference: docs/enet-tool-design.md section 6.9.

#ifndef INI_HPP
#define INI_HPP

#define INI_MAX_ENTRIES 64
#define INI_MAX_NAME    64
#define INI_MAX_VALUE   256

struct IniEntry
{
    char section[INI_MAX_NAME];
    char key[INI_MAX_NAME];
    char value[INI_MAX_VALUE];
};

struct Ini
{
    IniEntry entries[INI_MAX_ENTRIES];
    int      count;
};

void ini_clear(Ini *ini);

// Adds the text's entries to ini (a later key replaces an earlier one). Lines that are malformed or
// too long are skipped. Returns false only if the table filled up.
bool ini_parse(Ini *ini, const char *text, int len);

// Writes ini as text. Returns the length, or -1 if cap is too small.
int ini_format(const Ini *ini, char *out, int cap);

const char *ini_get(const Ini *ini, const char *section, const char *key, const char *fallback);
int         ini_get_int(const Ini *ini, const char *section, const char *key, int fallback);

// Adds or replaces. False if the table is full or a name/value is too long.
bool ini_set(Ini *ini, const char *section, const char *key, const char *value);
bool ini_set_int(Ini *ini, const char *section, const char *key, int value);

#endif
