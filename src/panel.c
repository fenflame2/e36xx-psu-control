/* X11 front panel for the E3632A, drawn with Xlib and Xft.
 *
 * Responsiveness: a key press or knob step updates the display at once and
 * queues the command for the link thread, which sends it before its next
 * readback query. Controls never wait for a readback cycle to finish.
 */
#define _DEFAULT_SOURCE
#include "panel.h"

#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/extensions/Xrender.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "psu.h"
#include "worker.h"

#define W 724
#define H 432

/* palette */
#define CASE 0xd4d3c8
#define CASE_DARK 0xbdbcb0
#define INK 0x212c30
#define GLASS 0x101e21
#define GLASS_EDGE 0x0a1416
#define PHOSPHOR 0x8aefd9
#define SUBTEXT 0xa3c3bd
#define KEY 0xecece5
#define KEY_LIT 0xc6e0d9
#define KEY_ON 0xa4d5b6
#define KEY_EDGE 0x8f9087
#define WARN 0x9b3a2a

enum {
    B_NONE, B_LOW, B_HIGH, B_OVP, B_OCP, B_LIMIT, B_RECALL, B_STORE, B_LOCAL, B_AXIS,
    B_LEFT, B_RIGHT, B_OUTPUT, B_SET, B_CSV, B_LOAD, B_OK, B_CANCEL,
    B_MENU0, B_MENU1, B_MENU2, B_RAIL0, B_RAIL1, B_RAIL2, B_TRACK
};

enum { P_NONE, P_ENTRY, P_MENU };
enum { T_SETVAL, T_OVP, T_OCP, T_SAVE, T_RECALL, T_LOAD, T_CSV, T_OVP_MENU, T_OCP_MENU };

typedef struct {
    int x, y, w, h, id, enabled;
} hit;

static Display *dpy;
static int scr;
static Window win;
static Pixmap buf;
static GC gc;
static Visual *vis;
static Colormap cmap;
static XftDraw *xd;
static XftFont *f_title, *f_desc, *f_key, *f_ann, *f_unit, *f_mono, *f_post, *f_badge;
static Atom wm_delete;

static worker wk;
static const char *port_name;
static const psu_model *M;

static struct {
    psu_state s;            /* latest from the link thread, with pending commands applied */
    int ready, lost;
    char lost_msg[PSU_ERR];
    int limits;           /* Display Limit: show setpoints instead of measurements */
    int axis_i;           /* knob adjusts current */
    int digit;            /* 0..3 -> 1, 0.1, 0.01, 0.001 */
    char notice[PSU_ERR];
    int notice_warn;
    /* pending (sent, not yet acknowledged) values */
    unsigned seq_v, seq_i, seq_on, seq_range, seq_ovp, seq_ocp, seq_ovp_on, seq_ocp_on,
        seq_rail, seq_track;
    double want_v, want_i, want_ovp, want_ocp;
    int want_on, want_range, want_ovp_on, want_ocp_on, want_rail, want_track;
    unsigned acked, cycles, logged_cycles, warnings;
    double command_ms, cycle_ms;
    /* prompt */
    int pmode, ptarget;
    char ptext[256], plabel[160];
    char menu[3][48];
    double plo, phi;
    /* mouse */
    int down_id, drag_y, dragging;
    FILE *log;
    char log_path[256];
} ui;

static hit hits[40];
static int nhits;
static const double STEPS[4] = {1, .1, .01, .001};

/* ---------- colour and drawing helpers ---------- */

static unsigned long px(unsigned rgb)
{
    static unsigned keys[64];
    static unsigned long vals[64];
    static int n;
    int k;
    XColor c;
    for (k = 0; k < n; k++)
        if (keys[k] == rgb)
            return vals[k];
    c.red = (unsigned short)(((rgb >> 16) & 255) * 257);
    c.green = (unsigned short)(((rgb >> 8) & 255) * 257);
    c.blue = (unsigned short)((rgb & 255) * 257);
    c.flags = DoRed | DoGreen | DoBlue;
    if (!XAllocColor(dpy, cmap, &c))
        c.pixel = BlackPixel(dpy, scr);
    if (n < 64) {
        keys[n] = rgb;
        vals[n++] = c.pixel;
    }
    return c.pixel;
}

static XftColor *xc(unsigned rgb)
{
    static unsigned keys[32];
    static XftColor vals[32];
    static int n;
    int k;
    XRenderColor rc;
    for (k = 0; k < n; k++)
        if (keys[k] == rgb)
            return &vals[k];
    if (n == 32)
        n = 31;
    rc.red = (unsigned short)(((rgb >> 16) & 255) * 257);
    rc.green = (unsigned short)(((rgb >> 8) & 255) * 257);
    rc.blue = (unsigned short)((rgb & 255) * 257);
    rc.alpha = 0xffff;
    XftColorAllocValue(dpy, vis, cmap, &rc, &vals[n]);
    keys[n] = rgb;
    return &vals[n++];
}

static XftFont *font(const char *name, const char *fallback)
{
    XftFont *f = XftFontOpenName(dpy, scr, name);
    if (!f)
        f = XftFontOpenName(dpy, scr, fallback);
    if (!f) {
        fprintf(stderr, "No usable font (%s)\n", name);
        exit(1);
    }
    return f;
}

static int text_width(XftFont *f, const char *s)
{
    XGlyphInfo g;
    XftTextExtentsUtf8(dpy, f, (const FcChar8 *)s, (int)strlen(s), &g);
    return g.xOff;
}

static void text(XftFont *f, unsigned rgb, int x, int y, const char *s)
{
    XftDrawStringUtf8(xd, xc(rgb), f, x, y, (const FcChar8 *)s, (int)strlen(s));
}

