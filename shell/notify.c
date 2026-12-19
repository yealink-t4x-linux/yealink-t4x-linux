// SPDX-License-Identifier: AGPL-3.0-or-later
/* t48-shell: notifications (API level 12, docs/app-protocol.md#notifications).
 * An app, in front or by its agent (agents.c), says what happened and how
 * urgent it is; this decides how it is shown, from its level and what the
 * owner allows that app (Settings, App settings):
 *
 *   info    listed, quietly
 *   notice  and the idle screen's line, the message lamp and a soft sound
 *   alert   and it wakes the screen with a banner over the shell's screens, and sounds
 *   urgent  and it opens the app by itself while the phone is idle
 *
 * Calls always win: while the phone rings, is in a call or Do not disturb is
 * on, nothing sounds and nothing opens; it is listed and the lamp says so.
 * Another app in front is never interrupted unless the owner lets this app
 * do that. The list is the Notifications screen (the Message key, or the
 * idle screen's line); opening one opens its app with its action. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "shell.h"

#define BANNER_MS 10000
#define SOUND_GAP_MS 3000    /* an app's notifications make a sound at most this often */
#define URGENT_GAP_MS 10000  /* and open it by themselves at most this often */

static struct note notes[NOTE_MAX];   /* oldest first */
static int nnotes;
static struct { char app[64]; long long sound, urgent; } pace[MAX_APPS];
static struct { int on; char app[64]; uint32_t id; long long until; } banner;
static int list_sel, list_top;

static long long now_ms(void) { return t48_now_ms(); }

/* ---------- what the owner allows an app (the "notify" settings file) ---------- */

/* the highest level its notifications may have; -1: none at all */
int notify_cap(const char *app)
{
    const char *v = cfg_str("notify", app, "all");
    return !strcmp(v, "off") ? -1 : !strcmp(v, "quiet") ? T48_NOTE_NOTICE : !strcmp(v, "alerts") ? T48_NOTE_ALERT : T48_NOTE_URGENT;
}

/* may its urgent ones open it over another app in front */
int notify_interrupts(const char *app)
{
    char key[80];
    snprintf(key, sizeof key, "%s.interrupt", app);
    return !strcmp(cfg_str("notify", key, "off"), "on");
}

static long long *paced(const char *app, int urgent)
{
    int free_at = -1;
    for (int i = 0; i < MAX_APPS; i++) {
        if (!strcmp(pace[i].app, app)) return urgent ? &pace[i].urgent : &pace[i].sound;
        if (!pace[i].app[0] && free_at < 0) free_at = i;
    }
    if (free_at < 0) free_at = 0;
    snprintf(pace[free_at].app, sizeof pace[free_at].app, "%s", app);
    pace[free_at].sound = pace[free_at].urgent = 0;
    return urgent ? &pace[free_at].urgent : &pace[free_at].sound;
}

/* ---------- the list ---------- */

int notify_count(void) { return nnotes; }

int notify_unseen(void)
{
    int n = 0;
    for (int i = 0; i < nnotes; i++) n += notes[i].level >= T48_NOTE_NOTICE;
    return n;
}

/* i-th newest */
const struct note *notify_get(int i) { return i >= 0 && i < nnotes ? &notes[nnotes - 1 - i] : NULL; }

static int find(const char *app, uint32_t id)
{
    for (int i = 0; i < nnotes; i++)
        if (notes[i].id == id && !strcmp(notes[i].app, app)) return i;
    return -1;
}

static void drop(int at)
{
    free(notes[at].pic);
    if (banner.on && notes[at].id == banner.id && !strcmp(notes[at].app, banner.app)) banner.on = 0;
    memmove(&notes[at], &notes[at + 1], (size_t)(nnotes - at - 1) * sizeof notes[0]);
    nnotes--;
}

static void changed(void)
{
    if (list_sel >= nnotes) list_sel = nnotes ? nnotes - 1 : 0;
    phone_lamps();
    shell_notes_changed();
}

