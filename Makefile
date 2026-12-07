# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Adam Polkosnik
# Build macmini.audio (AHI driver), mmaudiotest.kmod (boot-time tone test)
# and MACMINI (the AHI audio mode file) for AmigaOS 4 (PowerPC).
#
# Cross-compiling (adtools ppc-amigaos-gcc with the AmigaOS 4 SDK, which
# includes the AHI headers):
#   make CC=ppc-amigaos-gcc
# On AmigaOS 4 itself:
#   make CC=gcc
CC      ?= ppc-amigaos-gcc
CROSS   := $(patsubst %gcc,%,$(CC))
CFLAGS  := -O2 -Wall -std=gnu99 -fno-builtin -ffreestanding -fno-strict-aliasing \
           -fno-asynchronous-unwind-tables -mcpu=powerpc -Isrc $(EXTRA)
# Kickstart module layout: code at 0, relocations kept (-q), no paging (-n)
KMODLD  := -nostartfiles -nostdlib -Wl,-q,-n,-T,kmod.ld
LIBLD   := -nostartfiles -nostdlib
LIBS    := -lgcc
PYTHON  ?= python3

all: build/macmini.audio build/mmaudiotest.kmod build/MACMINI

build/%.o: src/%.c src/hw.h
	@mkdir -p build
	$(CC) $(CFLAGS) -c -o $@ $<

build/macmini.audio: build/driver.o build/hw.o
	$(CC) $(LIBLD) -o $@.debug $^ $(LIBS)
	$(CROSS)strip --strip-debug -o $@ $@.debug

build/mmaudiotest.kmod: build/test.o build/hw.o kmod.ld
	$(CC) $(KMODLD) -o $@.debug build/test.o build/hw.o $(LIBS)
	$(CROSS)objcopy --strip-debug $@.debug $@

build/MACMINI: mkmodes.py
	@mkdir -p build
	$(PYTHON) mkmodes.py $@

clean:
	rm -rf build

.PHONY: all clean
