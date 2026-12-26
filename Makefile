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

# The browser game: games/hollow -> docs/play
game: ondrac
	./ondrac build games/hollow/hollow.ondra --target wasm -o docs/play/hollow.wasm
	cp web/ondra.js docs/play/ondra.js

PREFIX ?= $(HOME)/.local

# Puts ondrac on your PATH: make install (or make install PREFIX=/usr/local)
install: ondrac
	mkdir -p "$(PREFIX)/bin"
	cp ondrac "$(PREFIX)/bin/ondrac"
	@echo "Installed $(PREFIX)/bin/ondrac"
	@case ":$$PATH:" in *":$(PREFIX)/bin:"*) ;; \
	  *) echo "Now add it to your PATH: echo 'export PATH=\"$(PREFIX)/bin:\$$PATH\"' >> ~/.zshrc, then open a new terminal" ;; esac

clean:
	rm -f ondrac hello fib sum_to *.ll

.PHONY: test examples game install clean
