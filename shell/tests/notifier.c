// SPDX-License-Identifier: AGPL-3.0-or-later
/* Notifications and an agent (level 12), for tests/31-notifications.script.
 * "notify ... TITLE|TEXT|ACTION|still.ppm" writes a picture first and sends it with it.
 * One program, started as the app and as its agent. The agent reads a command
 * file in the app's folder ($T48_APP_DATA/cmd) ten times a second, as a real
 * agent would watch a camera, and does what it says:
 *   notify ID LEVEL SOUND TITLE|TEXT|ACTION     send a notification
 *   cancel ID                                   take it back
 *   crash                                       die, to be started again
 * The app logs the action of each notification it is opened with, and can
 * send one itself while in front ($T48_APP_DATA/appcmd, the same words). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "t48.h"

static void draw(const char *what)
{
    t48_surface *s = t48_screen();
    const t48_theme *t = t48_theme_now();
    t48_ui_clear(s, t->bg);
    t48_ui_header(s, "Notifier", t48_has_touch(), 0);
    t48_text(s, 16, t48_ui_head_h() + 20, &t48_font_normal, t->text, what);
    t48_damage_all();
}

/* a picture to send with a notification, as a camera's still would be: 320 x 180, a gradient */
static void still(const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", getenv("T48_APP_DATA"), name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n320 180\n255\n");
    for (int y = 0; y < 180; y++)
        for (int x = 0; x < 320; x++) { fputc(x * 255 / 319, f); fputc(y * 255 / 179, f); fputc(128, f); }
    fclose(f);
}

static void command(const char *who, const char *file)
{
    char path[512], line[400];
    snprintf(path, sizeof path, "%s/%s", getenv("T48_APP_DATA"), file);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        unsigned id;
        int level, sound, at = 0;
        line[strcspn(line, "\n")] = 0;
        if (sscanf(line, "notify %u %d %d %n", &id, &level, &sound, &at) == 3 && at) {
            char *title = line + at, *text = strchr(title, '|'), *action = NULL, *pic = NULL;
            if (text) { *text++ = 0; action = strchr(text, '|'); if (action) *action++ = 0; }
            if (action) { pic = strchr(action, '|'); if (pic) *pic++ = 0; }
            if (pic && !strcmp(pic, "still.ppm")) still(pic);
            t48_note(id, level, sound, title, text ? text : "", action ? action : "", 0, pic);
            fprintf(stderr, "%s: sent %u level %d\n", who, id, level);
        } else if (sscanf(line, "cancel %u", &id) == 1) {
            t48_note_cancel(id);
            fprintf(stderr, "%s: cancelled %u\n", who, id);
        } else if (!strcmp(line, "crash")) {
            fclose(f);
            unlink(path);
            fprintf(stderr, "%s: crashing\n", who);
            abort();
        }
    }
    fclose(f);
    unlink(path);
}

int main(void)
{
    t48_event ev;
    if (getenv(T48_ENV_AGENT)) {
        if (t48_agent_init() < 0) return 1;
        fprintf(stderr, "notifier-agent: started, greeting %s, notify %s\n", t48_setting("greeting", "?"), t48_note_ok() ? "yes" : "no");
        t48_timer(0, 100, 1);
        while (t48_poll(&ev, -1) >= 0) {
            if (ev.type == T48_EV_QUIT) break;
            if (ev.type == T48_EV_TIMER) command("notifier-agent", "cmd");
        }
        fprintf(stderr, "notifier-agent: quitting\n");
        return 0;
    }
    if (t48_app_init() < 0) return 1;
    fprintf(stderr, "notifier: started, tls %s\n", t48_tls_ok() ? "yes" : "no");
    draw("Waiting");
    t48_timer(0, 100, 1);
    while (t48_poll(&ev, -1) >= 0) {
        if (ev.type == T48_EV_QUIT) break;
        if (ev.type == T48_EV_RESUME || ev.type == T48_EV_THEME) draw("Back");
        if (ev.type == T48_EV_TIMER) command("notifier", "appcmd");
        if (ev.type == T48_EV_OPENED) {
            fprintf(stderr, "notifier: opened %s\n", t48_opened_action()[0] ? t48_opened_action() : "-");
            draw(t48_opened_action());
        }
        if (ev.type == T48_EV_KEY && ev.state && ev.key == T48_KEY_BACK) break;
    }
    return 0;
}
