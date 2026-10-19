/* hmi_cli.cpp - entry point for the command line tool.
 *
 * The CLI is a plain console program, so it uses main() rather than the
 * platform entry point the editor and runtimes use.
 */

#include <stdio.h>

#include "hmi_library.h"

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    printf("hmi-cli\n");
    printf("  sqlite  %s\n", hmi_sqlite_version());
    printf("  tomlc17 %s\n", hmi_toml_version());
    return 0;
}
