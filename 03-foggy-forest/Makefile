CC      ?= cc
CFLAGS  ?= -O2 -std=c11 -Wall -Wextra
LLVM    ?= /opt/homebrew/opt/llvm/bin
WASMCC  ?= $(LLVM)/clang
LLD     ?= /opt/homebrew/opt/lld/bin

SRC = src/treesc.c

all: build/treesc

# The prelude (TreeScript source) is embedded into the compiler.
build/prelude.h: src/prelude.tree | build
	cd src && xxd -i prelude.tree > ../$@

build/treesc: $(SRC) src/main.c src/ts.h build/prelude.h | build
	$(CC) $(CFLAGS) -Ibuild -o $@ $(SRC) src/main.c

# Freestanding wasm: needs only clang with the wasm32 target + wasm-ld (lld).
build/treesc.wasm: $(SRC) src/wasm.c src/ts.h build/prelude.h | build
	PATH="$(LLD):$$PATH" $(WASMCC) --target=wasm32 -O2 -std=c11 -nostdlib -ffreestanding -Ibuild \
	  -Wl,--no-entry -Wl,--strip-all -o $@ $(SRC) src/wasm.c

wasm: build/treesc.wasm

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all wasm clean
