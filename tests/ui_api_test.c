#include <errno.h>
#include <graphics.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <ui.h>

int main(void) {
    puts("UI_ERROR_DIALOG_READY");
    ui_dialog_result_t dialog = ui_error_window(
        "UI API Test", "This error window is created by the public UI API.");
    if (dialog != UI_DIALOG_OK) {
        return 1;
    }
    puts("UI_ERROR_DIALOG_CLOSED");

    ui_desktop_t desktop = {0};
    if (ui_desktop_open(&desktop, "UI API Test Desktop",
                        90, 60, 360, 220) < 0) {
        return 2;
    }
    size_t child_shortcut;
    if (ui_desktop_add_shortcut(
            &desktop, "Child App", "./child.elf", 20, 72,
            graphics_rgb(80, 120, 200), &child_shortcut) < 0 ||
        ui_desktop_add_shortcut(
            &desktop, "Bad Position", "./child.elf", 340, 72,
            graphics_rgb(80, 120, 200), &child_shortcut) != -1 ||
        errno != EINVAL) {
        ui_desktop_close(&desktop);
        return 3;
    }

    pid_t child = ui_desktop_launch_shortcut(&desktop, child_shortcut);
    int status = -1;
    if (child < 0 || waitpid(child, &status, 0) != child || status != 37) {
        ui_desktop_close(&desktop);
        return 4;
    }
    puts("UI_DESKTOP_READY");

    struct timespec delay = {0, 10000000};
    for (;;) {
        size_t activated_shortcut;
        ui_desktop_result_t result =
            ui_desktop_poll(&desktop, &activated_shortcut);
        if (result == UI_DESKTOP_CLOSED) {
            break;
        }
        if (result == UI_DESKTOP_ERROR || nanosleep(&delay, 0) < 0) {
            ui_desktop_close(&desktop);
            return 5;
        }
    }
    if (ui_desktop_close(&desktop) < 0) {
        return 6;
    }
    puts("UI_API_TEST_PASSED");
    return 0;
}
