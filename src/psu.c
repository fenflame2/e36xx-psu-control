#define _DEFAULT_SOURCE
#include "psu.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

double psu_startup_delay = DEFAULT_STARTUP_DELAY;

const psu_model MODELS[NMODELS] = {
    {"E3631A", "e3631a", "TRIPLE OUTPUT DC POWER SUPPLY   /   80 W", 1, 0, {{0}},
     0, 0, 0, 0, 0, 3, 1},
    {"E3632A", "e3632a", "DC POWER SUPPLY   /   120 W", 0, 2,
     {{"P15V", "15 V / 7 A", 15, 7}, {"P30V", "30 V / 4 A", 30, 4}},
     1, 32, 1, 0, 7.5, 3, 1},
    {"E3640A", "e3640a", "DC POWER SUPPLY   /   30 W", 0, 2,
     {{"P8V", "8 V / 3 A", 8, 3}, {"P20V", "20 V / 1.5 A", 20, 1.5}},
     1, 22, 0, 0, 0, 5, 0},
    {"E3644A", "e3644a", "DC POWER SUPPLY   /   80 W", 0, 2,
     {{"P8V", "8 V / 8 A", 8, 8}, {"P20V", "20 V / 4 A", 20, 4}},
     1, 22, 0, 0, 0, 5, 0},
};

const char *RAIL_NAME[NRAILS] = {"P6V", "P25V", "N25V"};
const char *RAIL_LABEL[NRAILS] = {"+6 V", "+25 V", "-25 V"};
static const double RAIL_LIMIT[NRAILS][3] = {{0, 6, 5}, {0, 25, 1}, {-25, 0, 1}};

const psu_model *model_find(const char *name)
{
    int n;
    for (n = 0; n < NMODELS; n++)
        if (strcasecmp(name, MODELS[n].name) == 0)
            return &MODELS[n];
    return NULL;
}

int rail_index(const char *name)
{
    int n;
    for (n = 0; n < NRAILS; n++)
        if (strcasecmp(name, RAIL_NAME[n]) == 0)
            return n;
    return -1;
}

void rail_bounds(int rail, int current, double *lo, double *hi)
{
    *lo = current ? 0 : RAIL_LIMIT[rail][0];
    *hi = current ? RAIL_LIMIT[rail][2] : RAIL_LIMIT[rail][1];
}

int psu_range_index(const psu_model *m, const char *name)
{
    int n;
    for (n = 0; n < m->nranges; n++)
        if (strcasecmp(name, m->ranges[n].name) == 0)
            return n;
    return -1;
}

int psu_supports(const psu_model *m, psu_item item)
{
    switch (item) {
    case R_MEAS_V: case R_MEAS_I: case R_COND: case R_VOLT: case R_CURR: case R_OUTPUT:
        return 1;
    case R_RAIL: case R_TRACK:
        return m->triple;
    case R_OCP: case R_OCP_ON: case R_OCP_TRIP:
        return m->has_ocp;
    default:
        return !m->triple;
    }
}

/* ---------- live instrument: one command, one value ---------- */

static int ask(psu_device *d, const char *cmd, char *reply, char *err)
{
    return link_query(&d->link, cmd, reply, 128, err);
}

static void unquote(char *s)
{
    size_t n = strlen(s), a = 0, b = n;
    while (a < b && s[a] == '"')
        a++;
    while (b > a && s[b - 1] == '"')
        b--;
    memmove(s, s + a, b - a);
    s[b - a] = 0;
}

static int ask_number(psu_device *d, const char *cmd, double *out, char *err)
{
    char reply[128], *end;
    if (ask(d, cmd, reply, err))
        return -1;
    *out = strtod(reply, &end);
    if (end == reply || *end || !isfinite(*out)) {
        snprintf(err, PSU_ERR, "Unexpected reply to %s: %s", cmd, reply);
        return -1;
    }
    return 0;
}

