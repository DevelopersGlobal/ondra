CC = clang
CFLAGS ?= -O2 -std=c11 -Wall -Wextra

ondrac: compiler/ondrac.c
	$(CC) $(CFLAGS) -o ondrac compiler/ondrac.c

test: ondrac
	sh tests/run_tests.sh

examples: ondrac
	./ondrac build examples/hello.ondra -o hello
	./ondrac build examples/fib.ondra -o fib
	./ondrac build examples/sum_to.ondra -o sum_to
	./hello
	./fib
	./sum_to

clean:
	rm -f ondrac hello fib sum_to *.ll

.PHONY: test examples clean
