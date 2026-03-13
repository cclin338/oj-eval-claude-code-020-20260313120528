.PHONY: all clean

all: code

code: main.c buddy.c buddy.h utils.h
	gcc -o code main.c buddy.c -Wall -O2

test: main.c buddy.c buddy.h utils.h
	gcc -o test main.c buddy.c -Wall -O2

clean:
	rm -f code test *.o