/* the sound for a notification: the app's hint, or its level's own */
static int sound_of(int level, int hint)
{
    switch (hint) {
    case T48_NOTE_SOUND_NONE: return 0;
    case T48_NOTE_SOUND_DOORBELL: return T48AC_SOUND_DOORBELL;
    case T48_NOTE_SOUND_CHIME: return T48AC_SOUND_CHIME;
    case T48_NOTE_SOUND_ALERT: return T48AC_SOUND_ALERT;
    case T48_NOTE_SOUND_TICK: return T48AC_SOUND_TICK;
    default: return level >= T48_NOTE_ALERT ? T48AC_SOUND_ALERT : level == T48_NOTE_NOTICE ? T48AC_SOUND_TICK : 0;
    }
}

static void clean(char *s)
{
    for (; *s; s++) if ((unsigned char)*s < 32 || *s == 127) *s = ' ';
}

/* the next number in a PPM header */
static int ppm_int(FILE *f)
{
    int c, v = 0, any = 0;
    for (;;) {
        c = fgetc(f);
        if (c == '#') { while ((c = fgetc(f)) != EOF && c != '\n') {} continue; }
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') { if (any) return v; continue; }
        if (c < '0' || c > '9' || v > 100000) return -1;
        v = v * 10 + (c - '0');
        any = 1;
    }
}

/* A notification's picture: a binary PPM in the app's own folder, by name. The shell runs as
 * root and the folder is the app's: no links followed, a plain file of the app's own, and
 * not too big. Fitted to NOTE_PIC_W x NOTE_PIC_H, each pixel the average of those under it. */
static uint32_t *load_picture(const char *app, const char *name, int *pw, int *ph)
{
    char path[400];
    struct stat st;
    if (!manifest_file_name_ok(name)) { logmsg("notify: %s: picture %s: not a plain name", app, name); return NULL; }
    snprintf(path, sizeof path, "%s/%s/%s", opt.data, app, name);
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) { logmsg("notify: %s: picture %s: %s", app, name, strerror(errno)); return NULL; }
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > 4096L * 4096 * 3 + 64 ||
        (geteuid() == 0 && st.st_uid != manifest_uid(app))) {
        logmsg("notify: %s: picture %s: not the app's own plain file", app, name);
        close(fd);
        return NULL;
    }
    FILE *f = fdopen(fd, "rb");
    if (!f) { close(fd); return NULL; }
    int ok = fgetc(f) == 'P' && fgetc(f) == '6';
    int w = ok ? ppm_int(f) : -1, h = ok ? ppm_int(f) : -1, max = ok ? ppm_int(f) : -1;
    if (w < 1 || h < 1 || w > 4096 || h > 4096 || max != 255) { fclose(f); logmsg("notify: %s: picture %s: not a PPM", app, name); return NULL; }
    /* the size it is shown at: the whole picture in the box */
    int ow = NOTE_PIC_W, oh = h * NOTE_PIC_W / w;
    if (oh > NOTE_PIC_H) { oh = NOTE_PIC_H; ow = w * NOTE_PIC_H / h; }
    if (ow < 1) ow = 1;
    if (oh < 1) oh = 1;
    if (ow > w || oh > h) { ow = w < ow ? w : ow; oh = h < oh ? h : oh; }   /* never made bigger */
    uint32_t *out = calloc((size_t)ow * oh, 4);
    unsigned long long *acc = calloc((size_t)ow * 3, sizeof *acc);
    unsigned *cnt = calloc((size_t)ow, sizeof *cnt);
    unsigned char *row = malloc((size_t)w * 3);
    int oy = 0;
    for (int y = 0; out && acc && cnt && row && y < h; y++) {
        if (fread(row, 3, (size_t)w, f) != (size_t)w) { free(out); out = NULL; break; }
        for (int x = 0; x < w; x++) {
            int ox = x * ow / w;
            acc[ox * 3] += row[x * 3];
            acc[ox * 3 + 1] += row[x * 3 + 1];
            acc[ox * 3 + 2] += row[x * 3 + 2];
            cnt[ox]++;
        }
        /* the last source row of this output row: write it out */
        if (y == h - 1 || (y + 1) * oh / h != oy) {
            for (int ox = 0; ox < ow; ox++) {
                unsigned c = cnt[ox] ? cnt[ox] : 1;
                out[oy * ow + ox] = T48_RGB(acc[ox * 3] / c, acc[ox * 3 + 1] / c, acc[ox * 3 + 2] / c);
            }
            memset(acc, 0, (size_t)ow * 3 * sizeof *acc);
            memset(cnt, 0, (size_t)ow * sizeof *cnt);
            if (++oy >= oh) break;
        }
    }
    free(acc);
    free(cnt);
    free(row);
    fclose(f);
    if (!out) { logmsg("notify: %s: picture %s: cut short", app, name); return NULL; }
    *pw = ow;
    *ph = oh;
    return out;
}

