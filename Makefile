CC     ?= gcc
CFLAGS ?= -Wall -Wextra -O2 -std=gnu11

all: server client

server: server.c
	$(CC) $(CFLAGS) -o $@ $<

client: client.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f server client

.PHONY: all clean
