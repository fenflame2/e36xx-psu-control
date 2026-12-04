/* psu-control: X11 front panels and command line for the Agilent/Keysight
 * E3631A, E3632A, E3640A and E3644A bench supplies.
 *
 * One program serves every model. It is started by model name, either as a
 * link named after the model (e3632a, e3631a, e3640a, e3644a) or as
 * "psu-control MODEL ...". The options match the earlier per-model tools:
 *
 *   e3632a [--demo | --port DEV]                    X11 front panel
 *   e3632a [--demo | --port DEV] --status           one readback
 *   e3632a [--demo | --port DEV] --set CONTROL VALUE   one command, prints ACK or NAK
 *   e3631a ... [--rail P6V|P25V|N25V]               E3631A rail for --status/--set
 */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "panel.h"
#include "psu.h"

static const char *prog = "psu-control";
static const psu_model *M;

static void controls(char *out, size_t size)
{
    if (M->triple)
        snprintf(out, size, "voltage V, current A (both need --rail), output on/off or track on/off");
    else
        snprintf(out, size, "voltage, current, output, range, ovp%s", M->has_ocp ? " or ocp" : "");
}

static void usage(FILE *f)
{
    char c[128];
    controls(c, sizeof c);
    fprintf(f,
        "usage: %s [-h] [--port PORT | --demo] [--status] [--set CONTROL VALUE]%s\n"
        "              [--version] [--command-delay SECONDS] [--startup-delay SECONDS]\n"
        "\n"
        "%s bench supply panel\n"
        "\n"
        "options:\n"
        "  -h, --help            show this help message and exit\n"
        "  --port PORT           live %s serial device\n"
        "  --demo                offline simulator (default)\n"
        "  --status              print a single snapshot without X\n"
        "  --set CONTROL VALUE   headless control: %s\n",
        prog, M->triple ? " [--rail RAIL]" : "", M->name, M->name, c);
    if (M->triple)
        fprintf(f, "  --rail {P6V,P25V,N25V}\n"
                   "                        select a rail for --status or --set\n");
    fprintf(f,
        "  --version             show program's version number and exit\n"
        "  --command-delay SECONDS\n"
        "                        gap before each command (default: 0.05; slow fallback: 0.5)\n"
        "  --startup-delay SECONDS\n"
        "                        gap before each of the first three commands (default: 0.5)\n"
        "\n"
        "Without --status or --set the X11 front panel opens.\n"
        "Examples:\n");
    if (M->triple)
        fprintf(f,
            "  %s --port /dev/ttyUSB0 --rail N25V --set voltage -12\n"
            "  %s --port /dev/ttyUSB0 --rail N25V --set current 0.5\n"
            "  %s --port /dev/ttyUSB0 --set track on\n"
            "  %s --port /dev/ttyUSB0 --set output on\n"
            "  %s --port /dev/ttyUSB0 --status\n", prog, prog, prog, prog, prog);
    else
        fprintf(f,
            "  %s --port /dev/ttyUSB0 --set range %s\n"
            "  %s --port /dev/ttyUSB0 --set voltage %g\n"
            "  %s --port /dev/ttyUSB0 --set output on\n"
            "  %s --port /dev/ttyUSB0 --status\n",
            prog, M->ranges[1].name, prog, M->ranges[0].vmax / 2, prog, prog);
}

static void models_usage(FILE *f)
{
    int n;
    fprintf(f, "usage: psu-control MODEL [options]    (or run the model's own link, e.g. ./e3632a)\n"
               "models:");
    for (n = 0; n < NMODELS; n++)
        fprintf(f, " %s", MODELS[n].command);
    fprintf(f, "\nRun \"psu-control MODEL --help\" for that model's options.\n");
}

static void arg_error(const char *fmt, const char *detail)
{
    usage(stderr);
    fprintf(stderr, "%s: error: ", prog);
    fprintf(stderr, fmt, detail);
    fputc('\n', stderr);
    exit(2);
}

static int parse_number(const char *text, double *out)
{
    char *end;
    errno = 0;
    *out = strtod(text, &end);
    return end != text && !*end && !errno && isfinite(*out);
}

