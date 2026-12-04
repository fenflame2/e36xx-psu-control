/* Simulated E36xx supply on a pseudo-terminal, for testing without hardware.
 *
 *   fake_psu [--model E3631A|E3632A|E3640A|E3644A] [--meas-ms N] [--log FILE]
 *
 * Prints the slave device path on stdout, then answers SCPI commands one
 * line at a time. Each character is delayed as on a 9600 baud 8N2 link
 * (11 bits, about 1.15 ms). MEAS:VOLT? and MEAS:CURR? take --meas-ms
 * (default 200 ms) to model the supply's measurement time; other queries
 * take 2 ms. A command that arrives before a query reply has been sent
 * puts -410 (Query INTERRUPTED) in the error queue, like the instrument.
 * Run test programs with PSU_CONTROL_NO_MODEM_LINES=1, since a PTY has no
 * DTR/DSR pins.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static int fd;
static FILE *logfile;
static double meas_ms = 200;
static struct { const char *name, *lo, *hi; double vlo, ilo, vhi, ihi; int ocp, triple; } models[] = {
    {"E3632A", "P15V", "P30V", 15, 7, 30, 4, 1, 0},
    {"E3640A", "P8V", "P20V", 8, 3, 20, 1.5, 0, 0},
    {"E3644A", "P8V", "P20V", 8, 8, 20, 4, 0, 0},
    {"E3631A", "", "", 0, 0, 0, 0, 0, 1},
};
static int mdl;
static double v = 0, i = 7, ovp = 32, ocp = 7.5, load = 10;
static int on, ovp_on = 1, ocp_on = 1, ovp_trip, ocp_trip, hi_range, remote;
static int errq[16], nerr;
static struct { double v, i, ovp, ocp; int on, hi; } mem[6];
/* E3631A */
static const char *rails[3] = {"P6V", "P25V", "N25V"};
static double tv[3] = {0, 0, 0}, ti[3] = {5, 1, 1}, tlo[3] = {0, 0, -25.75}, thi[3] = {6.18, 25.75, 0},
              timax[3] = {5.15, 1.03, 1.03};
static int sel, track;

