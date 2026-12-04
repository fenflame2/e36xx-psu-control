#define _DEFAULT_SOURCE
#include "serial.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

double psu_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

void psu_sleep(double seconds)
{
    struct timespec ts;
    if (seconds <= 0)
        return;
    ts.tv_sec = (time_t)seconds;
    ts.tv_nsec = (long)((seconds - ts.tv_sec) * 1e9);
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
        ;
}

static int wait_fd(int fd, int for_write, double timeout)
{
    fd_set set;
    struct timeval tv;
    int rc;
    if (timeout < 0)
        timeout = 0;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    tv.tv_sec = (long)timeout;
    tv.tv_usec = (long)((timeout - tv.tv_sec) * 1e6);
    do {
        rc = select(fd + 1, for_write ? NULL : &set, for_write ? &set : NULL, NULL, &tv);
    } while (rc == -1 && errno == EINTR);
    return rc > 0;
}

int link_open(psu_link *link, const char *path, char *err)
{
    struct termios cfg;
    int dtr = TIOCM_DTR;
    const char *pty = getenv("PSU_CONTROL_NO_MODEM_LINES");

    memset(link, 0, sizeof *link);
    link->modem_lines = !(pty && strcmp(pty, "1") == 0);
    link->fd = open(path, O_RDWR | O_NONBLOCK | O_NOCTTY);
    if (link->fd < 0) {
        snprintf(err, PSU_ERR, "%s: %s", path, strerror(errno));
        return -1;
    }
    if (ioctl(link->fd, TIOCEXCL) != 0 || tcgetattr(link->fd, &cfg) != 0) {
        snprintf(err, PSU_ERR, "%s: %s", path, strerror(errno));
        goto fail;
    }
    cfg.c_iflag = 0;
    cfg.c_oflag = 0;
    cfg.c_lflag = 0;
    cfg.c_cflag = CLOCAL | CREAD | CS8 | CSTOPB;
    cfg.c_cc[VMIN] = 0;
    cfg.c_cc[VTIME] = 0;
    cfsetispeed(&cfg, B9600);
    cfsetospeed(&cfg, B9600);
    if (tcsetattr(link->fd, TCSANOW, &cfg) != 0) {
        snprintf(err, PSU_ERR, "%s: %s", path, strerror(errno));
        goto fail;
    }
    if (link->modem_lines && ioctl(link->fd, TIOCMBIS, &dtr) != 0) {
        snprintf(err, PSU_ERR, "%s: cannot assert DTR: %s", path, strerror(errno));
        goto fail;
    }
    tcflush(link->fd, TCIFLUSH);
    return 0;
fail:
    close(link->fd);
    link->fd = -1;
    return -1;
}

void link_close(psu_link *link)
{
    if (link->fd >= 0) {
        ioctl(link->fd, TIOCNXCL);   /* release exclusive use for the next program */
        close(link->fd);
    }
    link->fd = -1;
}

int link_write(psu_link *link, const char *command, char *err)
{
    char data[512];
    size_t left, off = 0;
    double end;
    double delay = link->command_delay;

    if (link->startup_remaining && link->startup_delay > delay)
        delay = link->startup_delay;
    psu_sleep(delay);
    /* Every reply is read in full before the next command, so anything still
       waiting here is stray (a late reply meant for an earlier program). */
    tcflush(link->fd, TCIFLUSH);
    link->len = 0;
    snprintf(data, sizeof data, "%s\n", command);
    left = strlen(data);
    end = psu_now() + 2;
    while (left) {
        int lines = TIOCM_DSR;
        if (link->modem_lines && ioctl(link->fd, TIOCMGET, &lines) != 0) {
            snprintf(err, PSU_ERR, "Cannot read modem lines: %s", strerror(errno));
            return -1;
        }
        if (psu_now() >= end) {
            snprintf(err, PSU_ERR, "Transmit timeout. Check the DTR/DSR null-modem wiring.");
            return -1;
        }
        if (!(lines & TIOCM_DSR)) {
            psu_sleep(.01);
            continue;
        }
        if (wait_fd(link->fd, 1, .05)) {
            ssize_t n = write(link->fd, data + off, left);
            if (n < 0 && errno != EAGAIN && errno != EINTR) {
                snprintf(err, PSU_ERR, "Serial write failed: %s", strerror(errno));
                return -1;
            }
            if (n > 0) {
                off += (size_t)n;
                left -= (size_t)n;
            }
        }
    }
    if (link->startup_remaining)
        link->startup_remaining--;
    return 0;
}

int link_query(psu_link *link, const char *command, char *reply, size_t size, char *err)
{
    if (link_write(link, command, err))
        return -1;
    return link_query_next(link, reply, size, err);
}

int link_query_next(psu_link *link, char *reply, size_t size, char *err)
{
    const char *command = "query";
    double end = psu_now() + 2;
    for (;;) {
        unsigned char *nl = memchr(link->buf, '\n', link->len);
        if (nl) {
            size_t n = (size_t)(nl - link->buf), start = 0, stop = n;
            while (start < stop && (link->buf[start] <= ' '))
                start++;
            while (stop > start && (link->buf[stop - 1] <= ' '))
                stop--;
            if (stop - start >= size)
                stop = start + size - 1;
            memcpy(reply, link->buf + start, stop - start);
            reply[stop - start] = 0;
            memmove(link->buf, nl + 1, link->len - n - 1);
            link->len -= n + 1;
            return 0;
        }
        if (link->len > 4096) {
            snprintf(err, PSU_ERR, "Oversize reply to %s", command);
            return -1;
        }
        if (!wait_fd(link->fd, 0, end - psu_now())) {
            snprintf(err, PSU_ERR, "No complete reply to %s", command);
            return -1;
        }
        {
            ssize_t n = read(link->fd, link->buf + link->len, 512);
            if (n == 0) {
                snprintf(err, PSU_ERR, "Serial link closed");
                return -1;
            }
            if (n < 0) {
                if (errno == EAGAIN || errno == EINTR)
                    continue;
                snprintf(err, PSU_ERR, "Serial read failed: %s", strerror(errno));
                return -1;
            }
            link->len += (size_t)n;
        }
    }
}