static void print_status(const char *port, const psu_state *s)
{
    printf("%s  %s\n", M->name, port ? port : "demo");
    if (M->triple)
        printf("Selected  %s (%s)\n", RAIL_LABEL[s->rail], RAIL_NAME[s->rail]);
    else
        printf("Range     %s (%s)\n", M->ranges[s->range].name, M->ranges[s->range].label);
    printf("Set       %.3f V   %.3f A\n", s->v, s->i);
    printf("Measured  %.3f V   %.3f A   %s\n", s->mv, s->mi, s->mode);
    printf("%s %s\n", M->triple ? "Outputs  " : "Output   ", s->on ? "ON" : "OFF");
    if (M->triple) {
        printf("Tracking  %s\n", s->track ? "ON" : "OFF");
        return;
    }
    printf("OVP       %.3f V   %s%s\n", s->ovp, s->ovp_on ? "ON" : "OFF", s->ovp_trip ? "   TRIPPED" : "");
    if (M->has_ocp)
        printf("OCP       %.3f A   %s%s\n", s->ocp, s->ocp_on ? "ON" : "OFF", s->ocp_trip ? "   TRIPPED" : "");
}

/* Builds the action for --set. Returns 0, or 1 with a message in err. */
static int parse_set(const char *name, const char *raw, int rail, psu_action *act, char *ack, char *err)
{
    double value, lo, hi;
    int onoff = !strcmp(raw, "on") || !strcmp(raw, "off");
    if (!strcmp(name, "voltage") || !strcmp(name, "current")) {
        int amps = name[0] == 'c';
        if (M->triple) {
            if (rail < 0) {
                snprintf(err, PSU_ERR, "Voltage/current requires --rail. Output and track are global and take on/off without --rail.");
                return 1;
            }
            rail_bounds(rail, amps, &lo, &hi);
        } else {
            /* No range query first: the supply itself rejects a value above
               the present range, and that rejection comes back as a NAK. */
            lo = 0;
            hi = amps ? fmax(M->ranges[0].imax, M->ranges[1].imax)
                      : fmax(M->ranges[0].vmax, M->ranges[1].vmax);
        }
        if (!parse_number(raw, &value) || value < lo || value > hi) {
            snprintf(err, PSU_ERR, "Allowed %s: %g to %g", name, lo, hi);
            return 1;
        }
        act->key = amps ? K_CURR : K_VOLT;
        act->value = value;
        if (M->triple)
            snprintf(ack, 96, "%s %g %s on %s", name, value, amps ? "A" : "V", RAIL_NAME[rail]);
        else
            snprintf(ack, 96, "%s %g %s", name, value, amps ? "A" : "V");
        return 0;
    }
    if (M->triple && rail >= 0) {
        snprintf(err, PSU_ERR, "Output and track are global and take on/off without --rail.");
        return 1;
    }
    if (!strcmp(name, "output") && onoff) {
        act->key = K_OUTPUT;
        act->value = !strcmp(raw, "on");
        snprintf(ack, 96, "output %s", raw);
        return 0;
    }
    if (M->triple && !strcmp(name, "track") && onoff) {
        act->key = K_TRACK;
        act->value = !strcmp(raw, "on");
        snprintf(ack, 96, "track %s", raw);
        return 0;
    }
    if (!M->triple && (!strcmp(name, "ovp") || (M->has_ocp && !strcmp(name, "ocp")))) {
        int ovp = name[1] == 'v';
        lo = ovp ? M->ovp_min : M->ocp_min;
        hi = ovp ? M->ovp_max : M->ocp_max;
        if (!parse_number(raw, &value) || value < lo || value > hi) {
            snprintf(err, PSU_ERR, "Allowed %s: %g to %g", name, lo, hi);
            return 1;
        }
        act->key = ovp ? K_OVP : K_OCP;
        act->value = value;
        snprintf(ack, 96, "%s %g %s", name, value, ovp ? "V" : "A");
        return 0;
    }
    if (!M->triple && !strcmp(name, "range") && psu_range_index(M, raw) >= 0) {
        act->key = K_RANGE;
        act->value = psu_range_index(M, raw);
        snprintf(ack, 96, "range %s", M->ranges[(int)act->value].name);
        return 0;
    }
    if (M->triple)
        snprintf(err, PSU_ERR, "Expected voltage V or current A with --rail, or output/track on/off");
    else
        snprintf(err, PSU_ERR, "Expected voltage V, current A, ovp V,%s output on/off or range %s/%s",
                 M->has_ocp ? " ocp A," : "", M->ranges[0].name, M->ranges[1].name);
    return 1;
}

