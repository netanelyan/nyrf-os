# A program of three files, built a piece at a time: each .c into its .o
# with cc -c, then the objects linked. Touch one file, and make remakes
# only what depends on it.
#
#   cd /usr/src/make-demo && make && ./stats 3 1 4 1 5 9 2 6

CC      = cc
CFLAGS  = -Wall
SRCS    = main.c stats.c format.c
OBJS    = $(SRCS:.c=.o)
PROG    = stats

.PHONY: all clean run

all: $(PROG)

$(PROG): $(OBJS)
	$(CC) -o $@ $^

%.o: %.c stats.h
	$(CC) $(CFLAGS) -c -o $@ $<

run: $(PROG)
	./$(PROG) 3 1 4 1 5 9 2 6

clean:
	rm -f $(PROG) $(OBJS)
	@echo cleaned