static void text_center(XftFont *f, unsigned rgb, int cx, int y, const char *s)
{
    text(f, rgb, cx - text_width(f, s) / 2, y, s);
}

static void rect(unsigned rgb, int x, int y, int w, int h)
{
    XSetForeground(dpy, gc, px(rgb));
    XFillRectangle(dpy, buf, gc, x, y, (unsigned)w, (unsigned)h);
}

static void line(unsigned rgb, int width, int x1, int y1, int x2, int y2)
{
    XSetForeground(dpy, gc, px(rgb));
    XSetLineAttributes(dpy, gc, (unsigned)width, LineSolid, CapRound, JoinRound);
    XDrawLine(dpy, buf, gc, x1, y1, x2, y2);
    XSetLineAttributes(dpy, gc, 1, LineSolid, CapButt, JoinMiter);
}

static void disc(unsigned rgb, int cx, int cy, int r)
{
    XSetForeground(dpy, gc, px(rgb));
    XFillArc(dpy, buf, gc, cx - r, cy - r, (unsigned)(2 * r), (unsigned)(2 * r), 0, 360 * 64);
}

static void add_hit(int id, int x, int y, int w, int h, int enabled)
{
    if (nhits < (int)(sizeof hits / sizeof hits[0])) {
        hits[nhits].id = id;
        hits[nhits].x = x;
        hits[nhits].y = y;
        hits[nhits].w = w;
        hits[nhits].h = h;
        hits[nhits++].enabled = enabled;
    }
}

/* A bevelled key. lit: soft highlight for an active state; fill overrides colour. */
static void key(int id, int x, int y, int w, int h, const char *label, int enabled, unsigned fill)
{
    int pressed = ui.down_id == id && enabled;
    unsigned face = fill ? fill : KEY;
    if (pressed)
        face = 0xd2d6cf;
    rect(KEY_EDGE, x, y, w, h);
    rect(face, x + 1, y + 1, w - 2, h - 2);
    line(pressed ? 0xb3b3a9 : 0xffffff, 1, x + 1, y + 1, x + w - 2, y + 1);
    line(pressed ? 0xb3b3a9 : 0xffffff, 1, x + 1, y + 1, x + 1, y + h - 2);
    line(pressed ? 0xffffff : 0xb6b6ab, 1, x + 1, y + h - 2, x + w - 2, y + h - 2);
    line(pressed ? 0xffffff : 0xb6b6ab, 1, x + w - 2, y + 2, x + w - 2, y + h - 2);
    text_center(f_key, enabled ? INK : 0x9a9c96, x + w / 2 + pressed, y + h / 2 + 5 + pressed, label);
    add_hit(id, x, y, w, h, enabled);
}

/* ---------- seven-segment display ----------
 * Segments are filled with XRender's antialiased polygons, so edges stay
 * smooth at any slant. Only lit segments are drawn. */

static Picture dst_pic;

static void poly(unsigned rgb, XPointDouble *p, int n)
{
    XRenderColor c;
    Picture src;
    c.red = (unsigned short)(((rgb >> 16) & 255) * 257);
    c.green = (unsigned short)(((rgb >> 8) & 255) * 257);
    c.blue = (unsigned short)((rgb & 255) * 257);
    c.alpha = 0xffff;
    src = XRenderCreateSolidFill(dpy, &c);
    XRenderCompositeDoublePoly(dpy, PictOpOver, src, dst_pic,
                               XRenderFindStandardFormat(dpy, PictStandardA8),
                               0, 0, 0, 0, p, n, 0);
    XRenderFreePicture(dpy, src);
}

#define SLANT 0.07

/* One segment from (x1,y1) to (x2,y2), thickness t, with pointed ends. */
static void segment(unsigned rgb, double x1, double y1, double x2, double y2, double t, double base)
{
    XPointDouble p[6];
    double h = t / 2;
    int k;
    if (y1 == y2) {
        double q[6][2] = {{x1, y1}, {x1 + h, y1 - h}, {x2 - h, y1 - h},
                          {x2, y1}, {x2 - h, y1 + h}, {x1 + h, y1 + h}};
        for (k = 0; k < 6; k++) { p[k].x = q[k][0]; p[k].y = q[k][1]; }
    } else {
        double q[6][2] = {{x1, y1}, {x1 + h, y1 + h}, {x1 + h, y2 - h},
                          {x1, y2}, {x1 - h, y2 - h}, {x1 - h, y1 + h}};
        for (k = 0; k < 6; k++) { p[k].x = q[k][0]; p[k].y = q[k][1]; }
    }
    for (k = 0; k < 6; k++)
        p[k].x += (base - p[k].y) * SLANT;
    poly(rgb, p, 6);
}

/* Draws "value" right-aligned in width characters ("%*.3f"); value NULL draws dashes.
   Returns the x position after the last digit. */