static int ask_flag(psu_device *d, const char *cmd, int *out, char *err)
{
    char reply[128];
    if (ask(d, cmd, reply, err))
        return -1;
    if (strcmp(reply, "0") && strcmp(reply, "1")) {
        snprintf(err, PSU_ERR, "Unexpected reply to %s: %s", cmd, reply);
        return -1;
    }
    *out = reply[0] == '1';
    return 0;
}

static int ask_int(psu_device *d, const char *cmd, long *out, char *err)
{
    char reply[128], *end;
    if (ask(d, cmd, reply, err))
        return -1;
    *out = strtol(reply, &end, 10);
    if (end == reply || *end) {
        snprintf(err, PSU_ERR, "Unexpected reply to %s: %s", cmd, reply);
        return -1;
    }
    return 0;
}

static int ask_word(psu_device *d, const char *cmd, char *reply, char *err)
{
    if (ask(d, cmd, reply, err))
        return -1;
    unquote(reply);
    return 0;
}

void psu_mode(psu_state *s)
{
    /* Questionable condition bit 0: voltage unregulated (CC), bit 1: current
       unregulated (CV), bit 4: over-temperature (single-output models). */
    strcpy(s->mode, s->on ? (const char *[]){"UNREG", "CC", "CV", "FAULT"}[s->cond & 3] : "OFF");
    if (s->on && (s->cond & 16))
        strcpy(s->mode, "THERMAL");
    if (s->on && (s->ovp_trip || s->ocp_trip))
        strcpy(s->mode, "OFF");
}

static int live_read(psu_device *d, psu_item item, psu_state *s, char *err)
{
    char cmd[64], word[128];
    int triple = d->model->triple;
    switch (item) {
    case R_MEAS_V:
        if (triple) {
            snprintf(cmd, sizeof cmd, "MEAS:VOLT? %s", RAIL_NAME[s->rail]);
            return ask_number(d, cmd, &s->mv, err);
        }
        return ask_number(d, "MEAS:VOLT?", &s->mv, err);
    case R_MEAS_I:
        if (triple) {
            snprintf(cmd, sizeof cmd, "MEAS:CURR? %s", RAIL_NAME[s->rail]);
            return ask_number(d, cmd, &s->mi, err);
        }
        return ask_number(d, "MEAS:CURR?", &s->mi, err);
    case R_COND:
        if (triple) {
            snprintf(cmd, sizeof cmd, "STAT:QUES:INST:ISUM%d:COND?", s->rail + 1);
            return ask_int(d, cmd, &s->cond, err);
        }
        return ask_int(d, "STAT:QUES:COND?", &s->cond, err);
    case R_VOLT: return ask_number(d, "VOLT?", &s->v, err);
    case R_CURR: return ask_number(d, "CURR?", &s->i, err);
    case R_RANGE:
        if (ask_word(d, "VOLT:RANG?", word, err))
            return -1;
        s->range = psu_range_index(d->model, word);
        if (s->range < 0) {
            snprintf(err, PSU_ERR, "Unrecognized range: %s", word);
            return -1;
        }
        return 0;
    case R_RAIL:
        if (ask_word(d, "INST?", word, err))
            return -1;
        s->rail = rail_index(word);
        if (s->rail < 0) {
            snprintf(err, PSU_ERR, "Unexpected selected output: %s", word);
            return -1;
        }
        return 0;
    case R_OUTPUT: return ask_flag(d, "OUTP?", &s->on, err);
    case R_TRACK: return ask_flag(d, "OUTP:TRAC?", &s->track, err);
    case R_OVP: return ask_number(d, "VOLT:PROT?", &s->ovp, err);
    case R_OVP_ON: return ask_flag(d, "VOLT:PROT:STAT?", &s->ovp_on, err);
    case R_OVP_TRIP: return ask_flag(d, "VOLT:PROT:TRIP?", &s->ovp_trip, err);
    case R_OCP: return ask_number(d, "CURR:PROT?", &s->ocp, err);
    case R_OCP_ON: return ask_flag(d, "CURR:PROT:STAT?", &s->ocp_on, err);
    case R_OCP_TRIP: return ask_flag(d, "CURR:PROT:TRIP?", &s->ocp_trip, err);
    default: return 0;
    }
}

