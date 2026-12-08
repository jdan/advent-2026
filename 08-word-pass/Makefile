CC      ?= cc
CFLAGS  ?= -O2 -std=c11 -Wall -Wextra
LLVM    ?= /opt/homebrew/opt/llvm/bin
WASMCC  ?= $(LLVM)/clang
LLD     ?= /opt/homebrew/opt/lld/bin

SRC = src/jratch.c

all: build/jratch

build/jratch: $(SRC) src/main.c src/jratch.h | build
	$(CC) $(CFLAGS) -o $@ $(SRC) src/main.c

# Freestanding wasm: needs only clang with the wasm32 target + wasm-ld (lld).
build/jratch.wasm: $(SRC) src/wasm.c src/jratch.h | build
	PATH="$(LLD):$$PATH" $(WASMCC) --target=wasm32 -O2 -std=c11 -nostdlib -ffreestanding \
	  -Wl,--no-entry -Wl,--strip-all -o $@ $(SRC) src/wasm.c

wasm: build/jratch.wasm

# The editor: one HTML file with the wasm inside, so it opens from the disk.
build/jratch.html: build/jratch.wasm ide/index.html ide/editor.css ide/core.js ide/editor.js ide/build.mjs part1.jr test.in
	node ide/build.mjs

ide: build/jratch.html

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all wasm ide clean
