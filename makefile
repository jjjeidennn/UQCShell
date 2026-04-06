CC = gcc
CFLAGS = -Wall -Wextra -pedantic -std=gnu99 -I/local/courses/csse2310/include -g
LDFLAGS = -L/local/courses/csse2310/lib -lcsse2310a3

.PHONY: all
#.DEFAULT_GOAL := all

#all: uqcshell
uqcshell: main.o
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f uqcshell *.o