/* only the newest NOTE_PICS keep their pictures */
static void trim_pictures(void)
{
    int kept = 0;
    for (int i = nnotes - 1; i >= 0; i--)
        if (notes[i].pic && ++kept > NOTE_PICS) { free(notes[i].pic); notes[i].pic = NULL; }
}

void notify_post(const char *app, const struct t48_msg_notify *m)
{
    const struct manifest *mf = manifest_find(app);
    int cap = notify_cap(app), level = m->level > T48_NOTE_URGENT ? T48_NOTE_URGENT : m->level;
    if (cap < 0) {
        logmsg("notify: %s: not allowed, dropped", app);
        return;
    }
    if (level > cap) level = cap;
    int at = find(app, m->id), mine = 0;
    for (int i = 0; i < nnotes; i++) mine += !strcmp(notes[i].app, app);
    if (at < 0) {
        /* full: the app's own oldest goes first, else the oldest of all */
        if (mine >= NOTE_PER_APP || nnotes >= NOTE_MAX) {
            int old = 0;
            if (mine >= NOTE_PER_APP)
                while (strcmp(notes[old].app, app)) old++;
            drop(old);
        }
        at = nnotes++;
    } else {
        /* an update goes to the top, as the newest; its picture is the new one's, or none */
        free(notes[at].pic);
        notes[at].pic = NULL;
        struct note keep = notes[at];
        memmove(&notes[at], &notes[at + 1], (size_t)(nnotes - at - 1) * sizeof notes[0]);
        notes[nnotes - 1] = keep;
        at = nnotes - 1;
    }
    struct note *n = &notes[at];
    memset(n, 0, sizeof *n);
    snprintf(n->app, sizeof n->app, "%s", app);
    snprintf(n->app_name, sizeof n->app_name, "%s", mf ? mf->name : app);
    n->id = m->id;
    n->level = level;
    n->sound = m->sound;
    memcpy(n->title, m->title, T48_NOTE_TITLE);
    memcpy(n->text, m->text, T48_NOTE_TEXT);
    memcpy(n->action, m->action, T48_NOTE_ACTION);
    clean(n->title);
    clean(n->text);
    if (!n->title[0]) snprintf(n->title, sizeof n->title, "%s", mf ? mf->name : app);
    n->at = now_ms();
    n->when = time(NULL);
    n->until = m->ttl_s ? n->at + (long long)m->ttl_s * 1000 : 0;
    char picture[T48_NOTE_PICTURE + 1];
    memcpy(picture, m->picture, T48_NOTE_PICTURE);
    picture[T48_NOTE_PICTURE] = 0;
    if (picture[0]) n->pic = load_picture(app, picture, &n->pw, &n->ph);
    trim_pictures();
    logmsg("notify: %s %u level %d%s: %s", app, (unsigned)n->id, level, level < m->level ? " (capped)" : "", n->title);

    /* how it is shown */
    const char *scr = shell_screen_name();
    int quiet = phone_busy() || phone_dnd() || !strcmp(scr, "call") || !strcmp(scr, "keys");
    int in_app = !strcmp(scr, "app"), same = in_app && !strcmp(app_id(), app);
    int idle = !strcmp(scr, "idle") || !strcmp(scr, "launcher") || !strcmp(scr, "message") || !strcmp(scr, "history") ||
               !strcmp(scr, "notifications");
    long long now = n->at, *snd = paced(app, 0), *urg = paced(app, 1);
    if (quiet) {
        logmsg("notify: quiet (%s)", phone_dnd() ? "do not disturb" : "a call");
        changed();
        return;
    }
    int sound = sound_of(level, n->sound);
    if (sound && now - *snd >= SOUND_GAP_MS) {
        *snd = now;
        audioc_sound(sound);
    }
    if (level >= T48_NOTE_ALERT) backlight_wake("a notification");
    if (level == T48_NOTE_URGENT && now - *urg >= URGENT_GAP_MS &&
        (idle || same || (in_app && notify_interrupts(app)))) {
        *urg = now;
        char action[T48_NOTE_ACTION + 1];
        snprintf(action, sizeof action, "%s", n->action);
        drop(at);   /* opened: seen */
        changed();
        logmsg("notify: opening %s", app);
        shell_open_app_action(app, action);
        return;
    }
    if (level >= T48_NOTE_ALERT && !in_app) {
        banner.on = 1;
        snprintf(banner.app, sizeof banner.app, "%s", app);
        banner.id = n->id;
        banner.until = now + BANNER_MS;
    }
    changed();
}

