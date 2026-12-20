# SPDX-License-Identifier: AGPL-3.0-or-later
# t48-tls: the TLS helper for apps (docs/tls.md). Plain make.
#   make                 for this PC, into build/ (mbedTLS 3.x: the system's, or MBEDTLS=PREFIX from tools/host-mbedtls.sh)
#   make check           its tests, against Python TLS servers with certificates made for them
# Buildroot builds it for the phone (buildroot/package/t48-tls), against the image's mbedTLS.
CC ?= cc
O ?= build
CFLAGS ?= -O2
CFLAGS += -std=gnu99 -Wall -Wextra -Wno-format-truncation -D_GNU_SOURCE
LDLIBS = -lmbedtls -lmbedx509 -lmbedcrypto
ifdef MBEDTLS
CFLAGS += -I$(MBEDTLS)/include
LDLIBS := -L$(MBEDTLS)/lib $(LDLIBS)
endif
LIBT48 ?= ../libt48

all: $(O)/t48-tls

$(O)/t48-tls: t48tls.c
	@mkdir -p $(O)
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

# an app's side, through libt48's t48_tls_connect
$(O)/tlsclient: tests/tlsclient.c $(LIBT48)/src/tls.c $(LIBT48)/include/t48.h
	@mkdir -p $(O)
	$(CC) $(CFLAGS) -I$(LIBT48)/include -o $@ tests/tlsclient.c $(LIBT48)/src/tls.c

# libt48's HTTP and WebSocket clients, plain and through the helper: against the whole libt48, built here
LIBT48_A = $(abspath $(O))/libt48/libt48.a
$(LIBT48_A): $(wildcard $(LIBT48)/src/*.c $(LIBT48)/include/*.h)
	$(MAKE) -C $(LIBT48) CC="$(CC)" O=$(abspath $(O))/libt48 $(LIBT48_A)
$(O)/httptest: tests/httptest.c $(LIBT48_A)
	$(CC) $(CFLAGS) -I$(LIBT48)/include -o $@ tests/httptest.c $(LIBT48_A) -lm

check: $(O)/t48-tls $(O)/tlsclient $(O)/httptest
	sh tests/test_tls.sh $(O)

clean:
	rm -rf $(O)

.PHONY: all check clean