static int live_do(psu_device *d, const psu_action *a, char *err)
{
    char cmd[64], reply[128];
    const psu_model *m = d->model;
    const char *onoff = a->value ? "ON" : "OFF";
    switch (a->key) {
    case K_VOLT: snprintf(cmd, sizeof cmd, "VOLT %.4f", a->value); break;
    case K_CURR: snprintf(cmd, sizeof cmd, "CURR %.4f", a->value); break;
    case K_OUTPUT: snprintf(cmd, sizeof cmd, "OUTP %s", onoff); break;
    case K_SAVE: snprintf(cmd, sizeof cmd, "*SAV %d", (int)a->value); break;
    case K_RECALL: snprintf(cmd, sizeof cmd, "*RCL %d", (int)a->value); break;
    case K_RANGE:
        if (m->triple)
            goto unsupported;
        snprintf(cmd, sizeof cmd, "VOLT:RANG %s", m->ranges[(int)a->value].name);
        break;
    case K_OVP: if (m->triple) goto unsupported; snprintf(cmd, sizeof cmd, "VOLT:PROT %.4f", a->value); break;
    case K_OVP_ON: if (m->triple) goto unsupported; snprintf(cmd, sizeof cmd, "VOLT:PROT:STAT %s", onoff); break;
    case K_OVP_CLEAR: if (m->triple) goto unsupported; strcpy(cmd, "VOLT:PROT:CLE"); break;
    case K_OCP: if (!m->has_ocp) goto unsupported; snprintf(cmd, sizeof cmd, "CURR:PROT %.4f", a->value); break;
    case K_OCP_ON: if (!m->has_ocp) goto unsupported; snprintf(cmd, sizeof cmd, "CURR:PROT:STAT %s", onoff); break;
    case K_OCP_CLEAR: if (!m->has_ocp) goto unsupported; strcpy(cmd, "CURR:PROT:CLE"); break;
    case K_RAIL: if (!m->triple) goto unsupported; snprintf(cmd, sizeof cmd, "INST %s", RAIL_NAME[(int)a->value]); break;
    case K_TRACK: if (!m->triple) goto unsupported; snprintf(cmd, sizeof cmd, "OUTP:TRAC %s", onoff); break;
    default:
        snprintf(err, PSU_ERR, "The simulated load exists only in demo mode.");
        return E_REJECTED;
    }
    /* Send the setting, then read the error queue until it reports
       +0,"No error". -410 (query interrupted) and -420 (query unterminated)
       concern an earlier query, not this setting, so they are reported as a
       link warning while the setting itself counts as accepted. */
    if (link_write(&d->link, cmd, err))
        return E_LOST;
    {
        char rejected[160] = "", link_note[160] = "";
        int k;
        for (k = 0; k < 20; k++) {
            int code;
            if (ask(d, "SYST:ERR?", reply, err))
                return E_LOST;
            code = atoi(reply);
            if (code == 0)
                break;
            if (code == -410 || code == -420) {
                if (!link_note[0])
                    snprintf(link_note, sizeof link_note, "%s", reply);
            } else if (!rejected[0]) {
                snprintf(rejected, sizeof rejected, "%s", reply);
            }
        }
        if (rejected[0]) {
            snprintf(err, PSU_ERR, "Supply rejected %s: %s", cmd, rejected);
            return E_REJECTED;
        }
        if (link_note[0]) {
            snprintf(err, PSU_ERR, "%s accepted; supply also reported %s", cmd, link_note);
            return E_WARN;
        }
    }
    return E_OK;
unsupported:
    snprintf(err, PSU_ERR, "Not available on the %s", m->name);
    return E_REJECTED;
}

/* ---------- offline demo: ideal source into a resistive load ---------- */

