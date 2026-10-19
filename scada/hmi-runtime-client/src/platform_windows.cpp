/* platform_windows.cpp - Windows entry point for the client runtime.
 *
 * Stub. The client is the smart end of the stack: it will own the tick loop,
 * evaluate bindings, and do all visual decision making (R-NET-02).
 */

#include <stdio.h>

#include "hmi_library.h"

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    printf("hmi-runtime-client\n");
    printf("  sqlite  %s\n", hmi_sqlite_version());
    printf("  tomlc17 %s\n", hmi_toml_version());
    return 0;
}