void notify_cancel(const char *app, uint32_t id)
{
    int at = find(app, id);
    if (at < 0) return;
    logmsg("notify: %s %u cancelled", app, (unsigned)id);
    drop(at);
    changed();
}

/* an app removed: its notifications go */
void notify_forget_app(const char *app)
{
    int n = nnotes;
    for (int i = nnotes - 1; i >= 0; i--)
        if (!strcmp(notes[i].app, app)) drop(i);
    if (n != nnotes) changed();
}

static void open_at(int at)
{
    char app[64], action[T48_NOTE_ACTION + 1];
    snprintf(app, sizeof app, "%s", notes[at].app);
    snprintf(action, sizeof action, "%s", notes[at].action);
    drop(at);
    changed();
    logmsg("notify: opened %s", app);
    shell_open_app_action(app, action);
}

void notify_open(int i) { if (i >= 0 && i < nnotes) open_at(nnotes - 1 - i); }
void notify_remove(int i) { if (i >= 0 && i < nnotes) { drop(nnotes - 1 - i); changed(); } }
void notify_clear(void)
{
    for (int i = 0; i < nnotes; i++) free(notes[i].pic);
    nnotes = 0;
    banner.on = 0;
    changed();
}

int notify_timeout(long long now)
{
    long long t = -1;
    if (banner.on) t = banner.until;
    for (int i = 0; i < nnotes; i++)
        if (notes[i].until && (t < 0 || notes[i].until < t)) t = notes[i].until;
    return t < 0 ? -1 : t > now ? (int)(t - now) : 0;
}

void notify_tick(long long now)
{
    int ch = 0;
    if (banner.on && now >= banner.until) { banner.on = 0; ch = 1; }
    for (int i = nnotes - 1; i >= 0; i--)
        if (notes[i].until && now >= notes[i].until) { drop(i); ch = 1; }
    if (ch) changed();
}

/* ---------- the banner, over the shell's own screens ---------- */

static int banner_at(void)
{
    return banner.on ? find(banner.app, banner.id) : -1;
}

#define BAN_X (SMALL ? 8 : 40)
#define BAN_Y (HEAD_H + (SMALL ? 4 : 10))
#define BAN_W (SW - 2 * BAN_X)
#define BAN_TEXT_H (SMALL ? 66 : 96)
#define BAN_H ban_h()

