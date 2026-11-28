CC = gcc
CFLAGS = -Wall -Wextra -pthread -O2
LDFLAGS = -pthread -lrt

all: scheduler logger report

scheduler: src/scheduler.c src/common.h
	$(CC) $(CFLAGS) -o scheduler src/scheduler.c $(LDFLAGS)

logger: src/logger.c
	$(CC) $(CFLAGS) -o logger src/logger.c

report: src/report.c src/common.h
	$(CC) $(CFLAGS) -o report src/report.c $(LDFLAGS)

clean:
	rm -f scheduler logger report schedule.log

.PHONY: all clean