static int digits(int x, int y, const double *value, int width)
{
    static const char *pattern[10] = {"abcdef", "bc", "abged", "abgcd", "fgbc",
                                      "afgcd", "afgedc", "abc", "abcdefg", "abcdfg"};
    const double dw = 24, dh = 48, t = 6.4, gap = 1.1;
    const int adv = 34;
    char s[16];
    int k;
    if (value)
        snprintf(s, sizeof s, "%*.3f", width, *value);
    else
        snprintf(s, sizeof s, "%*s", width, "--.---");
    for (k = 0; s[k]; k++) {
        const char *on;
        double L = x, R = x + dw, T = y, M = y + dh / 2, B = y + dh, e = gap;
        if (s[k] == '.') {
            XPointDouble d[4] = {{x - 4, B - 2.5}, {x + 1.5, B - 2.5}, {x + 1.5, B + 3}, {x - 4, B + 3}};
            int j;
            for (j = 0; j < 4; j++)
                d[j].x += (B - d[j].y) * SLANT;
            poly(PHOSPHOR, d, 4);
            x += 12;
            continue;
        }
        if (s[k] == ' ') {           /* leading blank: nothing drawn */
            x += adv;
            continue;
        }
        on = s[k] == '-' ? "g" : pattern[s[k] - '0'];
#define SEG(c, x1, y1, x2, y2) if (strchr(on, c)) segment(PHOSPHOR, x1, y1, x2, y2, t, B)
        SEG('a', L + e, T, R - e, T);
        SEG('b', R, T + e, R, M - e);
        SEG('c', R, M + e, R, B - e);
        SEG('d', L + e, B, R - e, B);
        SEG('e', L, M + e, L, B - e);
        SEG('f', L, T + e, L, M - e);
        SEG('g', L + e, M, R - e, M);
#undef SEG
        x += adv;
    }
    return x;
}

/* ---------- state ---------- */

static int connected(void)
{
    return ui.ready && !ui.lost;
}

static void notice(int warn, const char *fmt, const char *arg)
{
    snprintf(ui.notice, sizeof ui.notice, fmt, arg);
    ui.notice_warn = warn;
}

static void log_row(void)
{
    char stamp[64], zone[8];
    struct timeval tv;
    struct tm tm;
    const psu_state *s = &ui.s;
    if (!ui.log)
        return;
    gettimeofday(&tv, NULL);
    localtime_r(&tv.tv_sec, &tm);
    strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%S", &tm);
    strftime(zone, sizeof zone, "%z", &tm);
#define TF(x) ((x) ? "True" : "False")
    int rc;
    if (M->triple)
        rc = fprintf(ui.log, "%s.%06ld%.3s:%s,%s,%s,%.4f,%.4f,%.4f,%.4f,%s,%s\n", stamp,
                     (long)tv.tv_usec, zone, zone + 3, RAIL_NAME[s->rail], TF(s->on), s->v, s->i,
                     s->mv, s->mi, s->mode, TF(s->track));
    else if (M->has_ocp)
        rc = fprintf(ui.log, "%s.%06ld%.3s:%s,%s,%s,%.4f,%.4f,%.4f,%.4f,%s,%s,%.4f,%s,%s\n",
                     stamp, (long)tv.tv_usec, zone, zone + 3, M->ranges[s->range].name,
                     TF(s->on), s->v, s->i, s->mv, s->mi, s->mode, TF(s->ovp_trip), s->ocp,
                     TF(s->ocp_on), TF(s->ocp_trip));
    else
        rc = fprintf(ui.log, "%s.%06ld%.3s:%s,%s,%s,%.4f,%.4f,%.4f,%.4f,%s,%s\n", stamp,
                     (long)tv.tv_usec, zone, zone + 3, M->ranges[s->range].name, TF(s->on),
                     s->v, s->i, s->mv, s->mi, s->mode, TF(s->ovp_trip));
    if (rc < 0 || fflush(ui.log)) {
        fclose(ui.log);
        ui.log = NULL;
        notice(1, "CSV log stopped: %s", strerror(errno));
    }
}

/* Copy the link thread's results, keeping values the operator has asked for
   until the supply has acknowledged them. */
static void sync_worker(void)
{
    unsigned warnings;
    char warning[PSU_ERR];
    pthread_mutex_lock(&wk.mu);
    ui.s = wk.state;
    ui.ready = wk.ready;
    if (wk.lost && !ui.lost) {
        ui.lost = 1;
        snprintf(ui.lost_msg, sizeof ui.lost_msg, "%s", wk.lost_msg);
    }
    ui.acked = wk.acked;
    ui.cycles = wk.cycles;
    ui.command_ms = wk.command_ms;
    ui.cycle_ms = wk.cycle_ms;
    warnings = wk.warning_count;
    snprintf(warning, sizeof warning, "%s", wk.warning);
    pthread_mutex_unlock(&wk.mu);
    if (warnings != ui.warnings) {
        ui.warnings = warnings;
        notice(1, "%s", warning);
    }
#define KEEP(seq, field, want) if (ui.seq > ui.acked) ui.s.field = ui.want
    KEEP(seq_v, v, want_v);
    KEEP(seq_i, i, want_i);
    KEEP(seq_on, on, want_on);
    KEEP(seq_range, range, want_range);
    KEEP(seq_ovp, ovp, want_ovp);
    KEEP(seq_ocp, ocp, want_ocp);
    KEEP(seq_ovp_on, ovp_on, want_ovp_on);
    KEEP(seq_ocp_on, ocp_on, want_ocp_on);
    KEEP(seq_rail, rail, want_rail);
    KEEP(seq_track, track, want_track);
    if (ui.cycles != ui.logged_cycles) {
        ui.logged_cycles = ui.cycles;
        log_row();
    }
}