/* a picture at 1/den of its size, each pixel the nearest */
static void draw_pic(const struct note *n, int x, int y, int den)
{
    for (int j = 0; j < n->ph / den; j++)
        for (int i = 0; i < n->pw / den; i++) {
            int px = x + i, py = y + j;
            if (px >= 0 && py >= 0 && px < ui.w && py < ui.h) ui.px[py * ui.stride + px] = n->pic[j * den * n->pw + i * den];
        }
}

static const struct note *banner_note(void) { int at = banner_at(); return at >= 0 ? &notes[at] : NULL; }

/* the banner's height: room for its picture, if it has one */
static int ban_h(void)
{
    const struct note *b = banner_note();
    int h = !b || !b->pic ? 0 : SMALL ? b->ph / 2 + 12 : b->ph + 20;
    return h > BAN_TEXT_H ? h : BAN_TEXT_H;
}

void notify_draw_banner(void)
{
    const struct note *n = banner_note();
    struct row_ink ink;
    if (!n) return;
    ui_popup(BAN_X, BAN_Y, BAN_W, BAN_H, n->level == T48_NOTE_URGENT ? B_STOP : B_LIT);
    ui_dialog_ink(&ink);
    const t48_font *tf = SMALL ? &t48_font_bold : &t48_font_head;
    int pad = SMALL ? 6 : 10, tx = BAN_X + (SMALL ? 10 : 18), hint_w = t48_text_width(&t48_font_small, "OK: open") + 8;
    if (n->pic) {
        /* the still on the left, the words beside it */
        int den = SMALL ? 2 : 1;
        draw_pic(n, BAN_X + pad, BAN_Y + (BAN_H - n->ph / den) / 2, den);
        tx = BAN_X + pad + n->pw / den + (SMALL ? 8 : 16);
    }
    int tw = BAN_X + BAN_W - (SMALL ? 10 : 18) - tx;
    t48_text_fit(&ui, tx, BAN_Y + (SMALL ? 6 : 12), tw - hint_w, tf, ink.text, n->title);
    t48_text_right(&ui, BAN_X + BAN_W - (SMALL ? 10 : 18), BAN_Y + (SMALL ? 8 : 16), &t48_font_small, ink.dim, "OK: open");
    char line[200];
    snprintf(line, sizeof line, "%s%s%s", n->app_name, n->text[0] ? ": " : "", n->text);
    t48_text_fit(&ui, tx, BAN_Y + BAN_H - (SMALL ? 26 : 38), tw, SMALL ? &t48_font_small : &t48_font_normal, ink.dim, line);
}

/* While the banner shows over a shell screen: OK opens it, X puts it away. 1: the key was its. */
int notify_banner_key(int code, int down)
{
    int at = banner_at();
    if (at < 0 || (code != T48_KEY_OK && code != T48_KEY_BACK)) return 0;
    if (down) {
        if (code == T48_KEY_OK) open_at(at);
        else { banner.on = 0; shell_notes_changed(); }
    }
    return 1;
}

int notify_banner_touch(int x, int y)
{
    int at = banner_at();
    if (at < 0 || !ui_inside(x, y, BAN_X, BAN_Y, BAN_W, BAN_H)) return 0;
    open_at(at);
    return 1;
}

int notify_banner_showing(void) { return banner_at() >= 0; }

/* ---------- the Notifications screen ---------- */

#define LIST_Y (HEAD_H + (SMALL ? 3 : 8))
#define ROW_H (SMALL ? SROW_STEP : 64)
#define ROWS_SHOWN (SMALL ? SROWS : (IDLE_BTN_Y_ - LIST_Y - 8) / ROW_H)
#define IDLE_BTN_Y_ 400
#define NBTN_W 182
#define NBTN_H 56
#define NBTN_X(i) (24 + (i) * (NBTN_W + 8))

