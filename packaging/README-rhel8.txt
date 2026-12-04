psu-control 2.0.0 for RHEL 8: front panels and command line for the
Agilent/Keysight E3631A, E3632A, E3640A and E3644A over RS-232.
No compiler, packages or root access needed.

Run from this folder, using the link named after your supply:
  ./e3632a --demo                                front panel, simulator
  ./e3632a --port /dev/ttyUSB0                   front panel, live supply
  ./e3632a --port /dev/ttyUSB0 --set voltage 24  one command, prints ACK or NAK
  ./e3632a --port /dev/ttyUSB0 --status          one readback
  ./e3631a --port /dev/ttyUSB0 --rail N25V --set voltage -12
  ./e3640a --help

Serial setup on the supply: RS-232, 9600 baud, no parity (8 data bits), with a
DTR/DSR null-modem cable. Your account needs read/write access to the port
(usually membership of the dialout group).

The front panels use the system's libX11, libXft and libXrender, which RHEL 8
installs with any X desktop.
