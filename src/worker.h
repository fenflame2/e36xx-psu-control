/* Serial link thread. The GUI never waits on the supply: it queues a
 * command and returns at once, and the thread sends it before its next
 * readback query. */
#ifndef WORKER_H
#define WORKER_H

#include <pthread.h>
#include "psu.h"

#define QUEUE_MAX 32

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    pthread_t thread;
    int wake[2];                 /* the thread writes a byte here after every update */
    const psu_model *model;
    const char *port;
    double command_delay;

    /* GUI -> thread */
    psu_action queue[QUEUE_MAX];
    unsigned queue_seq[QUEUE_MAX];
    int queue_len;
    unsigned next_seq;
    int stop;

    /* thread -> GUI */
    psu_state state;
    int ready;                   /* first full readback done */
    int lost;
    char lost_msg[PSU_ERR];
    char warning[PSU_ERR];
    unsigned warning_count;
    unsigned acked;              /* highest command sequence finished */
    unsigned cycles;             /* completed measurement cycles */
    double command_ms;           /* last command round trip, ms */
    double cycle_ms;             /* last measurement cycle, ms */
    int finished;
} worker;

int worker_start(worker *w, const psu_model *model, const char *port, double command_delay);
/* Queue a command; repeated knob values for the same setting coalesce. Returns its sequence. */
unsigned worker_send(worker *w, psu_key key, double value);
void worker_stop(worker *w);

#endif
