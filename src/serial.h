/* RS-232 transport: 9600 baud, 8 data bits, no parity, 2 stop bits, DTR/DSR. */
#ifndef PSU_SERIAL_H
#define PSU_SERIAL_H

#include <stddef.h>

#define PSU_ERR 256

typedef struct {
    int fd;
    unsigned char buf[4608];
    size_t len;
    double command_delay;      /* seconds slept before every command */
    double startup_delay;      /* minimum gap for the first startup_remaining commands */
    int startup_remaining;
    int modem_lines;           /* 0 only for pseudo-terminal tests */
} psu_link;

double psu_now(void);
void psu_sleep(double seconds);

/* All functions return 0 on success, or -1 with a message in err. */
int link_open(psu_link *link, const char *path, char *err);
void link_close(psu_link *link);
int link_write(psu_link *link, const char *command, char *err);
int link_query(psu_link *link, const char *command, char *reply, size_t size, char *err);
/* Reads one more reply line without sending anything. */
int link_query_next(psu_link *link, char *reply, size_t size, char *err);

#endif
