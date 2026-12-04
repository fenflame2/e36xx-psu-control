# psu-control: X11 front panels and command line for E3631A, E3632A, E3640A, E3644A.
#
#   make            build ./psu-control and the model links (e3631a, e3632a, e3640a, e3644a)
#   make test       command-line tests against simulated supplies (no hardware, no X)
#   make rhel8      prebuilt RHEL 8 package (needs zig; runs on glibc 2.17 and newer)
#   make install    install to $(PREFIX)/bin
#
# Build packages: RHEL 8: gcc make libX11-devel libXft-devel
#                 Debian/Ubuntu: build-essential libx11-dev libxft-dev
PREFIX ?= /usr/local
CC ?= gcc
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu99 -Wall -Wextra $(shell pkg-config --cflags xft xrender x11 2>/dev/null || echo -I/usr/include/freetype2)
LDLIBS += $(shell pkg-config --libs xft xrender x11 2>/dev/null || echo -lXft -lXrender -lX11) -lpthread -lm

SRC = src/main.c src/serial.c src/psu.c src/worker.c src/panel.c
OBJ = $(SRC:.c=.o)
MODELS = e3631a e3632a e3640a e3644a

all: psu-control links

psu-control: $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDLIBS)

src/%.o: src/%.c src/*.h
	$(CC) $(CFLAGS) -c -o $@ $<

links: psu-control
	for m in $(MODELS); do ln -sf psu-control $$m; done

tools/fake_psu: tools/fake_psu.c
	$(CC) -O2 -o $@ $< -lm

test: all tools/fake_psu
	sh tests/run_tests.sh

rhel8:
	sh tools/build_rhel8.sh

install: psu-control
	install -D -m 755 psu-control $(DESTDIR)$(PREFIX)/bin/psu-control
	for m in $(MODELS); do ln -sf psu-control $(DESTDIR)$(PREFIX)/bin/$$m; done

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/psu-control
	for m in $(MODELS); do rm -f $(DESTDIR)$(PREFIX)/bin/$$m; done

clean:
	rm -f psu-control $(MODELS) src/*.o tools/fake_psu
	rm -rf dist

.PHONY: all links test rhel8 install uninstall clean
