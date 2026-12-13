#define LUNAR_HOST_PREVIEW 1
#include <stdio.h>
#include "../kernel.c"

const uint32_t g_wallpaper_width = 1;
const uint32_t g_wallpaper_height = 1;
const uint16_t g_wallpaper_rgb565[] = {0};
static uint32_t framebuffer[1920 * 1080];

int audio_hda_init(void) { return 0; }
void audio_hda_set_volume(unsigned int percent) { (void)percent; }
int audio_hda_beep_start(unsigned int frequency_code)
{
    (void)frequency_code;
    return 0;
}
void audio_hda_beep_stop(void) {}
int net_e1000_init(void) { return 0; }
void net_e1000_poll(void) {}
int net_e1000_has_lease(void) { return 0; }
void net_e1000_get_ipv4(unsigned char out[4])
{
    out[0] = out[1] = out[2] = out[3] = 0;
}
int net_e1000_link_up(void) { return 0; }

static int fail(const char *message)
{
    fprintf(stderr, "desktop test failed: %s\n", message);
    return 1;
}

int main(void)
{
    int item;
    int x;
    int y;

    g_width = 1920;
    g_height = 1080;
    g_pitch = 1920;
    g_fb = framebuffer;
    g_desktop_active = 1;
    g_window_z_count = 0;
    g_hello_window_w = 640;
    g_hello_window_h = 480;
    g_hello_window_x = 680;
    g_hello_window_y = 270;

    hello_window_open();
    file_manager_open(FILE_MANAGER_VIEW_USER);
    if (g_hello_window_minimized || g_file_manager_minimized ||
        desktop_window_top() != DESKTOP_WINDOW_FILES) {
        return fail("opening a second window must preserve and raise both apps");
    }
    desktop_window_close(DESKTOP_WINDOW_FILES);
    if (!g_hello_window_visible || g_hello_window_minimized ||
        desktop_window_top() != DESKTOP_WINDOW_HELLO) {
        return fail("closing the top window must reveal the prior window");
    }

    browser_window_open();
    notepad_window_open();
    if (desktop_window_top() != DESKTOP_WINDOW_NOTEPAD ||
        g_browser_minimized || g_hello_window_minimized) {
        return fail("launchers must raise apps without minimizing others");
    }
    desktop_window_close(DESKTOP_WINDOW_NOTEPAD);
    if (desktop_window_top() != DESKTOP_WINDOW_BROWSER) {
        return fail("closing the notepad must restore the previous app");
    }

    desktop_window_close(DESKTOP_WINDOW_BROWSER);
    desktop_window_close(DESKTOP_WINDOW_HELLO);
    g_start_menu_open = 1;
    g_programs_menu_open = 1;
    x = desktop_programs_x() + 40;
    for (item = 0; item < 4; ++item) {
        y = desktop_programs_y() + DESKTOP_PROGRAMS_PAD +
            item * DESKTOP_PROGRAMS_ROW_H + 12;
        if (desktop_program_item_at(x, y) != item) {
            return fail("start menu program rows must be hit-testable");
        }
    }
    y = desktop_programs_y() + DESKTOP_PROGRAMS_PAD + 12;
    desktop_click(x, y);
    if (!g_file_manager_visible ||
        desktop_window_top() != DESKTOP_WINDOW_FILES) {
        return fail("the Start menu must launch File Manager");
    }

    g_start_menu_open = 1;
    g_programs_menu_open = 1;
    y = desktop_programs_y() + DESKTOP_PROGRAMS_PAD +
        DESKTOP_PROGRAMS_ROW_H + 12;
    desktop_click(x, y);
    if (!g_hello_window_visible || g_file_manager_minimized ||
        desktop_window_top() != DESKTOP_WINDOW_HELLO) {
        return fail("the Start menu must raise Hello without minimizing Files");
    }
    desktop_window_close(DESKTOP_WINDOW_HELLO);
    if (desktop_window_top() != DESKTOP_WINDOW_FILES) {
        return fail("closing Hello must reveal File Manager");
    }

    g_start_menu_open = 1;
    g_programs_menu_open = 1;
    y = desktop_programs_y() + DESKTOP_PROGRAMS_PAD +
        2 * DESKTOP_PROGRAMS_ROW_H + 12;
    desktop_click(x, y);
    if (!g_browser_open || desktop_window_top() != DESKTOP_WINDOW_BROWSER) {
        return fail("the Start menu must launch the browser");
    }

    g_start_menu_open = 1;
    g_programs_menu_open = 1;
    y = desktop_programs_y() + DESKTOP_PROGRAMS_PAD +
        3 * DESKTOP_PROGRAMS_ROW_H + 12;
    desktop_click(x, y);
    if (!g_notepad_visible ||
        desktop_window_top() != DESKTOP_WINDOW_NOTEPAD ||
        g_browser_minimized) {
        return fail("the Start menu must launch the notepad over the browser");
    }
    notepad_insert_character('x');
    if (g_notepad_text_len != 1 || g_notepad_text[0] != 'x') {
        return fail("notepad must accept keyboard text");
    }
    notepad_backspace();
    if (g_notepad_text_len != 0) {
        return fail("notepad must support backspace");
    }
    desktop_window_close(DESKTOP_WINDOW_NOTEPAD);
    if (desktop_window_top() != DESKTOP_WINDOW_BROWSER) {
        return fail("closing notepad must reveal the browser");
    }

    g_desktop_context_open = 0;
    desktop_right_click(DESKTOP_TASK_BUTTON_X + 8,
                        desktop_start_y() + 8);
    if (g_desktop_context_open) {
        return fail("taskbar right-click must not open the desktop menu");
    }

    puts("desktop behavior tests passed");
    return 0;
}
