CC      ?= cc
CFLAGS  ?= -O2 -std=c11 -Wall -Wextra
LLVM    ?= /opt/homebrew/opt/llvm/bin
WASMCC  ?= $(LLVM)/clang
LLD     ?= /opt/homebrew/opt/lld/bin

SRC = src/jacket.c

all: build/jacket

# The prelude (Jacket source: let, cond, map, ...) is embedded in the interpreter.
build/prelude.h: src/prelude.jkt | build
	cd src && xxd -i prelude.jkt > ../$@

build/jacket: $(SRC) src/main.c src/jacket.h build/prelude.h | build
	$(CC) $(CFLAGS) -Ibuild -o $@ $(SRC) src/main.c

# Freestanding wasm: needs only clang with the wasm32 target + wasm-ld (lld).
build/jacket.wasm: $(SRC) src/wasm.c src/jacket.h build/prelude.h | build
	PATH="$(LLD):$$PATH" $(WASMCC) --target=wasm32 -O2 -std=c11 -nostdlib -ffreestanding -Ibuild \
	  -Wl,--no-entry -Wl,--strip-all -o $@ $(SRC) src/wasm.c

wasm: build/jacket.wasm

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all wasm clean
