# SPDX-License-Identifier: GPL-2.0-or-later

CC      ?= gcc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -DUSE_UCI=0
LDFLAGS ?=
LIBS    ?=

SRCS := pdu.c disc.c link.c status.c \
	oui/util.c oui/ctc.c oui/tk.c oui/kt.c oui/pmc.c oui/dasan.c \
	oui/gcom.c oui/cortina.c \
	drv.c cfg.c main.c
OBJS := $(SRCS:.c=.o)

.PHONY: all clean
all: oamd

oamd: $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(LIBS)

%.o: %.c
	$(CC) $(CFLAGS) -I. -c -o $@ $<

clean:
	rm -f $(OBJS) oamd
