#define _DEFAULT_SOURCE
#include "worker.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Measured values and the regulation/status condition are read every
 * cycle. The remaining settings cannot change from the front panel while
 * the supply is in remote, so one of them is refreshed per cycle as a
 * consistency check, and each is re-read straight after a command that
 * affects it. */
static const psu_item FAST[] = {R_MEAS_V, R_MEAS_I, R_COND};
static const psu_item SLOW_ALL[] = {R_OUTPUT, R_OVP_TRIP, R_OCP_TRIP, R_TRACK, R_VOLT, R_CURR,
                                    R_OUTPUT, R_OVP_TRIP, R_OCP_TRIP, R_RAIL, R_RANGE, R_OVP,
                                    R_OVP_ON, R_OCP, R_OCP_ON};

static void notify(worker *w)
{
    char b = 1;
    ssize_t rc = write(w->wake[1], &b, 1);
    (void)rc;
}

static void publish(worker *w, const psu_state *s)
{
    pthread_mutex_lock(&w->mu);
    w->state = *s;
    pthread_mutex_unlock(&w->mu);
    notify(w);
}

static int read_items(worker *w, psu_device *d, psu_state *s, const psu_item *items, int n, char *err)
{
    int k;
    for (k = 0; k < n; k++)
        if (psu_read(d, items[k], s, err))
            return -1;
    (void)w;
    return 0;
}

/* Run every queued command. Returns -1 if the link is lost. */
static int serve(worker *w, psu_device *d, psu_state *s, char *err)
{
    for (;;) {
        psu_action a;
        unsigned seq;
        int rc, k;
        double t0;
        static const psu_item after_range[] = {R_RANGE, R_VOLT, R_CURR};
        static const psu_item after_clear[] = {R_OUTPUT, R_OVP_TRIP, R_OCP_TRIP};
        static const psu_item after_rail[] = {R_VOLT, R_CURR};
        static const psu_item settings[] = {R_RAIL, R_VOLT, R_CURR, R_RANGE, R_OUTPUT, R_TRACK,
                                            R_OVP, R_OVP_ON, R_OVP_TRIP, R_OCP, R_OCP_ON,
                                            R_OCP_TRIP};

        pthread_mutex_lock(&w->mu);
        if (!w->queue_len || w->stop) {
            pthread_mutex_unlock(&w->mu);
            return 0;
        }
        a = w->queue[0];
        seq = w->queue_seq[0];
        for (k = 1; k < w->queue_len; k++) {
            w->queue[k - 1] = w->queue[k];
            w->queue_seq[k - 1] = w->queue_seq[k];
        }
        w->queue_len--;
        pthread_mutex_unlock(&w->mu);

        t0 = psu_now();
        rc = psu_do(d, &a, err);
        if (rc == E_LOST)
            return -1;
        if (rc == E_OK || rc == E_WARN) {
            switch (a.key) {
            case K_VOLT: s->v = a.value; break;
            case K_CURR: s->i = a.value; break;
            case K_OUTPUT: s->on = a.value != 0; break;
            case K_OVP: s->ovp = a.value; break;
            case K_OVP_ON: s->ovp_on = a.value != 0; break;
            case K_OCP: s->ocp = a.value; break;
            case K_OCP_ON: s->ocp_on = a.value != 0; break;
            case K_RAIL: s->rail = (int)a.value; break;
            case K_TRACK: s->track = a.value != 0; break;
            default: break;
            }
        }
        pthread_mutex_lock(&w->mu);
        w->command_ms = (psu_now() - t0) * 1000;
        if (rc == E_REJECTED || rc == E_WARN) {
            snprintf(w->warning, sizeof w->warning, "%s", err);
            w->warning_count++;
        }
        pthread_mutex_unlock(&w->mu);
        /* Re-read only what the command can have changed. */
        if (a.key == K_RANGE) {
            if (read_items(w, d, s, after_range, 3, err))
                return -1;
        } else if (a.key == K_OVP_CLEAR || a.key == K_OCP_CLEAR) {
            if (read_items(w, d, s, after_clear, 3, err))
                return -1;
        } else if (a.key == K_RAIL || a.key == K_TRACK) {
            if (read_items(w, d, s, after_rail, 2, err))
                return -1;
        } else if (a.key == K_RECALL || rc == E_REJECTED) {
            if (read_items(w, d, s, settings, 12, err))
                return -1;
        }
        psu_mode(s);
        pthread_mutex_lock(&w->mu);
        w->state = *s;
        w->acked = seq;
        pthread_mutex_unlock(&w->mu);
        notify(w);
    }
}