void notify_list_open(void) { list_sel = list_top = 0; }

static void when_text(time_t t, char *out, size_t n)
{
    struct tm tm, today;
    time_t now = time(NULL);
    localtime_r(&t, &tm);
    localtime_r(&now, &today);
    if (tm.tm_yday == today.tm_yday && tm.tm_year == today.tm_year) strftime(out, n, "%H:%M", &tm);
    else strftime(out, n, "%e %b %H:%M", &tm);
}

void notify_draw_list(void)
{
    char head[40];
    ui_clear(C_BG);
    ui_header("Notifications", 1, 0);
    if (nnotes) {
        snprintf(head, sizeof head, "%d", nnotes);
        t48_text_right(&ui, HEAD_NOTE_X, (HEAD_H - t48_font_bold.height) / 2, &t48_font_bold, T->on_head_dim, head);
    }
    if (!nnotes) {
        t48_text_centre(&ui, SW / 2, SMALL ? SH / 2 - 20 : 200, &t48_font_head, C_DIM, "No notifications");
    }
    if (list_sel < list_top) list_top = list_sel;
    if (list_sel >= list_top + ROWS_SHOWN) list_top = list_sel - ROWS_SHOWN + 1;
    int x = SMALL ? 6 : 20, w = SW - 2 * x;
    for (int r = 0; r < ROWS_SHOWN && list_top + r < nnotes; r++) {
        const struct note *n = notify_get(list_top + r);
        struct row_ink ink;
        int y = LIST_Y + r * ROW_H, h = SMALL ? SROW_H : ROW_H - 6;
        char when[32], right[120];
        ui_row(x, y, w, h, list_top + r == list_sel, &ink);
        when_text(n->when, when, sizeof when);
        snprintf(right, sizeof right, "%s  %s", n->app_name, when);
        int rw = t48_text_width(&t48_font_small, right);
        if (n->level >= T48_NOTE_ALERT) ui_lamp(x + 10, y + h / 2 - 6, n->level == T48_NOTE_URGENT ? C_BAD : C_ACCENT);
        int tx = x + (SMALL ? 28 : 32);
        if (SMALL) {
            char line[200];
            snprintf(line, sizeof line, "%s%s%s", n->title, n->text[0] ? ": " : "", n->text);
            t48_text_fit(&ui, tx, y + (h - t48_font_small.height) / 2, w - (tx - x) - 70, &t48_font_small, ink.text, line);
            t48_text_right(&ui, x + w - 8, y + (h - t48_font_small.height) / 2, &t48_font_small, ink.dim, when);
        } else {
            if (n->pic) {
                /* a small still at the row's left, a quarter of the banner's (60 x 34 at most) */
                draw_pic(n, tx, y + (h - n->ph / 4) / 2, 4);
                tx += n->pw / 4 + 12;
            }
            t48_text_fit(&ui, tx, y + 6, w - (tx - x) - rw - 24, &t48_font_bold, ink.text, n->title);
            t48_text_right(&ui, x + w - 12, y + 9, &t48_font_small, ink.dim, right);
            if (n->text[0]) t48_text_fit(&ui, tx, y + h - t48_font_small.height - 6, w - (tx - x) - 12, &t48_font_small, ink.dim, n->text);
        }
    }
    if (SMALL) {
        ui_bar(nnotes ? "Open" : "", B_FIRST, nnotes ? "Clear" : "", B_PLAIN, phone_messages() ? "Voicemail" : "", B_PLAIN, "Back", B_PLAIN);
        return;
    }
    if (nnotes) {
        ui_btn(NBTN_X(0), IDLE_BTN_Y_, NBTN_W, NBTN_H, "Open", B_FIRST);
        ui_btn(NBTN_X(1), IDLE_BTN_Y_, NBTN_W, NBTN_H, "Clear", B_PLAIN);
        ui_btn(NBTN_X(2), IDLE_BTN_Y_, NBTN_W, NBTN_H, "Clear all", B_PLAIN);
    }
    if (phone_messages()) ui_btn(NBTN_X(3), IDLE_BTN_Y_, NBTN_W, NBTN_H, "Voicemail", B_PLAIN);
}