static void demo_reset(psu_device *d)
{
    const psu_model *m = d->model;
    int r;
    if (m->triple) {
        d->rail = 0;
        d->on = d->track = 0;
        for (r = 0; r < NRAILS; r++) {
            d->tv[r] = 0;
            d->ti[r] = RAIL_LIMIT[r][2];
        }
        return;
    }
    memset(&d->set, 0, sizeof d->set);
    d->set.v = 5;
    d->set.i = 1;
    d->set.ovp = m->ovp_max;
    d->set.ovp_on = 1;
    if (m->has_ocp) {
        d->set.ocp = m->ocp_max;
        d->set.ocp_on = 1;
    }
}

static void demo_state(psu_device *d, psu_state *s)
{
    memset(s, 0, sizeof *s);
    if (d->model->triple) {
        int r = d->rail;
        double v = d->tv[r], i = d->ti[r], load = d->loads[r];
        s->rail = r;
        s->v = v;
        s->i = i;
        s->on = d->on;
        s->track = d->track;
        s->load = load;
        s->mv = d->on ? copysign(fmin(fabs(v), i * load), v) : 0;
        s->mi = fabs(s->mv) / load;
        s->cond = d->on ? (fabs(v) > i * load ? 1 : 2) : 0;
        psu_mode(s);
        return;
    }
    {
        demo_single *t = &d->set;
        double v = fmin(t->v, d->load * t->i);
        int active;
        if (t->on && t->ovp_on && v >= t->ovp)
            d->ovp_trip = 1;
        active = t->on && !d->ovp_trip;
        if (active && d->model->has_ocp && t->ocp_on && v / d->load > t->ocp)
            d->ocp_trip = 1;
        active = active && !d->ocp_trip;
        s->v = t->v;
        s->i = t->i;
        s->ovp = t->ovp;
        s->ocp = t->ocp;
        s->range = t->range;
        s->on = t->on;
        s->ovp_on = t->ovp_on;
        s->ocp_on = t->ocp_on;
        s->ovp_trip = d->ovp_trip;
        s->ocp_trip = d->ocp_trip;
        s->load = d->load;
        s->mv = active ? v : 0;
        s->mi = active ? v / d->load : 0;
        s->cond = active ? (v < t->v ? 1 : 2) : 0;
        psu_mode(s);
    }
}

static int demo_triple(psu_device *d, const psu_action *a, char *err)
{
    int r = d->rail, slot = (int)a->value;
    double lo, hi;
    switch (a->key) {
    case K_RAIL: d->rail = (int)a->value; break;
    case K_VOLT: case K_CURR:
        rail_bounds(r, a->key == K_CURR, &lo, &hi);
        if (!(a->value >= lo && a->value <= hi)) {
            snprintf(err, PSU_ERR, "Data out of range: %s %g to %g", RAIL_LABEL[r], lo, hi);
            return E_REJECTED;
        }
        if (a->key == K_CURR) {
            d->ti[r] = a->value;
        } else {
            d->tv[r] = a->value;
            if (d->track && r)
                d->tv[r == 1 ? 2 : 1] = -a->value;
        }
        break;
    case K_LOAD: d->loads[r] = a->value; break;
    case K_TRACK:
        if (a->value && !d->track)
            d->tv[2] = -d->tv[1];
        d->track = a->value != 0;
        break;
    case K_OUTPUT: d->on = a->value != 0; break;
    case K_SAVE: case K_RECALL:
        if (slot < 1 || slot > 3) {
            snprintf(err, PSU_ERR, "Use memory 1, 2 or 3");
            return E_REJECTED;
        }
        if (a->key == K_SAVE) {
            demo_preset *p = &d->preset[slot];
            p->used = 1;
            p->rail = d->rail;
            p->on = d->on;
            p->track = d->track;
            memcpy(p->v, d->tv, sizeof p->v);
            memcpy(p->i, d->ti, sizeof p->i);
        } else if (d->preset[slot].used) {
            demo_preset *p = &d->preset[slot];
            d->rail = p->rail;
            d->on = p->on;
            d->track = p->track;
            memcpy(d->tv, p->v, sizeof p->v);
            memcpy(d->ti, p->i, sizeof p->i);
        } else {
            demo_reset(d);   /* an unused memory recalls the reset settings */
        }
        break;
    default:
        snprintf(err, PSU_ERR, "Not available on the E3631A");
        return E_REJECTED;
    }
    return E_OK;
}

