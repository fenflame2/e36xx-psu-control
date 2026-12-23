# e36xx-psu-control

X11 front panels and a command line for Agilent/Keysight E36xx bench supplies over RS-232:

| Model | Outputs | Ranges | Protection | Memories |
| --- | --- | --- | --- | --- |
| E3631A | +6 V / 5 A, +25 V / 1 A, -25 V / 1 A, with ±25 V tracking | – | – | 1–3 |
| E3632A | one | 15 V / 7 A, 30 V / 4 A | OVP 1–32 V, OCP 0–7.5 A | 1–3 |
| E3640A | one | 8 V / 3 A, 20 V / 1.5 A | OVP 1–22 V | 1–5 |
| E3644A | one | 8 V / 8 A, 20 V / 4 A | OVP 1–22 V | 1–5 |

The whole tool is a single C program, `psu-control`, with one link per model (`e3631a`, `e3632a`, `e3640a`, `e3644a`). It uses only libX11, libXft and libXrender. It has no interpreter or runtime dependencies. The prebuilt RHEL 8 package runs on glibc 2.17 or newer.

![E3632A](docs/e3632a.png)

## Install on RHEL 8 (prebuilt)

Download `psu-control-rhel8.tar.gz`, then:

    cd ~ && tar xzf ~/Downloads/psu-control-rhel8.tar.gz && cd psu-control-rhel8 && ./e3632a --demo

No compiler, packages or root access are needed. To build the package yourself on any newer x86_64 Linux with [Zig](https://ziglang.org/download/) and the X11/Xft development headers installed, run `sh tools/build_rhel8.sh`. The package is written to `dist/psu-control-rhel8.tar.gz`.

## Build from source on RHEL 8

    sudo dnf install gcc make libX11-devel libXft-devel
    make            # ./psu-control plus the model links

The Makefile only builds the program. To run the command-line tests against simulated supplies, build the simulator with `gcc -O2 -o tools/fake_psu tools/fake_psu.c -lm` and then run `sh tests/run_tests.sh`.

## Use

Start the link named after the supply:

    ./e3632a --demo                                   # front panel, simulator
    ./e3632a --port /dev/ttyUSB0                      # front panel, live
    ./e3632a --port /dev/ttyUSB0 --status             # one readback
    ./e3632a --port /dev/ttyUSB0 --set range P30V
    ./e3632a --port /dev/ttyUSB0 --set voltage 24
    ./e3632a --port /dev/ttyUSB0 --set current 2.5
    ./e3632a --port /dev/ttyUSB0 --set ovp 26
    ./e3632a --port /dev/ttyUSB0 --set ocp 3          # E3632A only
    ./e3632a --port /dev/ttyUSB0 --set output on
    ./e3631a --port /dev/ttyUSB0 --rail N25V --set voltage -12
    ./e3631a --port /dev/ttyUSB0 --rail N25V --set current 0.5
    ./e3631a --port /dev/ttyUSB0 --set track on       # global: no --rail
    ./e3631a --port /dev/ttyUSB0 --rail P25V --status

`psu-control MODEL ...` works the same as the model's own link. Run `./MODEL --help` to see each model's controls.

`--set` prints a single line. `ACK ...` (exit code 0) means the supply's own error queue reported `+0,"No error"` after the command. `NAK ...` (exit code 1) carries the supply's error or the allowed range. Bad arguments exit with code 2. Each command opens the port and checks `*IDN?` for the expected model, then sends `SYST:REM` and `*CLS`. It does its one job, then returns the supply to local with `SYST:LOC`. It never sends an output command unless you ask for one.

Timing options are available for every model: `--command-delay` sets the gap before each command (default 0.05 s; 0.5 s is the slow fallback), and `--startup-delay` sets the gap before each of the first three commands (default 0.5 s, the spacing that passed a hardware test). If `--startup-delay 0 --command-delay 0` works without errors on your supply, each `--set` takes about a tenth of a second.

### Front panels

Each panel has the model's keys:
- **Single-output models:** range keys, Over Voltage (and Over Current on the E3632A) with trip level, enable/disable and clear.
- **E3631A:** +6 V / +25 V / -25 V rail keys and Track ±25 V.
- **All models:** Display Limit, Store/Recall, View/Local, a knob (mouse wheel, vertical drag or Up/Down), digit selection (`<` `>` or Left/Right), Set value, Output, CSV log and, in demo mode, Demo load.

Value entry and the protection menus open in the bottom strip of the window. Press Enter to accept or Esc to cancel. In live mode the corner shows the last command's round trip (`cmd`) and the measurement cycle time (`cycle`).

| E3631A | E3640A | E3644A |
| --- | --- | --- |
| ![E3631A](docs/e3631a.png) | ![E3640A](docs/e3640a.png) | ![E3644A](docs/e3644a.png) |

## How it stays responsive on a 9600 baud link

- **Commands jump the poll.** A key or knob change updates the display at once. The command is queued for the link thread, which sends it before its next readback query, so a command waits for at most one query already in flight. Knob steps that queue up while the link is busy are merged, and only the newest value is sent.
- **Only values that can change are polled.** In remote mode the front panel is locked, so setpoints, range and protection settings change only through this program. Each cycle reads the two measurements and the status register. One other setting is re-checked per cycle in rotation. A command re-reads only what it affected.
- **One command, one value.** Every line holds one command, and every query returns one value that is read in full before anything else is sent. That avoids `-410 Query INTERRUPTED`. The program sends no `APPL?`, no semicolon chains and no multi-value queries. On the E3631A each setting is read with its own query.
- **Clean error state.** `*CLS` on connect clears errors left by an earlier session. Stray input is discarded before each command, and a late reply that arrives before `*IDN?` is skipped. After each command the whole error queue is read. A `-410` or `-420` there concerns an earlier query, so it is shown as a note and the command still counts as accepted.

The serial settings follow the supplies' manuals: 9600 baud (the maximum), no parity, 8 data bits, 2 stop bits, and DTR/DSR handshaking with a null-modem cable. The program asserts DTR and waits for DSR before each character.

## Layout

- `src/serial.c` handles the RS-232 transport (termios setup, DTR/DSR, exclusive open, one-line reads with a 2 s timeout).
- `src/psu.c` holds the model table, SCPI commands and the offline demo model.
- `src/worker.c` is the link thread for the panels: the command queue, value merging and the readback rotation.
- `src/panel.c` draws the Xlib/Xft/XRender front panel.
- `src/main.c` dispatches by model and handles the command line.
- `tools/fake_psu.c` is a simulated supply on a pseudo-terminal, used by the tests.
- `tools/build_rhel8.sh` builds the RHEL 8 package with Zig.
- `tests/run_tests.sh` holds the command-line tests.

## Status

Version 2.0.0. The E3632A panel and command line have been run on a physical E3632A under RHEL 8. The E3631A, E3640A and E3644A have so far been tested only against the simulator in `tools/fake_psu.c`.
