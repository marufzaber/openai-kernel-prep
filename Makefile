# Builds every user-space sample. `make test` runs the ones that test themselves.
CC  ?= gcc
CXX ?= g++
SAN ?= -fsanitize=address,undefined
CFLAGS   ?= -O1 -g -Wall -Wextra -pthread $(SAN)
CXXFLAGS ?= -std=c++17 -O1 -g -Wall -Wextra -pthread $(SAN)

C_BINS   := $(patsubst code/c/%.c,build/c/%,$(wildcard code/c/*.c))
CPP_BINS := $(patsubst code/cpp/%.cpp,build/cpp/%,$(wildcard code/cpp/*.cpp))

# Demos print output and need kernel features or privileges; run them by hand.
DEMOS := build/c/psi_monitor build/c/uffd_demo build/c/eventfd_epoll build/c/seccomp_filter
TESTS := $(filter-out $(DEMOS),$(C_BINS) $(CPP_BINS))

all: $(C_BINS) $(CPP_BINS)

build/c/%: code/c/%.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $< -o $@

build/cpp/%: code/cpp/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $< -o $@

test: all
	@fail=0; for t in $(TESTS); do \
		if ./$$t >/dev/null 2>&1; then echo "PASS $$t"; else echo "FAIL $$t"; fail=1; fi; \
	done; exit $$fail

# Race check for the threaded samples, built separately under ThreadSanitizer.
TSAN_C   := spsc_ring blocking_queue
TSAN_CPP := time_map crawler

tsan:
	@mkdir -p build/tsan
	@for t in $(TSAN_C); do $(CC) -O1 -g -pthread -fsanitize=thread code/c/$$t.c -o build/tsan/$$t || exit 1; done
	@for t in $(TSAN_CPP); do $(CXX) -std=c++17 -O1 -g -pthread -fsanitize=thread code/cpp/$$t.cpp -o build/tsan/$$t || exit 1; done
	@fail=0; for t in $(TSAN_C) $(TSAN_CPP); do \
		if ./build/tsan/$$t >/dev/null 2>&1; then echo "PASS (tsan) $$t"; else echo "FAIL (tsan) $$t"; fail=1; fi; \
	done; exit $$fail

rust:
	@mkdir -p build/rust
	rustc -O code/rust/guard.rs -o build/rust/guard && ./build/rust/guard

clean:
	rm -rf build

.PHONY: all test tsan rust clean
