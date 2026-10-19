/* platform_windows.cpp - Windows entry point for the server runtime.
 *
 * Stub. The server stays thin: its only job is streaming raw tag values
 * over TCP (R-NET-01). No visual evaluation happens here.
 */

#include <stdio.h>

#include "hmi_library.h"

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    printf("hmi-runtime-server\n");
    printf("  sqlite  %s\n", hmi_sqlite_version());
    printf("  tomlc17 %s\n", hmi_toml_version());
    return 0;
}
