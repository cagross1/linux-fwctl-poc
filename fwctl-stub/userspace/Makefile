# SPDX-License-Identifier: GPL-2.0
CC      ?= gcc
CFLAGS  += -Wall -Wextra -O2 -I../include

all: fwctl_tool

fwctl_tool: fwctl_tool.c fwctl_tool.h ../include/fwctl_stub_uapi.h
	$(CC) $(CFLAGS) fwctl_tool.c -o fwctl_tool

clean:
	rm -f fwctl_tool

.PHONY: all clean
