/* Agilent/Keysight E36xx bench supplies: E3631A, E3632A, E3640A, E3644A.
 *
 * These are 1990s RS-232 instruments. Every exchange is one short command,
 * and each query returns exactly one value that is read in full before the
 * next command is sent. No compound or multi-value queries (APPL?,
 * semicolon chains, block transfers) are used.
 */
#ifndef PSU_H
#define PSU_H

#include "serial.h"

#define VERSION "2.0.0"

typedef struct {
    const char *name;    /* SCPI range name */
    const char *label;   /* front key label */
    double vmax, imax;
} psu_range;

typedef struct {
    const char *name;           /* "E3632A" */
    const char *command;        /* "e3632a" */
    const char *description;
    int triple;                 /* E3631A: three rails, tracking */
    int nranges;
    psu_range ranges[2];
    double ovp_min, ovp_max;    /* single-output models */
    int has_ocp;
    double ocp_min, ocp_max;
    int slots;                  /* memories */
    int recall_empty_resets;    /* demo: recalling an unused memory restores reset values */
} psu_model;

extern const psu_model MODELS[];
#define NMODELS 4
const psu_model *model_find(const char *name);   /* "E3632A" or "e3632a" */

/* E3631A rails */
#define NRAILS 3
extern const char *RAIL_NAME[NRAILS];    /* P6V P25V N25V */
extern const char *RAIL_LABEL[NRAILS];   /* +6 V +25 V -25 V */
int rail_index(const char *name);
void rail_bounds(int rail, int current, double *lo, double *hi);

#define DEFAULT_COMMAND_DELAY 0.05
#define DEFAULT_STARTUP_DELAY 0.5
extern double psu_startup_delay;   /* gap before each of the first three commands */

typedef struct {
    double v, i;          /* programmed voltage and current limit (selected rail) */
    double mv, mi;        /* measured voltage and current */
    double ovp, ocp, load;
    int range;            /* index into model ranges */
    int rail;             /* E3631A selected rail */
    int on, ovp_on, ovp_trip, ocp_on, ocp_trip, track;
    long cond;
    char mode[10];        /* CV, CC, UNREG, FAULT, THERMAL, OFF */
} psu_state;

/* One readback each: one short query, one value in the reply. */
typedef enum {
    R_MEAS_V, R_MEAS_I, R_COND,
    R_VOLT, R_CURR, R_RANGE, R_OUTPUT, R_OVP, R_OVP_ON, R_OVP_TRIP,
    R_OCP, R_OCP_ON, R_OCP_TRIP, R_RAIL, R_TRACK, R_COUNT
} psu_item;

typedef enum {
    K_VOLT, K_CURR, K_OUTPUT, K_RANGE, K_OVP, K_OVP_ON, K_OVP_CLEAR,
    K_OCP, K_OCP_ON, K_OCP_CLEAR, K_SAVE, K_RECALL, K_LOAD, K_RAIL, K_TRACK
} psu_key;

typedef struct {
    psu_key key;
    double value;   /* volts, amps, ohms, 0/1, range or rail index, memory slot */
} psu_action;

typedef struct {
    double v, i, ovp, ocp;
    int range, on, ovp_on, ocp_on;
} demo_single;

typedef struct {
    int used, rail, on, track;
    double v[NRAILS], i[NRAILS];
} demo_preset;

typedef struct {
    const psu_model *model;
    int live, remote;
    psu_link link;
    /* single-output demo */
    demo_single set, slot[6];
    int slot_used[6];
    double load;
    int ovp_trip, ocp_trip;
    /* triple demo */
    int rail, on, track;
    double tv[NRAILS], ti[NRAILS], loads[NRAILS];
    demo_preset preset[4];
} psu_device;

#define E_OK 0
#define E_REJECTED 1   /* instrument reported an error; the link is fine */
#define E_WARN 2       /* accepted, with a link warning in err */
#define E_LOST (-1)    /* link failure */

/* port NULL opens the offline demo. */
int psu_open(psu_device *d, const psu_model *m, const char *port, double command_delay, char *err);
int psu_supports(const psu_model *m, psu_item item);
int psu_read(psu_device *d, psu_item item, psu_state *s, char *err);   /* one item */
int psu_read_all(psu_device *d, psu_state *s, char *err);
void psu_mode(psu_state *s);
int psu_do(psu_device *d, const psu_action *a, char *err);
int psu_close(psu_device *d, char *err);
int psu_range_index(const psu_model *m, const char *name);   /* -1 if unknown */

#endif
