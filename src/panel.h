#ifndef PANEL_H
#define PANEL_H

#include "psu.h"

/* Opens the X11 front panel for one supply. port NULL runs the offline demo. */
int run_panel(const psu_model *model, const char *port, double command_delay);

#endif
