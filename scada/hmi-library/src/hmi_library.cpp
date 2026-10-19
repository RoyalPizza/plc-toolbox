/* hmi_library.cpp - placeholder implementation.
 *
 * The only reason this file exists right now is to give the static library
 * something to contain and to prove that both third-party dependencies
 * compile and link. Replace it as the real project model goes in.
 */

#include "hmi_library.h"

#include "sqlite3.h"
#include "tomlc17.h"

const char *hmi_sqlite_version(void)
{
    return sqlite3_libversion();
}

const char *hmi_toml_version(void)
{
    return TOMLC17_RELEASE_AFTER;
}
