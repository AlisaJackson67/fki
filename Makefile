CC = gcc
CFLAGS = -Wall -Wextra -O2

all: tanker_count

tanker_count: main.c lodepng.c lodepng.h
	$(CC) $(CFLAGS) -o tanker_count main.c lodepng.c -lm

clean:
	rm -f tanker_count