static void send(psu_key k, double value)
{
    unsigned seq;
    if (!connected())
        return;
    seq = worker_send(&wk, k, value);
    if (!seq) {
        notice(1, "%s", "Command queue full; waiting for the supply.");
        return;
    }
    switch (k) {
    case K_VOLT: ui.seq_v = seq; ui.want_v = ui.s.v = value; break;
    case K_CURR: ui.seq_i = seq; ui.want_i = ui.s.i = value; break;
    case K_OUTPUT: ui.seq_on = seq; ui.want_on = ui.s.on = (int)value; break;
    case K_RANGE:
        ui.seq_range = seq;
        ui.want_range = ui.s.range = (int)value;
        break;
    case K_OVP: ui.seq_ovp = seq; ui.want_ovp = ui.s.ovp = value; break;
    case K_OCP: ui.seq_ocp = seq; ui.want_ocp = ui.s.ocp = value; break;
    case K_OVP_ON: ui.seq_ovp_on = seq; ui.want_ovp_on = ui.s.ovp_on = (int)value; break;
    case K_OCP_ON: ui.seq_ocp_on = seq; ui.want_ocp_on = ui.s.ocp_on = (int)value; break;
    case K_RAIL: ui.seq_rail = seq; ui.want_rail = ui.s.rail = (int)value; break;
    case K_TRACK: ui.seq_track = seq; ui.want_track = ui.s.track = (int)value; break;
    default: break;
    }
}

static double axis_min(void)
{
    double lo, hi;
    if (!M->triple)
        return 0;
    rail_bounds(ui.s.rail, ui.axis_i, &lo, &hi);
    return lo;
}

static double axis_max(void)
{
    double lo, hi;
    if (M->triple) {
        rail_bounds(ui.s.rail, ui.axis_i, &lo, &hi);
        return hi;
    }
    return ui.axis_i ? M->ranges[ui.s.range].imax : M->ranges[ui.s.range].vmax;
}

static void adjust(int delta)
{
    double value;
    if (!connected() || ui.pmode)
        return;
    ui.limits = 1;
    value = (ui.axis_i ? ui.s.i : ui.s.v) + delta * STEPS[ui.digit];
    value = fmax(axis_min(), fmin(axis_max(), value));
    value = round(value * 1000) / 1000;
    send(ui.axis_i ? K_CURR : K_VOLT, value);
}

/* ---------- prompts ---------- */

static void prompt(int target, const char *label, double lo, double hi, double initial)
{
    ui.pmode = P_ENTRY;
    ui.ptarget = target;
    ui.plo = lo;
    ui.phi = hi;
    snprintf(ui.plabel, sizeof ui.plabel, "%s", label);
    if (target == T_CSV) {
        char stamp[32];
        time_t now = time(NULL);
        const char *home = getenv("HOME");
        strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", localtime(&now));
        snprintf(ui.ptext, sizeof ui.ptext, "%s/e3632a-%s.csv", home ? home : ".", stamp);
    } else if (target == T_SAVE || target == T_RECALL) {
        ui.ptext[0] = 0;
    } else {
        snprintf(ui.ptext, sizeof ui.ptext, "%g", initial);
    }
}

static void menu(int target, const char *a, const char *b, const char *c)
{
    ui.pmode = P_MENU;
    ui.ptarget = target;
    snprintf(ui.menu[0], sizeof ui.menu[0], "%s", a);
    snprintf(ui.menu[1], sizeof ui.menu[1], "%s", b);
    snprintf(ui.menu[2], sizeof ui.menu[2], "%s", c);
}

static void close_prompt(void)
{
    ui.pmode = P_NONE;
}

static void submit(void)
{
    char *end;
    double value;
    if (ui.ptarget == T_CSV) {
        FILE *f = fopen(ui.ptext, "w");
        if (!f) {
            notice(1, "Cannot open the CSV file: %.200s", strerror(errno));
            return;
        }
        if (M->triple)
            fputs("time_local,rail,all_outputs,set_V,limit_A,measured_V,measured_A,mode,"
                  "tracking\n", f);
        else if (M->has_ocp)
            fputs("time_local,range,output,set_V,limit_A,measured_V,measured_A,mode,ovp_trip,"
                  "ocp_A,ocp_enabled,ocp_trip\n", f);
        else
            fputs("time_local,range,output,set_V,limit_A,measured_V,measured_A,mode,"
                  "ovp_trip\n", f);
        fflush(f);
        ui.log = f;
        snprintf(ui.log_path, sizeof ui.log_path, "%.250s", ui.ptext);
        notice(0, "Logging  |  %.200s", ui.log_path);
        close_prompt();
        return;
    }
    value = strtod(ui.ptext, &end);
    if (end == ui.ptext || *end || !isfinite(value) || value < ui.plo || value > ui.phi ||
        ((ui.ptarget == T_SAVE || ui.ptarget == T_RECALL) && value != floor(value))) {
        char msg[96];
        snprintf(msg, sizeof msg, "Enter a %s from %g to %g.",
                 ui.ptarget == T_SAVE || ui.ptarget == T_RECALL ? "memory number" : "value",
                 ui.plo, ui.phi);
        notice(1, "%s", msg);
        return;
    }
    switch (ui.ptarget) {
    case T_SETVAL: send(ui.axis_i ? K_CURR : K_VOLT, round(value * 1000) / 1000); ui.limits = 1; break;
    case T_OVP: send(K_OVP, round(value * 1000) / 1000); break;
    case T_OCP: send(K_OCP, round(value * 1000) / 1000); break;
    case T_SAVE: send(K_SAVE, value); notice(0, "%s", "Stored."); break;
    case T_RECALL: send(K_RECALL, value); notice(0, "%s", "Recalled."); break;
    case T_LOAD:
        send(K_LOAD, value);
        ui.notice[0] = 0;
        break;
    }
    close_prompt();
}

