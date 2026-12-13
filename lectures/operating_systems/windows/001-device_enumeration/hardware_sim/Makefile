# Runs anywhere with a C compiler (your Mac, the Pi, the Windows VM with clang/MinGW).
CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -O1

pci_sim: devices.c bus.c enumerator.c sim.h pci_config.h
	$(CC) $(CFLAGS) -o $@ devices.c bus.c enumerator.c

# Always rebuilds, so a binary built on another machine (e.g. Linux) never gets run on your Mac.
run:
	$(CC) $(CFLAGS) -o pci_sim devices.c bus.c enumerator.c && ./pci_sim

clean:
	rm -f pci_sim

.PHONY: run clean
