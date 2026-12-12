CC      ?= cc
CFLAGS  ?= -O1 -std=c11 -Wall -Wextra
LLVM    ?= /opt/homebrew/opt/llvm/bin
WASMCC  ?= $(LLVM)/clang
LLD     ?= /opt/homebrew/opt/lld/bin
ERLC    ?= erlc

all: build/luajc build/luaj.beam

build/luajc: src/luajc.c src/main.c src/luaj.h src/builtins.h | build
	$(CC) $(CFLAGS) -o $@ src/luajc.c src/main.c

# The runtime that compiled programs call.
build/luaj.beam: src/luaj.erl | build
	$(ERLC) -o build $<

# Freestanding wasm: needs only clang with the wasm32 target + wasm-ld (lld).
build/luajc.wasm: src/luajc.c src/wasm.c src/luaj.h src/builtins.h | build
	PATH="$(LLD):$$PATH" $(WASMCC) --target=wasm32 -O2 -std=c11 -nostdlib -ffreestanding \
	  -Wl,--no-entry -Wl,--strip-all -o $@ src/luajc.c src/wasm.c

wasm: build/luajc.wasm build/luaj.beam

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all wasm clean