static void list_act(int what)
{
    switch (what) {
    case 0: if (nnotes) notify_open(list_sel); break;
    case 1: if (nnotes) notify_remove(list_sel); break;
    case 2: notify_clear(); break;
    case 3: if (phone_messages()) { shell_show_notes(0); phone_voicemail(); } break;
    }
}

/* OK opens the one chosen, Right clears it, X goes back */
void notify_list_key(int code)
{
    switch (code) {
    case T48_KEY_UP: if (list_sel > 0) list_sel--; break;
    case T48_KEY_DOWN: if (list_sel < nnotes - 1) list_sel++; break;
    case T48_KEY_OK: list_act(0); return;
    case T48_KEY_RIGHT: list_act(1); return;
    case T48_KEY_BACK: shell_show_notes(0); return;
    default: return;
    }
    shell_notes_changed();
}

void notify_list_soft(int b)
{
    if (b == 0) list_act(0);
    else if (b == 1) list_act(1);
    else if (b == 2) list_act(3);
    else shell_show_notes(0);
}

void notify_list_touch(int x, int y)
{
    if (y < HEAD_H && x < 130) { shell_show_notes(0); return; }
    if (!SMALL && y >= IDLE_BTN_Y_ && y < IDLE_BTN_Y_ + NBTN_H) {
        for (int i = 0; i < 4; i++)
            if (ui_inside(x, y, NBTN_X(i), IDLE_BTN_Y_, NBTN_W, NBTN_H)) { list_act(i); return; }
        return;
    }
    for (int r = 0; r < ROWS_SHOWN && list_top + r < nnotes; r++)
        if (y >= LIST_Y + r * ROW_H && y < LIST_Y + (r + 1) * ROW_H) {
            list_sel = list_top + r;
            notify_open(list_sel);
            return;
        }
}

/* the idle screen's line: the newest unseen one's title, and how many more */
int notify_idle_line(char *out, size_t n)
{
    int u = notify_unseen();
    for (int i = nnotes - 1; u && i >= 0; i--) {
        if (notes[i].level < T48_NOTE_NOTICE) continue;
        if (u > 1) snprintf(out, n, "%.40s +%d", notes[i].title, u - 1);
        else snprintf(out, n, "%.60s", notes[i].title);
        return 1;
    }
    return 0;
}

/* for the simulator's checks */
const char *notify_state(const char *key)
{
    static char b[128];
    if (strncmp(key, "notify.", 7)) return NULL;
    key += 7;
    if (!strcmp(key, "count")) snprintf(b, sizeof b, "%d", nnotes);
    else if (!strcmp(key, "unseen")) snprintf(b, sizeof b, "%d", notify_unseen());
    else if (!strcmp(key, "banner")) snprintf(b, sizeof b, "%s", banner_at() >= 0 ? notes[banner_at()].title : "-");
    else if (!strcmp(key, "top")) snprintf(b, sizeof b, "%s", nnotes ? notes[nnotes - 1].title : "-");
    else if (!strcmp(key, "level")) snprintf(b, sizeof b, "%d", nnotes ? notes[nnotes - 1].level : -1);
    else if (!strcmp(key, "sel")) snprintf(b, sizeof b, "%d", list_sel);
    else if (!strcmp(key, "picture")) {
        if (nnotes && notes[nnotes - 1].pic) snprintf(b, sizeof b, "%dx%d", notes[nnotes - 1].pw, notes[nnotes - 1].ph);
        else snprintf(b, sizeof b, "-");
    }
    else return NULL;
    for (char *p = b; *p; p++) if (*p == ' ') *p = '_';
    return b;
}
