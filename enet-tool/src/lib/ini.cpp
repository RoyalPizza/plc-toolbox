// PLC Enet Tool - simple INI text

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ini.hpp"

void ini_clear(Ini *ini)
{
    memset(ini, 0, sizeof(*ini));
}

static bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Copies [begin, end) trimmed into out. False if it doesn't fit.
static bool copy_trimmed(const char *begin, const char *end, char *out, int cap)
{
    while (begin < end && is_space(*begin))
        begin++;
    while (end > begin && is_space(end[-1]))
        end--;

    int len = (int)(end - begin);
    if (len >= cap)
        return false;
    memcpy(out, begin, len);
    out[len] = 0;
    return true;
}

static IniEntry *find(Ini *ini, const char *section, const char *key)
{
    for (int i = 0; i < ini->count; i++)
    {
        if (strcmp(ini->entries[i].section, section) == 0 && strcmp(ini->entries[i].key, key) == 0)
            return &ini->entries[i];
    }
    return NULL;
}

bool ini_set(Ini *ini, const char *section, const char *key, const char *value)
{
    if (strlen(section) >= INI_MAX_NAME || strlen(key) >= INI_MAX_NAME || strlen(value) >= INI_MAX_VALUE || !key[0])
        return false;

    IniEntry *e = find(ini, section, key);
    if (!e)
    {
        if (ini->count >= INI_MAX_ENTRIES)
            return false;
        e = &ini->entries[ini->count++];
        snprintf(e->section, sizeof(e->section), "%s", section);
        snprintf(e->key, sizeof(e->key), "%s", key);
    }
    snprintf(e->value, sizeof(e->value), "%s", value);
    return true;
}

bool ini_set_int(Ini *ini, const char *section, const char *key, int value)
{
    char text[16];
    snprintf(text, sizeof(text), "%d", value);
    return ini_set(ini, section, key, text);
}

const char *ini_get(const Ini *ini, const char *section, const char *key, const char *fallback)
{
    IniEntry *e = find((Ini *)ini, section, key);
    return e ? e->value : fallback;
}

int ini_get_int(const Ini *ini, const char *section, const char *key, int fallback)
{
    const char *text = ini_get(ini, section, key, NULL);
    if (!text || !text[0])
        return fallback;

    char *end = NULL;
    long  value = strtol(text, &end, 10);
    return (*end == 0) ? (int)value : fallback;
}

bool ini_parse(Ini *ini, const char *text, int len)
{
    char        section[INI_MAX_NAME] = "";
    const char *p = text;
    const char *end = text + len;

    while (p < end)
    {
        const char *line = p;
        while (p < end && *p != '\n')
            p++;
        const char *line_end = p;
        if (p < end)
            p++;

        // skip leading space
        while (line < line_end && is_space(*line))
            line++;
        if (line == line_end || *line == ';' || *line == '#')
            continue;

        if (*line == '[')
        {
            const char *close = line + 1;
            while (close < line_end && *close != ']')
                close++;
            if (close < line_end)
            {
                char name[INI_MAX_NAME];
                if (copy_trimmed(line + 1, close, name, sizeof(name)))
                    snprintf(section, sizeof(section), "%s", name);
            }
            continue;
        }

        const char *eq = line;
        while (eq < line_end && *eq != '=')
            eq++;
        if (eq == line_end)
            continue;

        char key[INI_MAX_NAME], value[INI_MAX_VALUE];
        if (!copy_trimmed(line, eq, key, sizeof(key)) || !key[0])
            continue;
        if (!copy_trimmed(eq + 1, line_end, value, sizeof(value)))
            continue;

        if (!ini_set(ini, section, key, value))
            return false;
    }
    return true;
}

int ini_format(const Ini *ini, char *out, int cap)
{
    int used = 0;

    // sections in order of first appearance, "" first
    for (int s = -1; s < ini->count; s++)
    {
        const char *section = (s < 0) ? "" : ini->entries[s].section;

        if (s >= 0)
        {
            if (!section[0])
                continue;
            bool seen = false;
            for (int k = 0; k < s; k++)
            {
                if (strcmp(ini->entries[k].section, section) == 0)
                    seen = true;
            }
            if (seen)
                continue;

            int n = snprintf(out + used, cap - used, "%s[%s]\n", used ? "\n" : "", section);
            if (n < 0 || n >= cap - used)
                return -1;
            used += n;
        }

        for (int i = 0; i < ini->count; i++)
        {
            if (strcmp(ini->entries[i].section, section) != 0)
                continue;
            int n = snprintf(out + used, cap - used, "%s=%s\n", ini->entries[i].key, ini->entries[i].value);
            if (n < 0 || n >= cap - used)
                return -1;
            used += n;
        }
    }
    return used;
}
