# SPDX-License-Identifier: GPL-2.0
# Makefile for fwctl selftests

CFLAGS += -Wall -Wextra -O2 -pthread
CFLAGS += -I$(top_srcdir)/include/uapi

TEST_GEN_PROGS = test_fwctl_ieth

include ../lib.mk

test_fwctl_ieth: test_fwctl_ieth.c
	$(CC) $(CFLAGS) $< -o $@ -pthread
