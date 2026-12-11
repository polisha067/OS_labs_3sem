CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -O2

ifeq ($(shell uname -s),Darwin)
ZMQ_PREFIX ?= $(shell brew --prefix zeromq 2>/dev/null)
ifneq ($(ZMQ_PREFIX),)
ZMQ_CFLAGS ?= -I$(ZMQ_PREFIX)/include
ZMQ_LIBS ?= -L$(ZMQ_PREFIX)/lib -lzmq
endif
endif
ZMQ_LIBS ?= -lzmq

.PHONY: all lab6 clean

all: lab6

lab6: manager

manager: src/manager.cpp src/worker.hpp src/transport.hpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(ZMQ_CFLAGS) -pthread $< $(LDFLAGS) $(ZMQ_LIBS) -o $@

clean:
	rm -f manager