static int demo_do(psu_device *d, const psu_action *a, char *err)
{
    const psu_model *m = d->model;
    demo_single *t = &d->set;
    psu_state s;
    int slot = (int)a->value;
    if (m->triple)
        return demo_triple(d, a, err);
    switch (a->key) {
    case K_VOLT: t->v = a->value; break;
    case K_CURR: t->i = a->value; break;
    case K_OUTPUT: t->on = a->value != 0; break;
    case K_RANGE:
        t->range = (int)a->value;
        t->v = fmin(t->v, m->ranges[t->range].vmax);
        t->i = fmin(t->i, m->ranges[t->range].imax);
        break;
    case K_OVP: t->ovp = a->value; break;
    case K_OVP_ON: t->ovp_on = a->value != 0; break;
    case K_OVP_CLEAR: d->ovp_trip = 0; break;
    case K_OCP: case K_OCP_ON: case K_OCP_CLEAR:
        if (!m->has_ocp)
            goto unsupported;
        if (a->key == K_OCP)
            t->ocp = a->value;
        else if (a->key == K_OCP_ON)
            t->ocp_on = a->value != 0;
        else
            d->ocp_trip = 0;
        break;
    case K_LOAD: d->load = a->value; break;
    case K_SAVE: case K_RECALL:
        if (slot < 1 || slot > m->slots) {
            snprintf(err, PSU_ERR, "Use memory 1 to %d", m->slots);
            return E_REJECTED;
        }
        if (a->key == K_SAVE) {
            d->slot[slot] = *t;
            d->slot_used[slot] = 1;
        } else if (d->slot_used[slot]) {
            *t = d->slot[slot];
        } else if (m->recall_empty_resets) {
            /* The E3632A recalls reset values from an unused memory. */
            demo_reset(d);
            t->v = 0;
            t->i = m->ranges[0].imax;
            d->ovp_trip = d->ocp_trip = 0;
        } else {
            snprintf(err, PSU_ERR, "That demo memory is empty.");
            return E_REJECTED;
        }
        break;
    default:
        goto unsupported;
    }
    demo_state(d, &s);
    return E_OK;
unsupported:
    snprintf(err, PSU_ERR, "Not available on the %s", m->name);
    return E_REJECTED;
}

/* ---------- public ---------- */

/* Sends *IDN? and returns the model field. A late reply to an earlier
   program's query can arrive first; an identity always contains commas, so
   up to two lines without one are skipped. */
static int identity(psu_link *link, char *reply, size_t size, char *model, char *err)
{
    char *comma;
    int skip;
    model[0] = 0;
    if (link_query(link, "*IDN?", reply, size, err))
        return -1;
    for (skip = 0; skip < 2 && !strchr(reply, ','); skip++)
        if (link_query_next(link, reply, size, err))
            return -1;
    comma = strchr(reply, ',');
    if (comma) {
        char *start = comma + 1, *end = strchr(start, ',');
        size_t n = end ? (size_t)(end - start) : strlen(start), k;
        while (n && isspace((unsigned char)*start)) {
            start++;
            n--;
        }
        while (n && isspace((unsigned char)start[n - 1]))
            n--;
        if (n > 15)
            n = 15;
        for (k = 0; k < n; k++)
            model[k] = (char)toupper((unsigned char)start[k]);
        model[n] = 0;
    }
    return 0;
}