static void choose(int n)
{
    int ovp = ui.ptarget == T_OVP_MENU;
    close_prompt();
    if (n == 0) {
        if (ovp)
        {
            char label[80];
            snprintf(label, sizeof label, "Overvoltage trip level (V), %g to %g", M->ovp_min, M->ovp_max);
            prompt(T_OVP, label, M->ovp_min, M->ovp_max, ui.s.ovp);
        }
        else
        {
            char label[80];
            snprintf(label, sizeof label, "Overcurrent trip level (A), %g to %g", M->ocp_min, M->ocp_max);
            prompt(T_OCP, label, M->ocp_min, M->ocp_max, ui.s.ocp);
        }
    } else if (n == 1) {
        if (ovp)
            send(K_OVP_ON, !ui.s.ovp_on);
        else
            send(K_OCP_ON, !ui.s.ocp_on);
    } else {
        send(ovp ? K_OVP_CLEAR : K_OCP_CLEAR, 0);
        notice(0, "%s", ovp ? "Clear OVP sent. The output can re-energize the load."
                            : "Clear OCP sent. The output can re-energize the load.");
    }
}

/* ---------- drawing ---------- */

static void draw_knob(int cx, int cy)
{
    int k;
    double angle, value;
    for (k = 0; k < 36; k++) {      /* grip ticks */
        double a = k * M_PI / 18;
        line(0xa9aa9f, 2, cx + (int)(44 * sin(a)), cy - (int)(44 * cos(a)),
             cx + (int)(48 * sin(a)), cy - (int)(48 * cos(a)));
    }
    disc(0x92958d, cx, cy, 43);
    disc(0x2f3435, cx, cy, 40);
    for (k = 0; k < 8; k++) {       /* soft top light */
        unsigned g = 0x4a5051 + (unsigned)(k * 0x030303);
        disc(g, cx, cy - k / 2, 36 - k * 2);
    }
    value = connected() ? (ui.axis_i ? ui.s.i : ui.s.v) : 0;
    angle = value / STEPS[ui.digit] * M_PI / 12;
    line(0xebeee3, 4, cx + (int)(30 * sin(angle)), cy - (int)(30 * cos(angle)),
         cx + (int)(17 * sin(angle)), cy - (int)(17 * cos(angle)));
    add_hit(B_NONE - 1, cx - 48, cy - 48, 96, 96, 1);   /* knob area: id -1 */
}

static void draw_post(int cx, int cy, unsigned colour, const char *label)
{
    text_center(f_post, INK, cx, cy - 25, label);
    disc(0x92958b, cx, cy, 17);
    disc(colour, cx, cy, 15);
    disc(0xa6a39b, cx, cy, 7);
    disc(0x282b29, cx, cy, 5);
}

