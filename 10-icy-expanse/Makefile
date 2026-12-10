CC      ?= cc
# -O1 runs programs as fast as -O2 does here, and builds in two thirds of the time.
CFLAGS  ?= -O1 -std=c11 -Wall -Wextra
LLVM    ?= /opt/homebrew/opt/llvm/bin
WASMCC  ?= $(LLVM)/clang
LLD     ?= /opt/homebrew/opt/lld/bin

SRC = src/joop.c

all: build/joop

# The prelude (JOOP source: Array, Hash, Set, ...) is embedded in the interpreter.
build/prelude.h: src/prelude.joop | build
	cd src && xxd -i prelude.joop > ../$@

build/joop: $(SRC) src/main.c src/joop.h src/diagram.c build/prelude.h | build
	$(CC) $(CFLAGS) -Ibuild -o $@ $(SRC) src/main.c

# Freestanding wasm: needs only clang with the wasm32 target + wasm-ld (lld).
build/joop.wasm: $(SRC) src/wasm.c src/joop.h src/diagram.c build/prelude.h | build
	PATH="$(LLD):$$PATH" $(WASMCC) --target=wasm32 -O2 -std=c11 -nostdlib -ffreestanding -Ibuild \
	  -Wl,--no-entry -Wl,--strip-all -o $@ $(SRC) src/wasm.c

wasm: build/joop.wasm

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all wasm clean
