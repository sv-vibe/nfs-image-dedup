SOURCES := src/main.cpp src/dedup.cpp src/permissions.cpp src/run.cpp src/scan.cpp src/verify.cpp
CXXFLAGS ?= -O2 -Wall -Wextra -Wpedantic

build/nfs-image-dedup: $(SOURCES) $(wildcard src/*.h) Makefile
	mkdir -p build
	$(CXX) -std=c++11 -D_FILE_OFFSET_BITS=64 -pthread $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) -o $@ $(SOURCES) $(LDLIBS)

.PHONY: test
test: build/nfs-image-dedup
	python3 tests/test_cli.py