static void draw(void)
{
    char s[512];
    const psu_state *st = &ui.s;
    int ok = connected(), live = port_name != NULL, k, x;
    int en = ok && !ui.pmode;
    int vw = M->triple ? 7 : 6, ax = M->triple ? 318 : 294;   /* -25.000 needs a sign cell */

    nhits = 0;
    rect(CASE, 0, 0, W, H);
    line(0xe6e5dc, 1, 0, 0, W, 0);

    /* header */
    text(f_title, INK, 24, 46, M->name);
    text(f_desc, INK, 25, 70, M->description);
    snprintf(s, sizeof s, "%s", live ? "RS-232" : "DEMO");
    text(f_badge, INK, W - 24 - text_width(f_badge, s), 40, s);
    if (live)
        text(f_desc, 0x5c6668, W - 24 - text_width(f_desc, port_name), 62, port_name);

    /* display glass */
    rect(GLASS_EDGE, 20, 86, 532, 146);
    rect(0x8c8b80, 19, 85, 534, 1);
    rect(0xf0efe6, 19, 232, 534, 1);
    rect(GLASS, 24, 90, 524, 138);
    if (!ok) {
        text(f_ann, PHOSPHOR, 40, 116, ui.lost ? "DISCONNECTED" : (live ? "CONNECTING..." : "STARTING..."));
        text(f_unit, PHOSPHOR, 8 + digits(48, 128, NULL, vw), 172, "V");
        text(f_unit, PHOSPHOR, 8 + digits(ax, 128, NULL, 6), 172, "A");
        text(f_mono, SUBTEXT, 40, 214, ui.lost ? "Output state unknown" : "Reading the supply settings");
    } else {
        double v = ui.limits ? st->v : st->mv, i = ui.limits ? st->i : st->mi;
        const char *status = st->ovp_trip ? "OVP TRIPPED" : st->mode;
        if (M->triple)
            snprintf(s, sizeof s, "%s    |    %s    |    %s    |    TRACK %s",
                     ui.limits ? "LIMIT" : "METER", RAIL_LABEL[st->rail], st->mode,
                     st->track ? "ON" : "OFF");
        else if (M->has_ocp)
            snprintf(s, sizeof s, "%s    |    %s    |    %s    |    OVP %s    |    %s",
                     ui.limits ? "LIMIT" : "METER", M->ranges[st->range].name + 1, status,
                     st->ovp_on ? "ON" : "OFF",
                     st->ocp_trip ? "OCP TRIPPED" : (st->ocp_on ? "OCP ON" : "OCP OFF"));
        else
            snprintf(s, sizeof s, "%s    |    %s    |    %s    |    OVP %s",
                     ui.limits ? "LIMIT" : "METER", M->ranges[st->range].name + 1, status,
                     st->ovp_on ? "ON" : "OFF");
        text(f_ann, PHOSPHOR, 40, 116, s);
        text(f_unit, PHOSPHOR, 8 + digits(48, 128, &v, vw), 172, "V");
        text(f_unit, PHOSPHOR, 8 + digits(ax, 128, &i, 6), 172, "A");
        snprintf(s, sizeof s, "SET  %.3f V   %.3f A     |     STEP  %g %s", st->v, st->i,
                 STEPS[ui.digit], ui.axis_i ? "A" : "V");
        text(f_mono, SUBTEXT, 40, 214, s);
        if (ui.acked < wk.next_seq - 1)          /* command on its way */
            disc(PHOSPHOR, 532, 108, 4);
    }

    /* knob */
    draw_knob(636, 140);
    key(B_LEFT, 604, 196, 30, 26, "<", en, 0);
    key(B_RIGHT, 640, 196, 30, 26, ">", en, 0);

    /* key bank */
    {
        struct { int id; const char *label; unsigned fill; } keys[10];
        int nk = 0;
#define ADD(i, l, f) (keys[nk].id = (i), keys[nk].label = (l), keys[nk++].fill = (f))
        if (M->triple) {
            for (k = 0; k < NRAILS; k++)
                ADD(B_RAIL0 + k, RAIL_LABEL[k], ok && st->rail == k ? KEY_LIT : 0);
            ADD(B_TRACK, "Track +/-25 V", ok && st->track ? KEY_LIT : 0);
        } else {
            ADD(B_LOW, M->ranges[0].label, ok && st->range == 0 ? KEY_LIT : 0);
            ADD(B_HIGH, M->ranges[1].label, ok && st->range == 1 ? KEY_LIT : 0);
            ADD(B_OVP, "Over Voltage", ok && st->ovp_trip ? 0xf0c9bd : 0);
            if (M->has_ocp)
                ADD(B_OCP, "Over Current", ok && st->ocp_trip ? 0xf0c9bd : 0);
        }
        ADD(B_LIMIT, "Display Limit", ui.limits ? KEY_LIT : 0);
        ADD(B_RECALL, "Recall", 0);
        ADD(B_STORE, "Store", 0);
        ADD(B_LOCAL, "View / Local", 0);
        ADD(B_AXIS, ui.axis_i ? "Knob: Current" : "Knob: Voltage", 0);
#undef ADD
        {
            int cols = nk <= 8 ? 4 : 5, kw = (528 - (cols - 1) * 7) / cols;
            for (k = 0; k < nk; k++)
                key(keys[k].id, 20 + (k % cols) * (kw + 7), 246 + (k / cols) * 38, kw, 31,
                    keys[k].label, en, keys[k].fill);
        }
    }

    /* binding posts */
    if (M->triple) {
        draw_post(584, 284, 0xb84736, "6V +");
        draw_post(630, 284, 0x262b2a, "6V -");
        draw_post(676, 284, 0xb84736, "+25V");
        draw_post(584, 350, 0x262b2a, "COM");
        draw_post(630, 350, 0x39748d, "-25V");
        draw_post(676, 350, 0x51765e, "GND");
    } else {
        draw_post(594, 300, 0x262b2a, "-");
        draw_post(636, 300, 0x51765e, "GND");
        draw_post(678, 300, 0xb84736, "+");
    }

    /* bottom strip or prompt */
    if (ui.pmode == P_ENTRY) {
        int cursor;
        rect(0xc3c2b6, 20, 332, 532, 40);
        rect(0x9d9c90, 112, 337, 280, 30);
        rect(0xfbfbf6, 113, 338, 278, 28);
        text(f_key, INK, 30, 357, ui.ptarget == T_CSV ? "CSV file" : "Value");
        snprintf(s, sizeof s, "%s", ui.ptext);
        while (text_width(f_mono, s) > 260 && strlen(s) > 1)
            memmove(s, s + 1, strlen(s));
        text(f_mono, INK, 120, 357, s);
        cursor = 120 + text_width(f_mono, s) + 1;
        line(INK, 1, cursor, 342, cursor, 362);
        key(B_OK, 400, 337, 70, 30, "OK", 1, KEY_LIT);
        key(B_CANCEL, 476, 337, 70, 30, "Cancel", 1, 0);
        text(f_key, INK, 22, 402, ui.plabel);
    } else if (ui.pmode == P_MENU) {
        rect(0xc3c2b6, 20, 332, 684, 40);
        for (k = 0; k < 3; k++)
            key(B_MENU0 + k, 26 + k * 170, 337, 164, 30, ui.menu[k], 1, 0);
        key(B_CANCEL, 540, 337, 90, 30, "Cancel", 1, 0);
    } else {
        snprintf(s, sizeof s, "%s  %s", M->triple ? "All outputs" : "Output",
                 !ok ? "?" : st->on ? "ON" : "OFF");
        key(B_OUTPUT, 20, 338, 118, 31, s, en, ok && st->on ? KEY_ON : 0);
        key(B_SET, 146, 338, 108, 31, "Set value...", en, 0);
        key(B_CSV, 262, 338, 118, 31, ui.log ? "Stop CSV log" : "CSV log...", en, ui.log ? KEY_LIT : 0);
        x = 388;
        if (!live)
            key(B_LOAD, x, 338, 118, 31, "Demo load...", en, 0);
    }

    /* notice line */
    if (ui.pmode != P_ENTRY) {
        if (ui.lost)
            snprintf(s, sizeof s, "Link unavailable  |  %s", ui.lost_msg);
        else if (ui.notice[0])
            snprintf(s, sizeof s, "%s", ui.notice);
        else if (!live)
            snprintf(s, sizeof s, "Simulated load  |  %g ohm%s%s%s", st->load,
                     M->triple ? "  (" : "", M->triple ? RAIL_LABEL[st->rail] : "", M->triple ? ")" : "");
        else
            snprintf(s, sizeof s, "%s  |  9600 baud 8N2 DTR/DSR", port_name);
        text(f_key, ui.lost || ui.notice_warn ? WARN : INK, 22, 402, s);
        if (live && ok) {
            snprintf(s, sizeof s, "cmd %.0f ms   cycle %.0f ms", ui.command_ms, ui.cycle_ms);
            text(f_mono, 0x6b7476, W - 22 - text_width(f_mono, s), 402, s);
        }
    }
    XCopyArea(dpy, buf, win, gc, 0, 0, W, H, 0, 0);
    XFlush(dpy);
}

