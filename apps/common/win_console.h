/* GUI-subsystem executables on Windows (the editor, the player): they open
 * no console window, but started from a terminal their output goes there
 * (stdout and stderr that a parent redirected are left as they are). */
#ifndef KLY_APPS_WIN_CONSOLE_H
#define KLY_APPS_WIN_CONSOLE_H

#if defined(_WIN32)
#include <stdio.h>
#include <windows.h>

static void kly_app_attach_console(void) {
    bool out = GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) != FILE_TYPE_UNKNOWN;
    bool err = GetFileType(GetStdHandle(STD_ERROR_HANDLE)) != FILE_TYPE_UNKNOWN;
    if ((out && err) || !AttachConsole(ATTACH_PARENT_PROCESS)) return;
    if (!out) freopen("CONOUT$", "w", stdout);
    if (!err) freopen("CONOUT$", "w", stderr);
}
#else
static void kly_app_attach_console(void) {}
#endif

#endif
