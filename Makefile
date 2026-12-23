# Build psu-control on RHEL 8.
# Needs: sudo dnf install gcc make libX11-devel libXft-devel
#
#   make         build ./psu-control and the links e3631a e3632a e3640a e3644a
#   make clean   remove what make built

CC     = gcc
CFLAGS = -O2 -std=gnu99 -I/usr/include/freetype2
LIBS   = -lXft -lXrender -lX11 -lpthread -lm
SRC    = src/main.c src/serial.c src/psu.c src/worker.c src/panel.c

psu-control: $(SRC) src/*.h
	$(CC) $(CFLAGS) -o psu-control $(SRC) $(LIBS)
	for m in e3631a e3632a e3640a e3644a; do ln -sf psu-control $$m; done

clean:
	rm -f psu-control e3631a e3632a e3640a e3644a

.PHONY: clean