/* ---------- input ---------- */

static void quit(void);

static void press(int id)
{
    const psu_state *st = &ui.s;
    if (ui.pmode == P_ENTRY) {
        if (id == B_OK)
            submit();
        else if (id == B_CANCEL)
            close_prompt();
        return;
    }
    if (ui.pmode == P_MENU) {
        if (id >= B_MENU0 && id <= B_MENU2)
            choose(id - B_MENU0);
        else if (id == B_CANCEL)
            close_prompt();
        return;
    }
    if (!connected())
        return;
    ui.notice[0] = 0;
    switch (id) {
    case B_LOW: case B_HIGH:
        if (st->range != (id == B_HIGH))
            send(K_RANGE, id == B_HIGH);
        break;
    case B_OVP: {
        char a[48], b[48];
        snprintf(a, sizeof a, "Trip level  %g V...", st->ovp);
        snprintf(b, sizeof b, "%s protection", st->ovp_on ? "Disable" : "Enable");
        menu(T_OVP_MENU, a, b, "Clear OVP trip");
        break;
    }
    case B_OCP: {
        char a[48], b[48];
        snprintf(a, sizeof a, "Trip level  %g A...", st->ocp);
        snprintf(b, sizeof b, "%s protection", st->ocp_on ? "Disable" : "Enable");
        menu(T_OCP_MENU, a, b, "Clear OCP trip");
        break;
    }
    case B_LIMIT: ui.limits = !ui.limits; break;
    case B_AXIS: ui.axis_i = !ui.axis_i; ui.limits = 1; break;
    case B_RECALL:
    {
        char label[80];
        snprintf(label, sizeof label, "Recall memory 1-%d. This also restores its output enable.", M->slots);
        prompt(T_RECALL, label, 1, M->slots, 0);
        break;
    }
    case B_STORE: {
        char label[48];
        snprintf(label, sizeof label, "Overwrite memory 1-%d", M->slots);
        prompt(T_SAVE, label, 1, M->slots, 0);
        break;
    }
    case B_RAIL0: case B_RAIL1: case B_RAIL2:
        if (st->rail != id - B_RAIL0)
            send(K_RAIL, id - B_RAIL0);
        break;
    case B_TRACK: send(K_TRACK, !st->track); break;
    case B_LOCAL:
        if (port_name)
            quit();
        else
            ui.limits = 0;
        break;
    case B_LEFT: ui.digit = ui.digit > 0 ? ui.digit - 1 : 0; break;
    case B_RIGHT: ui.digit = ui.digit < 3 ? ui.digit + 1 : 3; break;
    case B_OUTPUT: send(K_OUTPUT, !st->on); break;
    case B_SET:
        prompt(T_SETVAL, ui.axis_i ? "Current limit (A)" : "Voltage (V)", axis_min(), axis_max(),
               ui.axis_i ? st->i : st->v);
        break;
    case B_CSV:
        if (ui.log) {
            fclose(ui.log);
            ui.log = NULL;
            notice(0, "%s", "CSV log closed");
        } else {
            prompt(T_CSV, "CSV log file. One row per measurement cycle.", 0, 0, 0);
        }
        break;
    case B_LOAD: {
        char label[64];
        snprintf(label, sizeof label, "Simulated load resistance (ohm)%s%s", M->triple ? ", " : "",
                 M->triple ? RAIL_LABEL[st->rail] : "");
        prompt(T_LOAD, label, .001, 1e9, st->load);
        break;
    }
    }
}

static int hit_at(int x, int y)
{
    int k;
    for (k = nhits - 1; k >= 0; k--)
        if (x >= hits[k].x && x < hits[k].x + hits[k].w && y >= hits[k].y &&
            y < hits[k].y + hits[k].h)
            return hits[k].enabled ? hits[k].id : B_NONE;
    return B_NONE;
}

static void keypress(XKeyEvent *e)
{
    char chars[16];
    KeySym sym;
    int n = XLookupString(e, chars, sizeof chars - 1, &sym, NULL);
    chars[n > 0 ? n : 0] = 0;
    if (ui.pmode == P_ENTRY) {
        size_t len = strlen(ui.ptext);
        if (sym == XK_Return || sym == XK_KP_Enter)
            submit();
        else if (sym == XK_Escape)
            close_prompt();
        else if (sym == XK_BackSpace && len)
            ui.ptext[len - 1] = 0;
        else if (n == 1 && (unsigned char)chars[0] >= 32 && len + 1 < sizeof ui.ptext &&
                 (ui.ptarget == T_CSV || strchr("0123456789.-+eE", chars[0])))
            strcat(ui.ptext, chars);
        return;
    }
    if (ui.pmode == P_MENU) {
        if (sym == XK_Escape)
            close_prompt();
        return;
    }
    switch (sym) {
    case XK_Up: case XK_KP_Up: adjust(1); break;
    case XK_Down: case XK_KP_Down: adjust(-1); break;
    case XK_Left: case XK_KP_Left: press(B_LEFT); break;
    case XK_Right: case XK_KP_Right: press(B_RIGHT); break;
    default: break;
    }
}

static int running = 1;

static void quit(void)
{
    running = 0;
}

