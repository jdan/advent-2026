CC      ?= cc
CFLAGS  ?= -O2 -std=c11 -Wall -Wextra
LLVM    ?= /opt/homebrew/opt/llvm/bin
WASMCC  ?= $(LLVM)/clang
LLD     ?= /opt/homebrew/opt/lld/bin

SRC = src/jot.c

all: build/jot

build/jot: $(SRC) src/main.c src/jot.h | build
	$(CC) $(CFLAGS) -o $@ $(SRC) src/main.c

# Freestanding wasm: needs only clang with the wasm32 target + wasm-ld (lld).
build/jot.wasm: $(SRC) src/wasm.c src/jot.h | build
	PATH="$(LLD):$$PATH" $(WASMCC) --target=wasm32 -O2 -std=c11 -nostdlib -ffreestanding \
	  -Wl,--no-entry -Wl,--strip-all -o $@ $(SRC) src/wasm.c

wasm: build/jot.wasm

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all wasm clean
