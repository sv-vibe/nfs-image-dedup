CXXFLAGS ?= -O2 -Wall -Wextra -Wpedantic

build/nfs-image-dedup: src/main.cpp src/dedup.cpp src/dedup.h src/permissions.cpp src/permissions.h Makefile
	mkdir -p build
	$(CXX) -std=c++11 -D_FILE_OFFSET_BITS=64 -pthread $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) -o $@ src/main.cpp src/dedup.cpp src/permissions.cpp $(LDLIBS)

.PHONY: test
test: build/nfs-image-dedup
	python3 tests/test_cli.py
