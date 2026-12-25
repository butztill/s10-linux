# SPDX-License-Identifier: GPL-2.0-only

CC ?= clang
CFLAGS ?= -O2 -Wall -Wextra -Werror

.PHONY: all clean check

all: s10-mfc-test

s10-mfc-test: s10-mfc-test.c
	$(CC) $(CFLAGS) $< -o $@

check: s10-mfc-test
	./s10-mfc-test

clean:
	rm -f s10-mfc-test