static int run_cli(const char *port, int status, const char *name, const char *raw, int rail, double delay)
{
    char err[PSU_ERR] = "", ack[96] = "";
    psu_device dev;
    psu_action act;
    int rc;

    if (name && parse_set(name, raw, rail, &act, ack, err)) {
        fprintf(stderr, "NAK %s\n", err);
        return 1;
    }
    if (psu_open(&dev, M, port, delay, err)) {
        fprintf(stderr, "%s\n", err);
        return 1;
    }
    if (rail >= 0) {
        psu_action select = {K_RAIL, rail};
        rc = psu_do(&dev, &select, err);
        if (rc == E_LOST)
            goto lost;
        if (rc == E_REJECTED)
            goto rejected;
    }
    if (name) {
        switch (psu_do(&dev, &act, err)) {
        case E_OK:
            printf("ACK %s%s\n", ack, port ? "" : " (demo)");
            break;
        case E_WARN:
            printf("ACK %s\n", ack);
            fprintf(stderr, "note: %s\n", err);
            break;
        case E_REJECTED:
            goto rejected;
        default:
            goto lost;
        }
    } else if (status) {
        psu_state s;
        if (psu_read_all(&dev, &s, err))
            goto lost;
        print_status(port, &s);
    }
    if (psu_close(&dev, err)) {
        fprintf(stderr, "%s\n", err);
        return 1;
    }
    return 0;
rejected:
    fprintf(stderr, "NAK %s\n", err);
    psu_close(&dev, err);
    return 1;
lost:
    fprintf(stderr, "%s\n", err);
    psu_close(&dev, err);
    return 1;
}

int main(int argc, char **argv)
{
    const char *port = NULL, *set_name = NULL, *set_value = NULL, *base;
    int demo = 0, status = 0, rail = -1, n, first = 1;
    double delay = DEFAULT_COMMAND_DELAY;

    base = argv[0] ? (strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0]) : "psu-control";
    M = model_find(base);
    if (M) {
        prog = base;
    } else if (argc > 1 && model_find(argv[1])) {
        M = model_find(argv[1]);
        prog = M->command;
        first = 2;
    } else {
        if (argc > 1 && !strcmp(argv[1], "--version")) {
            printf("psu-control %s\n", VERSION);
            return 0;
        }
        models_usage(argc > 1 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) ? stdout : stderr);
        return argc > 1 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) ? 0 : 2;
    }

    for (n = first; n < argc; n++) {
        const char *a = argv[n], *val = NULL;
        char opt[32];
        const char *eq = strchr(a, '=');
        if (strncmp(a, "--", 2) == 0 && eq && (size_t)(eq - a) < sizeof opt) {
            snprintf(opt, sizeof opt, "%.*s", (int)(eq - a), a);
            val = eq + 1;
            a = opt;
        }
#define VALUE(name) do { if (!val && ++n >= argc) arg_error("argument " name ": expected one argument%s", ""); \
                         if (!val) val = argv[n]; } while (0)
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage(stdout);
            return 0;
        } else if (!strcmp(a, "--version")) {
            printf("%s %s\n", prog, VERSION);
            return 0;
        } else if (!strcmp(a, "--port")) {
            VALUE("--port");
            port = val;
            if (demo)
                arg_error("argument --port: not allowed with argument --demo%s", "");
        } else if (!strcmp(a, "--demo")) {
            demo = 1;
            if (port)
                arg_error("argument --demo: not allowed with argument --port%s", "");
        } else if (!strcmp(a, "--status")) {
            status = 1;
        } else if (!strcmp(a, "--set")) {
            if (val || n + 2 >= argc)
                arg_error("argument --set: expected 2 arguments%s", "");
            set_name = argv[++n];
            set_value = argv[++n];
        } else if (M->triple && !strcmp(a, "--rail")) {
            VALUE("--rail");
            rail = rail_index(val);
            if (rail < 0)
                arg_error("argument --rail: invalid choice: '%s' (choose from 'P6V', 'P25V', 'N25V')", val);
        } else if (!strcmp(a, "--command-delay") || !strcmp(a, "--startup-delay")) {
            int startup = a[2] == 's';
            double *target = startup ? &psu_startup_delay : &delay;
            VALUE("--command-delay");
            if (!parse_number(val, target))
                arg_error("invalid delay value: '%s'", val);
            if (*target < 0 || *target > 2)
                arg_error("delays must be between 0 and 2 seconds%s", "");
        } else {
            arg_error("unrecognized arguments: %s", argv[n]);
        }
#undef VALUE
    }
    if (rail >= 0 && !status && !set_name)
        arg_error("Use --rail with --status or --set%s", "");
    if (status || set_name)
        return run_cli(port, status, set_name, set_value, rail, delay);
    return run_panel(M, port, delay);
}
