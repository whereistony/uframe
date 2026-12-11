CC        ?= cc
CFLAGS    := -std=c99 -Wall -Wextra -pedantic -Wshadow -Wconversion -O2 -Iinclude
SANITIZE  := -g -fsanitize=address,undefined -fno-omit-frame-pointer
FUZZ_TIME ?= 30
CLANG     ?= clang
LLVM_SIZE ?= llvm-size

LIB := src/uframe.c include/uframe.h

.PHONY: all test asan valgrind fuzz size-m33 clean

all: test_uframe loopback

test_uframe: tests/test_uframe.c $(LIB)
	$(CC) $(CFLAGS) tests/test_uframe.c src/uframe.c -o $@

loopback: examples/loopback.c $(LIB)
	$(CC) $(CFLAGS) examples/loopback.c src/uframe.c -o $@

# C unit tests + the Python codec checked against the same vectors
test: test_uframe
	./test_uframe
	python3 tools/uframe.py --selftest

# Same tests under AddressSanitizer + UndefinedBehaviorSanitizer
asan: tests/test_uframe.c $(LIB)
	$(CC) $(CFLAGS) $(SANITIZE) tests/test_uframe.c src/uframe.c -o test_uframe-asan
	./test_uframe-asan

valgrind: test_uframe
	valgrind --error-exitcode=1 --leak-check=full ./test_uframe

# Coverage-guided fuzzing with libFuzzer (clang only)
fuzz: fuzz/fuzz_uframe.c $(LIB)
	$(CLANG) -g -O1 -Iinclude -fsanitize=fuzzer,address,undefined \
	    fuzz/fuzz_uframe.c src/uframe.c -o fuzz_uframe
	mkdir -p build/corpus
	./fuzz_uframe -max_total_time=$(FUZZ_TIME) -print_final_stats=1 build/corpus

# Code size for an ARM Cortex-M33 (e.g. NXP MCX N947), compiled freestanding
size-m33: $(LIB)
	mkdir -p build
	$(CLANG) --target=arm-none-eabi -mcpu=cortex-m33 -mthumb -Os -ffreestanding \
	    -std=c99 -Wall -Wextra -Iinclude -c src/uframe.c -o build/uframe-m33.o
	$(LLVM_SIZE) build/uframe-m33.o

clean:
	rm -f test_uframe test_uframe-asan loopback fuzz_uframe
	rm -rf build