static void *run(void *arg)
{
    worker *w = arg;
    char err[PSU_ERR] = "";
    psu_device dev;
    psu_state s;
    int slow = 0, opened = 0, nslow = 0;
    psu_item SLOW[sizeof SLOW_ALL / sizeof SLOW_ALL[0]];
    unsigned j;

    for (j = 0; j < sizeof SLOW_ALL / sizeof SLOW_ALL[0]; j++)
        if (psu_supports(w->model, SLOW_ALL[j]))
            SLOW[nslow++] = SLOW_ALL[j];

    if (psu_open(&dev, w->model, w->port, w->command_delay, err))
        goto lost;
    opened = 1;
    if (psu_read_all(&dev, &s, err))
        goto lost;
    pthread_mutex_lock(&w->mu);
    w->state = s;
    w->ready = 1;
    pthread_mutex_unlock(&w->mu);
    notify(w);

    for (;;) {
        unsigned k;
        double t0 = psu_now();
        for (k = 0; k <= sizeof FAST / sizeof FAST[0]; k++) {
            psu_item item = k < sizeof FAST / sizeof FAST[0] ? FAST[k] : SLOW[slow];
            if (serve(w, &dev, &s, err))
                goto lost;
            pthread_mutex_lock(&w->mu);
            if (w->stop) {
                pthread_mutex_unlock(&w->mu);
                goto done;
            }
            pthread_mutex_unlock(&w->mu);
            if (psu_read(&dev, item, &s, err))
                goto lost;
            publish(w, &s);
        }
        slow = (slow + 1) % nslow;
        pthread_mutex_lock(&w->mu);
        w->cycles++;
        w->cycle_ms = (psu_now() - t0) * 1000;
        /* The demo has no link to pace it; live cycles run back to back. A
           queued command ends the wait at once. */
        if (!dev.live && !w->stop && !w->queue_len) {
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_nsec += 100000000L;
            if (until.tv_nsec >= 1000000000L) {
                until.tv_sec++;
                until.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&w->cv, &w->mu, &until);
        }
        pthread_mutex_unlock(&w->mu);
        notify(w);
    }

lost:
    pthread_mutex_lock(&w->mu);
    w->lost = 1;
    snprintf(w->lost_msg, sizeof w->lost_msg, "%s", err);
    pthread_mutex_unlock(&w->mu);
done:
    if (opened && psu_close(&dev, err)) {
        pthread_mutex_lock(&w->mu);
        w->lost = 1;
        snprintf(w->lost_msg, sizeof w->lost_msg, "%s", err);
        pthread_mutex_unlock(&w->mu);
    }
    pthread_mutex_lock(&w->mu);
    w->finished = 1;
    pthread_mutex_unlock(&w->mu);
    notify(w);
    return NULL;
}

int worker_start(worker *w, const psu_model *model, const char *port, double command_delay)
{
    memset(w, 0, sizeof *w);
    w->model = model;
    w->port = port;
    w->command_delay = command_delay;
    w->next_seq = 1;
    if (pipe(w->wake))
        return -1;
    fcntl(w->wake[0], F_SETFL, O_NONBLOCK);
    fcntl(w->wake[1], F_SETFL, O_NONBLOCK);
    pthread_mutex_init(&w->mu, NULL);
    pthread_cond_init(&w->cv, NULL);
    return pthread_create(&w->thread, NULL, run, w);
}

unsigned worker_send(worker *w, psu_key key, double value)
{
    unsigned seq;
    int last;
    pthread_mutex_lock(&w->mu);
    seq = w->next_seq++;
    last = w->queue_len - 1;
    if (last >= 0 && w->queue[last].key == key &&
        (key == K_VOLT || key == K_CURR || key == K_OVP || key == K_OCP || key == K_LOAD)) {
        /* A newer knob value replaces one that has not been sent yet. */
        w->queue[last].value = value;
        w->queue_seq[last] = seq;
    } else if (w->queue_len < QUEUE_MAX) {
        w->queue[w->queue_len].key = key;
        w->queue[w->queue_len].value = value;
        w->queue_seq[w->queue_len++] = seq;
    } else {
        seq = 0;
    }
    pthread_cond_signal(&w->cv);
    pthread_mutex_unlock(&w->mu);
    return seq;
}

void worker_stop(worker *w)
{
    pthread_mutex_lock(&w->mu);
    w->stop = 1;
    pthread_cond_signal(&w->cv);
    pthread_mutex_unlock(&w->mu);
    pthread_join(w->thread, NULL);
}