static int rail_of(const char *s)
{
    int k;
    for (k = 0; k < 3; k++)
        if (s && !strcasecmp(s, rails[k]))
            return k;
    return -1;
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void pause_ms(double ms)
{
    struct timespec ts = {(time_t)(ms / 1000), (long)(fmod(ms, 1000) * 1e6)};
    nanosleep(&ts, NULL);
}

static void push_error(int code)
{
    if (nerr < 16)
        errq[nerr++] = code;
}

static char inbuf[4096];
static size_t inlen;

/* Pull any bytes the host has sent; each costs one character time. */
static void pump(double wait)
{
    fd_set s;
    struct timeval tv = {0, (long)(wait * 1e6)};
    FD_ZERO(&s);
    FD_SET(fd, &s);
    if (select(fd + 1, &s, NULL, NULL, &tv) > 0) {
        ssize_t n = read(fd, inbuf + inlen, sizeof inbuf - inlen - 1);
        if (n > 0) {
            pause_ms(n * 1.146);
            inlen += (size_t)n;
        } else if (n < 0) {
            pause_ms(5);          /* no client has the slave open */
        }
    }
}

static int line_waiting(void)
{
    return memchr(inbuf, '\n', inlen) != NULL;
}

static void reply(const char *text, double work_ms)
{
    char out[160];
    size_t k, n;
    double end = now() + work_ms / 1000;
    while (now() < end) {
        pump(end - now());
        if (line_waiting()) {          /* new command before our answer: -410 */
            push_error(-410);
            if (logfile)
                fprintf(logfile, "%.3f  -410 Query INTERRUPTED\n", now());
            return;
        }
    }
    n = (size_t)snprintf(out, sizeof out, "%s\n", text);
    for (k = 0; k < n; k++) {       /* 9600 baud, 8N2 */
        if (write(fd, out + k, 1) < 0)
            return;
        pause_ms(1.146);
    }
}

static double out_v(void) { return on && !ovp_trip && !ocp_trip ? fmin(v, i * load) : 0; }

static void check_trips(void)
{
    if (on && ovp_on && out_v() >= ovp)
        ovp_trip = 1;
    if (on && ocp_on && out_v() / load > ocp)
        ocp_trip = 1;
}

static void handle(char *cmd)
{
    char r[96], *arg = strchr(cmd, ' ');
    double x = arg ? atof(arg + 1) : 0;
    int flag = arg && (!strcasecmp(arg + 1, "ON") || !strcmp(arg + 1, "1"));
    if (arg)
        *arg++ = 0;
    if (logfile)
        fprintf(logfile, "%.3f  %s%s%s\n", now(), cmd, arg ? " " : "", arg ? arg : "");
#define IS(s) (!strcasecmp(cmd, s))
    if (IS("*IDN?")) { snprintf(r, sizeof r, "HEWLETT-PACKARD,%s,0,1.1-5.0-1.0", models[mdl].name); reply(r, 5); }
    else if (models[mdl].triple && IS("INST?")) { snprintf(r, sizeof r, "%s", rails[sel]); reply(r, 2); }
    else if (models[mdl].triple && IS("INST")) { int k = rail_of(arg); if (k < 0) push_error(-224); else sel = k; }
    else if (models[mdl].triple && IS("VOLT?")) { snprintf(r, sizeof r, "%+.5E", tv[sel]); reply(r, 2); }
    else if (models[mdl].triple && IS("CURR?")) { snprintf(r, sizeof r, "%+.5E", ti[sel]); reply(r, 2); }
    else if (models[mdl].triple && (IS("MEAS:VOLT?") || IS("MEAS:CURR?"))) {
        int k = arg ? rail_of(arg) : sel;
        double out = 0;
        if (k < 0) { push_error(-224); return; }
        if (on) out = copysign(fmin(fabs(tv[k]), ti[k] * load), tv[k]);
        snprintf(r, sizeof r, "%+.5E", IS("MEAS:VOLT?") ? out : fabs(out) / load);
        reply(r, meas_ms);
    }
    else if (models[mdl].triple && !strncasecmp(cmd, "STAT:QUES:INST:ISUM", 19)) {
        int k = cmd[19] - '1';
        if (k < 0 || k > 2) { push_error(-113); return; }
        snprintf(r, sizeof r, "%d", !on ? 0 : fabs(tv[k]) > ti[k] * load ? 1 : 2);
        reply(r, 2);
    }
    else if (models[mdl].triple && IS("OUTP:TRAC?")) reply(track ? "1" : "0", 2);
    else if (models[mdl].triple && IS("OUTP:TRAC")) { track = flag; if (track) tv[2] = -tv[1]; }
    else if (models[mdl].triple && IS("VOLT")) { if (x < tlo[sel] || x > thi[sel]) push_error(-222); else { tv[sel] = x; if (track && sel) tv[sel == 1 ? 2 : 1] = -x; } }
    else if (models[mdl].triple && IS("CURR")) { if (x < 0 || x > timax[sel]) push_error(-222); else ti[sel] = x; }
    else if (models[mdl].triple && (IS("VOLT:RANG") || IS("VOLT:RANG?") || !strncasecmp(cmd, "VOLT:PROT", 9) || !strncasecmp(cmd, "CURR:PROT", 9) || IS("STAT:QUES:COND?"))) push_error(-113);
    else if (!models[mdl].ocp && !strncasecmp(cmd, "CURR:PROT", 9)) push_error(-113);
    else if (IS("SYST:REM")) remote = 1;
    else if (IS("*CLS")) nerr = 0;
    else if (IS("SYST:LOC")) remote = 0;
    else if (IS("SYST:ERR?")) {
        if (nerr) {
            snprintf(r, sizeof r, "%d,\"%s\"", errq[0], errq[0] == -410 ? "Query INTERRUPTED" :
                     errq[0] == -222 ? "Data out of range" : "Undefined header");
            memmove(errq, errq + 1, sizeof errq[0] * (size_t)--nerr);
            reply(r, 2);
        } else {
            reply("+0,\"No error\"", 2);
        }
    }
    else if (IS("VOLT?")) { snprintf(r, sizeof r, "%+.5E", v); reply(r, 2); }
    else if (IS("CURR?")) { snprintf(r, sizeof r, "%+.5E", i); reply(r, 2); }
    else if (IS("MEAS:VOLT?")) { check_trips(); snprintf(r, sizeof r, "%+.5E", out_v()); reply(r, meas_ms); }
    else if (IS("MEAS:CURR?")) { check_trips(); snprintf(r, sizeof r, "%+.5E", out_v() / load); reply(r, meas_ms); }
    else if (IS("VOLT:PROT?")) { snprintf(r, sizeof r, "%+.5E", ovp); reply(r, 2); }
    else if (IS("CURR:PROT?")) { snprintf(r, sizeof r, "%+.5E", ocp); reply(r, 2); }
    else if (IS("VOLT:PROT:STAT?")) reply(ovp_on ? "1" : "0", 2);
    else if (IS("CURR:PROT:STAT?")) reply(ocp_on ? "1" : "0", 2);
    else if (IS("VOLT:PROT:TRIP?")) { check_trips(); reply(ovp_trip ? "1" : "0", 2); }
    else if (IS("CURR:PROT:TRIP?")) { check_trips(); reply(ocp_trip ? "1" : "0", 2); }
    else if (IS("VOLT:RANG?")) reply(hi_range ? models[mdl].hi : models[mdl].lo, 2);
    else if (IS("OUTP?")) reply(on ? "1" : "0", 2);
    else if (IS("STAT:QUES:COND?")) {
        int cond = !on || ovp_trip || ocp_trip ? 0 : out_v() < v ? 1 : 2;
        snprintf(r, sizeof r, "%d", cond);
        reply(r, 2);
    }
    else if (IS("VOLT")) { if (x < 0 || x > 1.03 * (hi_range ? models[mdl].vhi : models[mdl].vlo)) push_error(-222); else v = x; }
    else if (IS("CURR")) { if (x < 0 || x > 1.03 * (hi_range ? models[mdl].ihi : models[mdl].ilo)) push_error(-222); else i = x; }
    else if (IS("OUTP")) on = flag;
    else if (IS("VOLT:RANG")) {
        hi_range = !strcasecmp(arg, models[mdl].hi) || !strcasecmp(arg, "HIGH");
        v = fmin(v, hi_range ? models[mdl].vhi : models[mdl].vlo);
        i = fmin(i, hi_range ? models[mdl].ihi : models[mdl].ilo);
    }
    else if (IS("VOLT:PROT")) ovp = x;
    else if (IS("CURR:PROT")) ocp = x;
    else if (IS("VOLT:PROT:STAT")) ovp_on = flag;
    else if (IS("CURR:PROT:STAT")) ocp_on = flag;
    else if (IS("VOLT:PROT:CLE")) ovp_trip = 0;
    else if (IS("CURR:PROT:CLE")) ocp_trip = 0;
    else if (IS("*SAV")) { int n = (int)x; if (n >= 1 && n <= 3) { mem[n].v = v; mem[n].i = i; mem[n].ovp = ovp; mem[n].ocp = ocp; mem[n].on = on; mem[n].hi = hi_range; } else push_error(-222); }
    else if (IS("*RCL")) { int n = (int)x; if (n >= 1 && n <= 3) { v = mem[n].v; i = mem[n].i; ovp = mem[n].ovp; ocp = mem[n].ocp; on = mem[n].on; hi_range = mem[n].hi; } else push_error(-222); }
    else push_error(-113);
    if (logfile)
        fflush(logfile);
}

int main(int argc, char **argv)
{
    int k;
    struct termios t;
    for (k = 1; k < argc; k++) {
        if (!strcmp(argv[k], "--model") && k + 1 < argc) {
            const char *name = argv[++k];
            for (mdl = 0; mdl < 4 && strcasecmp(name, models[mdl].name); mdl++)
                ;
            if (mdl == 4) {
                fprintf(stderr, "unknown model %s\n", name);
                return 2;
            }
        } else if (!strcmp(argv[k], "--meas-ms") && k + 1 < argc)
            meas_ms = atof(argv[++k]);
        else if (!strcmp(argv[k], "--log") && k + 1 < argc)
            logfile = fopen(argv[++k], "w");
    }
    fd = posix_openpt(O_RDWR | O_NOCTTY);
    if (fd < 0 || grantpt(fd) || unlockpt(fd)) {
        perror("pty");
        return 1;
    }
    tcgetattr(fd, &t);
    cfmakeraw(&t);
    tcsetattr(fd, TCSANOW, &t);
    for (k = 1; k <= 3; k++) {
        mem[k].v = 0;
        mem[k].i = 7;
        mem[k].ovp = 32;
        mem[k].ocp = 7.5;
    }
    printf("%s\n", ptsname(fd));
    fflush(stdout);
    for (;;) {
        char *nl;
        pump(1);
        while ((nl = memchr(inbuf, '\n', inlen))) {
            char cmd[256];
            size_t n = (size_t)(nl - inbuf);
            snprintf(cmd, sizeof cmd, "%.*s", (int)n, inbuf);
            if (n && cmd[n - 1] == '\r')
                cmd[n - 1] = 0;
            memmove(inbuf, nl + 1, inlen - n - 1);
            inlen -= n + 1;
            handle(cmd);
        }
    }
}
