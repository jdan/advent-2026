CC      ?= cc
# -O1 runs programs as fast as -O2 does here, and builds in two thirds of the time.
CFLAGS  ?= -O1 -std=c11 -Wall -Wextra
LLVM    ?= /opt/homebrew/opt/llvm/bin
WASMCC  ?= $(LLVM)/clang
LLD     ?= /opt/homebrew/opt/lld/bin

SRC = src/jawk.c

all: build/jawk

# The prelude (Jawk source) is embedded in the interpreter.
build/prelude.h: src/prelude.jawk | build
	cd src && xxd -i prelude.jawk > ../$@

build/jawk: $(SRC) src/main.c src/jawk.h build/prelude.h | build
	$(CC) $(CFLAGS) -Ibuild -o $@ $(SRC) src/main.c

# Freestanding wasm: needs only clang with the wasm32 target + wasm-ld (lld).
build/jawk.wasm: $(SRC) src/wasm.c src/jawk.h build/prelude.h | build
	PATH="$(LLD):$$PATH" $(WASMCC) --target=wasm32 -O2 -std=c11 -nostdlib -ffreestanding -Ibuild \
	  -Wl,--no-entry -Wl,--strip-all -Wl,-z,stack-size=4194304 -o $@ $(SRC) src/wasm.c

wasm: build/jawk.wasm

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all wasm clean
