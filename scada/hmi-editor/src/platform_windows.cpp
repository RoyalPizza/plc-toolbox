/* platform_windows.cpp - Windows entry point for the editor.
 *
 * Stub. There is no window yet. When one goes in it is raw Win32 here
 * (R-PLT-07, R-PLT-09), not GLFW or SDL, and this becomes a windowed app
 * driving a tick/render loop.
 */

#include <stdio.h>

#include "hmi_library.h"
#include "imgui.h"

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    printf("hmi-editor\n");
    printf("  sqlite  %s\n", hmi_sqlite_version());
    printf("  tomlc17 %s\n", hmi_toml_version());
    printf("  imgui   %s\n", ImGui::GetVersion());
    return 0;
}
