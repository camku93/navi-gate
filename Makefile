# SPDX-License-Identifier: GPL-3.0-or-later
PREFIX = /usr
CFLAGS += -std=c99 -Wall -Wextra -Wno-format-truncation -O2 $(shell pkg-config --cflags x11 xft xinerama)
LDLIBS += $(shell pkg-config --libs x11 xft xinerama)

navi-gate: navi-gate.c config.h
	$(CC) $(CFLAGS) -o $@ navi-gate.c $(LDFLAGS) $(LDLIBS)

clean:
	rm -f navi-gate

.PHONY: clean