int psu_open(psu_device *d, const psu_model *m, const char *port, double command_delay, char *err)
{
    char reply[128], model[16];
    int r;
    memset(d, 0, sizeof *d);
    d->model = m;
    d->link.fd = -1;
    if (!port) {
        demo_reset(d);
        d->load = 10;
        if (m->triple) {
            d->tv[0] = 5;
            d->tv[1] = 12;
            d->tv[2] = -12;
            for (r = 0; r < NRAILS; r++)
                d->loads[r] = 10;
        }
        return 0;
    }
    if (!(command_delay >= 0 && command_delay <= 2)) {
        snprintf(err, PSU_ERR, "Command delay must be between 0 and 2 seconds");
        return -1;
    }
    if (link_open(&d->link, port, err))
        return -1;
    d->live = 1;
    /* A half-second gap before *IDN?, SYST:REM and *CLS passed the physical
       E3632A startup test. Later commands use the operating gap. */
    d->link.command_delay = command_delay;
    d->link.startup_delay = psu_startup_delay;
    d->link.startup_remaining = 3;
    if (identity(&d->link, reply, sizeof reply, model, err))
        goto fail;
    if (strcmp(model, m->name)) {
        snprintf(err, PSU_ERR, "Expected %s, received %s", m->name, reply);
        goto fail;
    }
    if (link_write(&d->link, "SYST:REM", err))
        goto fail;
    d->remote = 1;
    /* Clear errors left by an earlier session (for example a reply that was
       never read before a program was stopped), so that the error check after
       each command reports only that command. */
    if (link_write(&d->link, "*CLS", err))
        goto fail;
    return 0;
fail:
    link_close(&d->link);
    d->live = 0;
    return -1;
}

int psu_read(psu_device *d, psu_item item, psu_state *s, char *err)
{
    if (!psu_supports(d->model, item))
        return E_OK;
    if (d->live) {
        if (live_read(d, item, s, err))
            return E_LOST;
    } else {
        psu_state t;
        demo_state(d, &t);
        switch (item) {
        case R_MEAS_V: s->mv = t.mv; break;
        case R_MEAS_I: s->mi = t.mi; break;
        case R_COND: s->cond = t.cond; break;
        case R_VOLT: s->v = t.v; break;
        case R_CURR: s->i = t.i; break;
        case R_RANGE: s->range = t.range; break;
        case R_RAIL: s->rail = t.rail; break;
        case R_OUTPUT: s->on = t.on; break;
        case R_TRACK: s->track = t.track; break;
        case R_OVP: s->ovp = t.ovp; break;
        case R_OVP_ON: s->ovp_on = t.ovp_on; break;
        case R_OVP_TRIP: s->ovp_trip = t.ovp_trip; break;
        case R_OCP: s->ocp = t.ocp; break;
        case R_OCP_ON: s->ocp_on = t.ocp_on; break;
        case R_OCP_TRIP: s->ocp_trip = t.ocp_trip; break;
        default: break;
        }
        s->load = t.load;
    }
    psu_mode(s);
    return E_OK;
}

int psu_read_all(psu_device *d, psu_state *s, char *err)
{
    /* The E3631A's selected rail comes first: the measurements name it. */
    static const psu_item order[R_COUNT] = {
        R_RAIL, R_VOLT, R_CURR, R_RANGE, R_OUTPUT, R_TRACK, R_OVP, R_OVP_ON, R_OVP_TRIP,
        R_OCP, R_OCP_ON, R_OCP_TRIP, R_MEAS_V, R_MEAS_I, R_COND};
    int k;
    memset(s, 0, sizeof *s);
    for (k = 0; k < R_COUNT; k++)
        if (psu_read(d, order[k], s, err))
            return E_LOST;
    return E_OK;
}

int psu_do(psu_device *d, const psu_action *a, char *err)
{
    return d->live ? live_do(d, a, err) : demo_do(d, a, err);
}

int psu_close(psu_device *d, char *err)
{
    int rc = 0;
    if (d->live) {
        /* Return the front panel to local control. No output command is sent. */
        if (d->remote)
            rc = link_write(&d->link, "SYST:LOC", err);
        link_close(&d->link);
        d->live = 0;
    }
    return rc;
}
