CC := gcc
TARGET := besm

SRC := main.c energy_supervisor.c x86_monitor.c cpufreq_governor.c ipc_shared.c
OBJ := $(SRC:.c=.o)
HDRS := common.h ipc_shared.h energy_supervisor.h x86_monitor.h cpufreq_governor.h

CFLAGS := -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -pthread
LDFLAGS := -static -pthread -lrt

.PHONY: all clean install uninstall

all: $(TARGET)

$(TARGET): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDFLAGS)

%.o: %.c $(HDRS)
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJ) $(TARGET)

install: $(TARGET)
	install -Dm755 $(TARGET) $(DESTDIR)/usr/local/sbin/$(TARGET)
	install -Dm644 besm.service $(DESTDIR)/etc/systemd/system/besm.service

uninstall:
	rm -f $(DESTDIR)/usr/local/sbin/$(TARGET)
	rm -f $(DESTDIR)/etc/systemd/system/besm.service
