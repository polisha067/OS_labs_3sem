CXX ?= c++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Wpedantic

.PHONY: all run clean
all: allocator_bench

allocator_bench: src/main.cpp src/allocators.cpp src/allocators.hpp
	$(CXX) $(CXXFLAGS) src/main.cpp src/allocators.cpp -o $@

run: allocator_bench
	./allocator_bench

clean:
	rm -f allocator_bench
