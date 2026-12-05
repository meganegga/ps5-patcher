PS5_PAYLOAD_SDK ?= /opt/ps5-payload-sdk
CC := $(PS5_PAYLOAD_SDK)/bin/prospero-clang
CFLAGS := -O2 -Wall

all: smart_patcher.elf

smart_patcher.elf: smart_patcher.c
	$(CC) $(CFLAGS) $< -o $@

clean:
	rm -f smart_patcher.elf
