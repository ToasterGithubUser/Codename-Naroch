#include <graphics.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <ui.h>

static int show_launch_error(void) {
    return ui_error_window(
        "Application could not start",
        "Naroch could not load that application. Check that its ELF file is "
        "installed and valid.") == UI_DIALOG_ERROR ? -1 : 0;
}

static int run_shortcut(ui_desktop_t* desktop, size_t index) {
    pid_t child = ui_desktop_launch_shortcut(desktop, index);
    if (child < 0) {
        return show_launch_error();
    }

    int status = -1;
    if (waitpid(child, &status, 0) != child) {
        show_launch_error();
        return -1;
    }
    return status;
}

/*
 * Naroch Desktop is a persistent user-space workspace. Shortcuts and dialogs
 * use the same public UI library available to any application; the terminal
 * opens on startup to preserve the familiar first-boot workflow.
 */
int main(void) {
    struct framebuffer_info info;
    if (framebuffer_get_info(&info) < 0) {
        ui_error_window("Oops!","framebuffer_get_info couldnt get video width and height!");
        return 1;
    }
    ui_desktop_t desktop = {0};
    if (ui_desktop_open(&desktop, "Naroch Desktop", 130, 70, 500, 340) < 0) {
        ui_error_window("Desktop startup failed",
                        "The display or desktop window could not be created.");
        return 1;
    }

    size_t terminal_shortcut;
    size_t client_shortcut;
    if (ui_desktop_add_shortcut(
            &desktop, "Terminal", "./terminal.elf", 24, 58,
            graphics_rgb(44, 104, 180), &terminal_shortcut) < 0 ||
        ui_desktop_add_shortcut(
            &desktop, "Window Demo", "./client.elf", 116, 58,
            graphics_rgb(48, 145, 88), &client_shortcut) < 0) {
        ui_error_window("Desktop setup failed",
                        "Naroch could not create its application shortcuts.");
        ui_desktop_close(&desktop);
        return 2;
    }

    puts("CLASSIC_DESKTOP_READY");
    int terminal_status = run_shortcut(&desktop, terminal_shortcut);
    if (terminal_status < 0) {
        ui_desktop_close(&desktop);
        return 3;
    }
    puts("DESKTOP_SHORTCUTS_READY");

    struct timespec delay = {0, 10000000};
    int running = 1;
    while (running) {
        size_t selected = 0;
        ui_desktop_result_t result = ui_desktop_poll(&desktop, &selected);
        if (result == UI_DESKTOP_CLOSED) {
            running = 0;
        } else if (result == UI_DESKTOP_SHORTCUT_ACTIVATED) {
            int status = run_shortcut(&desktop, selected);
            if (status < 0) {
                ui_desktop_close(&desktop);
                return 4;
            }
        } else if (result == UI_DESKTOP_ERROR) {
            ui_error_window("Desktop input failed",
                            "Naroch could not read desktop input.");
            ui_desktop_close(&desktop);
            return 5;
        } else if (nanosleep(&delay, 0) < 0) {
            ui_desktop_close(&desktop);
            return 6;
        }
    }

    puts("Classic desktop window closed.");
    return ui_desktop_close(&desktop) < 0 ? 7 : 0;
}