static void handle(XEvent *e)
{
    int id;
    switch (e->type) {
    case Expose:
        if (e->xexpose.count == 0)
            XCopyArea(dpy, buf, win, gc, 0, 0, W, H, 0, 0);
        break;
    case ButtonPress:
        id = hit_at(e->xbutton.x, e->xbutton.y);
        if (e->xbutton.button == Button4 || e->xbutton.button == Button5) {
            if (id == -1 || (e->xbutton.x >= 24 && e->xbutton.x < 548 &&
                             e->xbutton.y >= 90 && e->xbutton.y < 228))
                adjust(e->xbutton.button == Button4 ? 1 : -1);
        } else if (e->xbutton.button == Button1) {
            if (id == -1) {
                ui.dragging = 1;
                ui.drag_y = e->xbutton.y_root;
            } else {
                ui.down_id = id;
            }
        }
        draw();
        break;
    case MotionNotify:
        if (ui.dragging) {
            int delta = (ui.drag_y - e->xmotion.y_root) / 10;
            if (delta) {
                ui.drag_y -= delta * 10;
                adjust(delta);
                draw();
            }
        }
        break;
    case ButtonRelease:
        if (e->xbutton.button == Button1) {
            id = hit_at(e->xbutton.x, e->xbutton.y);
            ui.dragging = 0;
            if (ui.down_id && id == ui.down_id) {
                ui.down_id = 0;
                press(id);
            }
            ui.down_id = 0;
            draw();
        }
        break;
    case KeyPress:
        keypress(&e->xkey);
        draw();
        break;
    case ClientMessage:
        if ((Atom)e->xclient.data.l[0] == wm_delete)
            quit();
        break;
    }
}

int run_panel(const psu_model *model, const char *port, double command_delay)
{
    XSizeHints *hints;
    XClassHint *cls;
    char title[128];
    int xfd;

    port_name = port;
    M = model;
    memset(&ui, 0, sizeof ui);
    ui.digit = 2;
    if (!(dpy = XOpenDisplay(NULL))) {
        fprintf(stderr, "Cannot open the X display. Check DISPLAY or use ssh -X. "
                        "--status and --set work without X.\n");
        return 1;
    }
    scr = DefaultScreen(dpy);
    vis = DefaultVisual(dpy, scr);
    cmap = DefaultColormap(dpy, scr);
    win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), 0, 0, W, H, 0, 0, px(CASE));
    snprintf(title, sizeof title, "%s  |  %s", M->name, port ? port : "Demo");
    XStoreName(dpy, win, title);
    cls = XAllocClassHint();
    cls->res_name = (char *)M->command;
    cls->res_class = (char *)M->name;
    XSetClassHint(dpy, win, cls);
    XFree(cls);
    hints = XAllocSizeHints();
    hints->flags = PMinSize | PMaxSize;
    hints->min_width = hints->max_width = W;
    hints->min_height = hints->max_height = H;
    XSetWMNormalHints(dpy, win, hints);
    XFree(hints);
    wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wm_delete, 1);
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | ButtonReleaseMask |
                               Button1MotionMask | KeyPressMask);
    buf = XCreatePixmap(dpy, win, W, H, (unsigned)DefaultDepth(dpy, scr));
    gc = XCreateGC(dpy, buf, 0, NULL);
    xd = XftDrawCreate(dpy, buf, vis, cmap);
    dst_pic = XRenderCreatePicture(dpy, buf, XRenderFindVisualFormat(dpy, vis), 0, NULL);
    f_title = font("DejaVu Sans:bold:pixelsize=30", "sans:bold:pixelsize=30");
    f_desc = font("DejaVu Sans:bold:pixelsize=12", "sans:bold:pixelsize=12");
    f_badge = font("DejaVu Sans:bold:pixelsize=16", "sans:bold:pixelsize=16");
    f_key = font("DejaVu Sans:pixelsize=13", "sans:pixelsize=13");
    f_ann = font("DejaVu Sans:bold:pixelsize=13", "sans:bold:pixelsize=13");
    f_unit = font("DejaVu Sans:pixelsize=22", "sans:pixelsize=22");
    f_mono = font("DejaVu Sans Mono:pixelsize=12", "monospace:pixelsize=12");
    f_post = font("DejaVu Sans:bold:pixelsize=14", "sans:bold:pixelsize=14");

    if (worker_start(&wk, M, port, command_delay)) {
        fprintf(stderr, "Cannot start the serial thread\n");
        return 1;
    }
    draw();
    XMapWindow(dpy, win);
    xfd = ConnectionNumber(dpy);
    while (running) {
        fd_set fds;
        struct timeval tv = {0, 200000};
        char drain[64];
        int changed = 0;
        while (XPending(dpy) && running) {
            XEvent e;
            XNextEvent(dpy, &e);
            handle(&e);
        }
        if (!running)
            break;
        FD_ZERO(&fds);
        FD_SET(xfd, &fds);
        FD_SET(wk.wake[0], &fds);
        if (select((xfd > wk.wake[0] ? xfd : wk.wake[0]) + 1, &fds, NULL, NULL, &tv) < 0 &&
            errno != EINTR)
            break;
        while (read(wk.wake[0], drain, sizeof drain) > 0)
            changed = 1;
        if (changed) {
            sync_worker();
            draw();
        }
    }
    /* Close: stop polling, return the supply to local (no output command), exit. */
    XUnmapWindow(dpy, win);
    XFlush(dpy);
    worker_stop(&wk);
    if (ui.log)
        fclose(ui.log);
    pthread_mutex_lock(&wk.mu);
    if (wk.lost && wk.lost_msg[0] && !ui.lost)
        fprintf(stderr, "%s\n", wk.lost_msg);
    pthread_mutex_unlock(&wk.mu);
    XRenderFreePicture(dpy, dst_pic);
    XftDrawDestroy(xd);
    XFreePixmap(dpy, buf);
    XFreeGC(dpy, gc);
    XCloseDisplay(dpy);
    return 0;
}
